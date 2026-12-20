// Direct ITfCandidateListUIElementBehavior calls against production TextService,
// a private TSF document, and a gated pipe peer. No foreground input or Word.
#define wmain UnusedCandidateHarnessMain
#include "tsf_host.cpp"
#undef wmain
#include "../src/text_service.h"
#include <functional>
#include <stdexcept>
#include <mutex>
#include <fstream>

namespace {
void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void Check(HRESULT value, const char* message) { Require(SUCCEEDED(value), message); }
ddskk::EngineState Candidate(int index, unsigned count = 12) {
  ddskk::EngineState state;
  state.mode = L"candidate"; state.composition_start = 0; state.candidate_index = index;
  for (unsigned n = 0; n != count; ++n) state.candidates.push_back(L"word" + std::to_wstring(n));
  state.text = L"▼" + state.candidates[index]; state.cursor = static_cast<int>(state.text.size());
  return state;
}
std::string Wire(const ddskk::EngineState& state) {
  std::string words;
  for (const auto& word : state.candidates) { if (!words.empty()) words += ','; words += ddskk::local::ScalarHex(word); }
  return "STATE " + ddskk::local::Utf8(state.mode) + " " + std::to_string(state.cursor) + " " +
      std::to_string(state.composition_start) + " " + (state.text.empty() ? "-" : ddskk::local::ScalarHex(state.text)) +
      " - " + std::to_string(state.candidate_index) + " " + (words.empty() ? "-" : words);
}
void PumpUntil(const std::function<bool()>& complete) {
  const auto deadline = GetTickCount64() + 6000;
  while (!complete() && GetTickCount64() < deadline) {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); }
    MsgWaitForMultipleObjects(0, nullptr, FALSE, 5, QS_ALLINPUT);
  }
  Require(complete(), "Dispatcher did not complete bounded candidate operation");
}
bool Key(TextService* service, ITfContext* context, UINT vk, bool control = false) {
  struct RestoreKeyboardState {
    BYTE state[256]{};
    ~RestoreKeyboardState() { SetKeyboardState(state); }
  } saved;
  Require(GetKeyboardState(saved.state) != FALSE, "Read test thread keyboard state");
  BYTE keyboard[256]{};
  if (control) keyboard[VK_CONTROL] = 0x80;
  Require(SetKeyboardState(keyboard) != FALSE, "Set test thread keyboard state");
  const LPARAM lparam = (static_cast<LPARAM>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC)) << 16) | 1;
  BOOL tested = FALSE, eaten = FALSE;
  Check(service->OnTestKeyDown(context, vk, lparam, &tested), "OnTestKeyDown");
  Check(service->OnKeyDown(context, vk, lparam, &eaten), "OnKeyDown");
  Require(tested == eaten, "TestKeyDown and KeyDown disagreed");
  return eaten != FALSE;
}
class Peer {
 public:
  explicit Peer(bool legacy) : legacy_(legacy) {
    ready_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    release_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    entered_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    wchar_t endpoint[256]{}; Require(GetEnvironmentVariableW(L"DDSKK_PIPE_NAME", endpoint, 256) != 0, "Private endpoint required");
    name_ = endpoint;
    worker_ = std::thread([this] { Run(); });
    Require(WaitForSingleObject(ready_, 2000) == WAIT_OBJECT_0, "Peer did not start");
  }
  ~Peer() {
    stopping_ = true; SetEvent(release_);
    CancelSynchronousIo(worker_.native_handle());
    if (pipe_ != INVALID_HANDLE_VALUE) CancelIoEx(pipe_, nullptr);
    worker_.join();
    CloseHandle(ready_); CloseHandle(release_); CloseHandle(entered_);
  }
  void Gate() { ResetEvent(release_); ResetEvent(entered_); gate_ = true; gate_expired_ = false; }
  void ReleaseGate() { SetEvent(release_); }
  bool GateExpired() const { return gate_expired_; }
  bool Entered() const { return WaitForSingleObject(entered_, 0) == WAIT_OBJECT_0; }
  unsigned Requests() const { return requests_; }
  unsigned Atomic() const { return atomic_; }
  unsigned Steps() const { return steps_; }
  unsigned Commits() const { return commits_; }
  unsigned Quits() const { return quits_; }
  int Index() const { return index_; }
  void Count(unsigned count) { count_ = count; }
  // Delay applied after a KEY request has been received and before its reply.
  void KeyDelay(DWORD milliseconds) { key_delay_ms_ = milliseconds; }
  unsigned Keys() const { return keys_; }
  int LastKey() const { return last_key_; }
 private:
  void Run() {
    pipe_ = CreateNamedPipeW(name_.c_str(), PIPE_ACCESS_DUPLEX,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT, 1, 8192, 8192, 0, nullptr);
    SetEvent(ready_);
    if (pipe_ == INVALID_HANDLE_VALUE) return;
    if (!ConnectNamedPipe(pipe_, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) return;
    while (!stopping_) {
      char bytes[8192]{}; DWORD size = 0;
      if (!ReadFile(pipe_, bytes, sizeof(bytes), &size, nullptr)) break;
      std::string request(bytes, size);
      if (request.starts_with("SESSION ")) request.erase(0, request.find(' ', 8) + 1);
      if (request.starts_with("V2 ")) request.erase(0, 3);
      std::printf("PEER %.120s", request.c_str());
      ++requests_;
      if (gate_.exchange(false)) {
        SetEvent(entered_);
        if (WaitForSingleObject(release_, 800) != WAIT_OBJECT_0) gate_expired_ = true;
      }
      std::string response;
      bool commit = false, cancel = false;
      if (request.starts_with("SELECT-CANDIDATE ")) {
        if (legacy_) response = "ERR REQUEST";
        else {
          ++atomic_; index_ = std::stoi(request.substr(17));
          commit = request.find(" COMMIT") != std::string::npos;
        }
      } else if (request.starts_with("CONTROL CONVERT")) { ++steps_; ++index_; }
      else if (request.starts_with("CONTROL PREVIOUS")) { ++steps_; --index_; }
      else if (request.starts_with("CONTROL COMMIT")) commit = true;
      else if (request.starts_with("CONTROL CANCEL")) cancel = true;
      else if (request.starts_with("CONTROL QUIT")) { ++quits_; response = "ERR STATE"; }
      else if (request.starts_with("OPEN 2")) response = "ERR REQUEST";
      else if (request.starts_with("ENGINE SET ")) {
        auto engine = request.substr(11);
        while (!engine.empty() && (engine.back() == '\n' || engine.back() == '\r')) engine.pop_back();
        response = "OK ENGINE " + engine;
      } else if (request.starts_with("KEY ")) {
        ++keys_; last_key_ = std::stoi(request.substr(4));
        typed_ += static_cast<wchar_t>(last_key_);
        // The provider answers only after the client's ordinary budget elapsed.
        if (const DWORD delay = key_delay_ms_) Sleep(delay);
        ddskk::EngineState state;
        state.mode = L"preedit"; state.composition_start = 0;
        state.text = L"▽か" + typed_; state.cursor = static_cast<int>(state.text.size());
        state.candidate_index = -1;
        response = Wire(state);
      }
      else if (request.starts_with("LOCAL SERVER-WAIT ")) response = "SERVER 1/serverExtra/";
      else if (request.starts_with("RESET")) { index_ = 0; cancel = true; }
      else response = "ERR REQUEST";
      if (response.empty()) {
        auto state = Candidate(index_, count_);
        if (commit || cancel) {
          if (commit) ++commits_;
          state.mode = cancel ? L"preedit" : L"hiragana";
          state.text = cancel ? L"▽かな" : state.candidates[index_];
          state.composition_start = cancel ? 0 : -1;
          state.candidates.clear(); state.candidate_index = -1;
        }
        response = Wire(state);
      }
      DWORD written = 0;
      if (!WriteFile(pipe_, response.data(), static_cast<DWORD>(response.size()), &written, nullptr)) break;
    }
    DisconnectNamedPipe(pipe_); CloseHandle(pipe_); pipe_ = INVALID_HANDLE_VALUE;
  }
  bool legacy_;
  std::wstring name_;
  HANDLE ready_, release_, entered_;
  std::atomic<HANDLE> pipe_{INVALID_HANDLE_VALUE};
  std::thread worker_;
  std::atomic<bool> stopping_{false}, gate_{false}, gate_expired_{false};
  std::atomic<unsigned> requests_{0}, atomic_{0}, steps_{0}, commits_{0}, keys_{0}, quits_{0};
  std::atomic<DWORD> key_delay_ms_{0};
  std::atomic<int> last_key_{0};
  std::wstring typed_;
  std::atomic<int> index_{0};
  std::atomic<unsigned> count_{12};
};
}

struct CandidateActionRegression {
  static void Attach(TextService* service, ITfThreadMgr* manager, TfClientId id, ITfContext* context) {
    service->engine_id_ = "ddskk";
    const auto settings = std::make_shared<const TextService::ProviderSettings>(service->ReadProviderSettings("ddskk"));
    service->provider_settings_.store(settings); service->applied_provider_settings_.store(settings);
    service->thread_manager_ = manager; service->client_id_ = id;
    service->active_context_ = context; context->AddRef();
    Require(service->CreateProviderWindow(), "CreateProviderWindow");
    service->provider_candidate_state_ = Candidate(0);
    Check(service->ApplyLocalState(context, Candidate(0)), "Initial candidate edit");
    Require(service->candidate_ui_ != nullptr, "Candidate UI not created");
  }
  static void AttachQuail(TextService* service, ITfThreadMgr* manager, TfClientId id,
                          ITfContext* context, bool preedit) {
    service->engine_id_ = "quail";
    const auto settings = std::make_shared<const TextService::ProviderSettings>(service->ReadProviderSettings("quail"));
    service->provider_settings_.store(settings); service->applied_provider_settings_.store(settings);
    service->thread_manager_ = manager; service->client_id_ = id;
    service->active_context_ = context; context->AddRef();
    Require(service->CreateProviderWindow(), "CreateProviderWindow");
    ddskk::EngineState state;
    state.mode = preedit ? L"preedit" : L"hiragana";
    if (preedit) {
      state.composition_start = 0;
      state.text = L"▽か";
      state.cursor = static_cast<int>(state.text.size());
    }
    Check(service->ApplyLocalState(context, state), "Initial Quail state edit");
    service->provider_composition_active_ = preedit;
  }
  static bool BeginKey(TextService* service, char32_t key) {
    service->provider_composition_active_ = true;  // reading is open when the key arrives
    return service->BeginProviderKey(key);
  }
  static bool Idle(TextService* service) { return !service->provider_pending_ && service->pending_state_edits_ == 0; }
  static size_t QueuedKeys(TextService* service) { return service->deferred_provider_keys_.size(); }
  static void ExpireProviderDeadline(TextService* service) {
    Require(service->provider_deadline_ > GetTickCount64(), "No Quail watchdog armed");
    // Expire the real timer while the test peer is still holding its reply.
    service->provider_deadline_ = GetTickCount64();
    SendMessageW(service->provider_window_, WM_TIMER, 1, 0);
  }
  static CandidateUI* UI(TextService* service) { service->candidate_ui_->AddRef(); return service->candidate_ui_; }
  static void Restart(TextService* service, ITfContext* context, DocumentStore* store, unsigned count = 12) {
    Require(service->engine_.Reset(1000).has_value(), "Fixture RESET");
    service->CancelPendingProvider();
    store->ApplicationClear();
    service->provider_candidate_state_ = Candidate(0, count);
    Check(service->ApplyLocalState(context, Candidate(0, count)), "Restart candidate edit");
  }
  static void Local(TextService* service, ITfContext* context) {
    const auto directory = ddskk::local::Directory() / "candidate-delivery";
    std::filesystem::create_directories(directory);
    const auto dictionary = directory / "fixture.utf8";
    std::ofstream(dictionary, std::ios::binary) << "other /unused/\n";
    ddskk::local::Publish(directory, {dictionary}, "kana /first/\n", "RULES 1 000061:-:003042:0030a2:-", 3);
    auto index = ddskk::local::OpenPublished(directory);
    Require(service->local_conversion_.Begin(index, L"kana"), "Local initial candidates");
    service->local_enabled_ = true; service->local_store_.Start();
    service->local_store_.RequestServer(L"kana");
    Check(service->ApplyLocalState(context, service->local_conversion_.State()), "Local initial candidate edit");
  }
  static size_t Count(TextService* service) { return service->candidate_count_; }
  static LONG References(TextService* service) { return InterlockedCompareExchange(&service->ref_count_, 0, 0); }
  static bool ProviderReturned(TextService* service) { return !service->provider_pending_; }
  static void Cancel(TextService* service) { service->CancelPendingProvider(); }
  static void Detach(TextService* service) {
    service->CancelPendingProvider(); service->engine_.Disconnect();
    service->CloseCandidateUi(); service->thread_manager_ = nullptr;
  }
};

int wmain(int argc, wchar_t** argv) {
  const bool legacy = argc > 1 && std::wstring(argv[1]) == L"legacy";
  const bool enrichment = argc > 1 && std::wstring(argv[1]) == L"enrichment";
  const bool quail_q = argc > 1 && std::wstring(argv[1]) == L"quail-q-deadline";
  const bool quail_quit = argc > 1 && std::wstring(argv[1]) == L"quail-quit-recovery";
  const bool quail_watchdog = argc > 1 && std::wstring(argv[1]) == L"quail-watchdog";
  ITfThreadMgr* manager = nullptr; ITfDocumentMgr* document = nullptr; ITfContext* context = nullptr;
  DocumentStore* store = nullptr; TextService* service = nullptr; CandidateUI* ui = nullptr;
  HWND window = nullptr; TfClientId id = TF_CLIENTID_NULL; bool activated = false; int result = 1;
  Check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), "CoInitializeEx");
  try {
    Peer peer(legacy);
    window = CreateHiddenWindow(GetModuleHandleW(nullptr));
    Check(CoCreateInstance(CLSID_TF_ThreadMgr, nullptr, CLSCTX_INPROC_SERVER,
        IID_ITfThreadMgr, reinterpret_cast<void**>(&manager)), "ThreadMgr");
    ITfThreadMgrEx* extended = nullptr;
    Check(manager->QueryInterface(IID_ITfThreadMgrEx, reinterpret_cast<void**>(&extended)), "ThreadMgrEx");
    const auto activation = extended->ActivateEx(&id, TF_TMAE_NOACTIVATETIP);
    extended->Release(); Check(activation, "ActivateEx without installed TIP"); activated = true;
    Check(manager->CreateDocumentMgr(&document), "CreateDocumentMgr");
    store = new DocumentStore(window); TfEditCookie cookie = 0;
    Check(document->CreateContext(id, 0, static_cast<ITextStoreACP*>(store), &context, &cookie), "CreateContext");
    Check(document->Push(context), "Push");
    service = new TextService();
    if (quail_q || quail_quit || quail_watchdog)
      CandidateActionRegression::AttachQuail(service, manager, id, context, !quail_watchdog);
    else { CandidateActionRegression::Attach(service, manager, id, context); ui = CandidateActionRegression::UI(service); }
    if (quail_q) {
      Require(store->BufferSnapshot() == L"▽か", "Quail reading fixture not published");
      peer.KeyDelay(650);  // > kInteractiveTimeoutMs (350), < mode-replay budget (5000)
      const auto started = GetTickCount64();
      Require(CandidateActionRegression::BeginKey(service, U'q'), "Quail q provider key not scheduled");
      PumpUntil([&] { return CandidateActionRegression::Idle(service); });
      const auto elapsed = GetTickCount64() - started;
      Require(peer.Keys() == 1 && peer.LastKey() == 113, "Original q was not forwarded exactly once");
      Require(elapsed >= 600, "Mock reply was not delayed past the ordinary 350ms budget");
      Require(store->BufferSnapshot() == L"▽かq", "Delayed q reply was not applied (reading lost)");
      peer.KeyDelay(0);
      Require(CandidateActionRegression::BeginKey(service, U'x'), "Next key not scheduled after delayed q");
      PumpUntil([&] { return CandidateActionRegression::Idle(service); });
      Require(peer.Keys() == 2 && peer.LastKey() == 120, "Next key was dropped or duplicated");
      Require(store->BufferSnapshot() == L"▽かqx", "Next key reply not applied after delayed q");
      std::printf("PASS quail q over reading survives %llums provider reply; q forwarded once, next key applied\n",
          static_cast<unsigned long long>(elapsed));
      CandidateActionRegression::Detach(service); service->Release(); service = nullptr;
      result = 0;
    } else if (quail_quit) {
      peer.Gate();
      Require(Key(service, context, 'G', true), "Active Quail reading did not claim Ctrl+G");
      PumpUntil([&] { return peer.Entered(); });
      Require(Key(service, context, 'Y'), "Key was not held behind pending quit");
      Require(CandidateActionRegression::QueuedKeys(service) == 1, "Deferred key fixture missing");
      peer.ReleaseGate();
      PumpUntil([&] { return CandidateActionRegression::Idle(service); });
      Require(peer.Quits() == 1, "Ctrl+G was not forwarded as CONTROL QUIT");
      const auto queued = CandidateActionRegression::QueuedKeys(service);
      std::printf("QUIT_RESULT pending=0 queued=%zu document_units=%zu\n",
          queued, store->BufferSnapshot().size());
      Require(queued == 0, "Quail failure stranded deferred input with no provider request");
      Require(store->BufferSnapshot().empty(), "Quail failure left a stale reading in the document");
      Check(service->OnSetFocus(FALSE), "Focus loss");
      Check(service->OnSetFocus(TRUE), "Focus return");
      for (int i = 0; i < 3; ++i) Require(!Key(service, context, VK_ESCAPE), "Idle Escape was claimed");
      for (int i = 0; i < 40; ++i) Require(!Key(service, context, 'G', true), "Idle Ctrl+G was claimed");
      Require(!Key(service, context, 'W', true), "Idle Ctrl+W was claimed");
      Require(!Key(service, context, VK_SPACE), "Idle Space was claimed");
      Require(!Key(service, context, VK_RIGHT), "Idle navigation was claimed");
      Require(!Key(service, context, 'Y'), "Plain Y was claimed after provider failure");
      CandidateActionRegression::Detach(service); service->Release(); service = nullptr;
      std::puts("PASS Quail quit failure releases queued input and idle keys");
      result = 0;
    } else if (quail_watchdog) {
      const auto baseline_refs = CandidateActionRegression::References(service);
      Require(!store->CompositionActive(), "Idle Quail fixture already has a composition");
      peer.Gate();
      Require(Key(service, context, 'K'), "Idle kana mode did not claim a letter");
      PumpUntil([&] { return peer.Entered(); });
      Require(Key(service, context, 'Y'), "Key was not held behind the first provider request");
      CandidateActionRegression::ExpireProviderDeadline(service);
      Require(CandidateActionRegression::Idle(service) &&
          CandidateActionRegression::QueuedKeys(service) == 0, "Deadline did not release key queue");
      Require(!Key(service, context, 'Y'), "Key was claimed while a cancelled worker was still active");
      peer.ReleaseGate();
      PumpUntil([&] { return CandidateActionRegression::References(service) == baseline_refs; });
      Require(store->BufferSnapshot().empty() && !store->CompositionActive(), "Late worker repainted abandoned reading");
      Require(!Key(service, context, 'Y'), "Late worker reclaimed input");
      CandidateActionRegression::Detach(service); service->Release(); service = nullptr;
      std::puts("PASS Quail watchdog releases input before a late worker exits");
      result = 0;
    } else if (enrichment) {
      peer.Gate(); CandidateActionRegression::Local(service, context);
      Require(CandidateActionRegression::Count(service) == 1 && store->BufferSnapshot() == L"▼first", "Initial local candidate publication blocked on enrichment");
      peer.ReleaseGate();
      PumpUntil([&] { return CandidateActionRegression::Count(service) == 2; });
      BSTR extra = nullptr; Check(ui->GetString(1, &extra), "Enriched candidate UI string");
      Require(std::wstring(extra, SysStringLen(extra)) == L"serverExtra", "Enrichment order changed"); SysFreeString(extra);
      Require(store->BufferSnapshot() == L"▼first", "Enrichment changed selected candidate");
      Check(ui->SetSelection(1), "Select server enrichment"); Check(ui->Finalize(), "Commit server enrichment");
      Require(store->BufferSnapshot() == L"serverExtra", "Enriched commit identity changed");
      std::puts("PASS actual local initial/enriched TSF publication without polling timer; order and commit parity cases=5");
      ui->Release(); ui = nullptr;
      CandidateActionRegression::Detach(service); service->Release(); service = nullptr;
      result = 0;
    } else {
    peer.Gate();
    Check(ui->SetSelection(11), "Direct SetSelection must accept work asynchronously");
    Require(!peer.GateExpired(), "UI callback waited for gated engine reply (old synchronous control)");
    Check(ui->SetSelection(3), "Coalesced selection3");
    Check(ui->SetSelection(7), "Coalesced selection7");
    Check(ui->Finalize(), "Finalize must queue behind latest selection");
    Require(ui->SetSelection(2) == E_PENDING, "Terminal operation did not seal selection");
    peer.ReleaseGate();
    PumpUntil([&] { return CandidateActionRegression::Idle(service); });
    std::printf("PEER_RESULT index=%d commits=%u requests=%u atomic=%u steps=%u\n",
        peer.Index(), peer.Commits(), peer.Requests(), peer.Atomic(), peer.Steps());
    Require(peer.Index() == 7 && peer.Commits() == 1, "Latest candidate/finalize identity or commit count changed");
    Require(store->BufferSnapshot() == L"word7", "Committed document differs from requested candidate");
    if (!legacy) Require(peer.Atomic() == 2 && peer.Steps() == 0, "Atomic jump used N engine roundtrips");
    else Require(peer.Steps() == 15, "Legacy traversal changed candidate order");
    std::puts("PASS direct UIBehavior selection coalescing/finalize/order/commit/gated-callback");
    ui->Release(); ui = nullptr;
    CandidateActionRegression::Restart(service, context, store);
    ui = CandidateActionRegression::UI(service);
    peer.Gate();
    Check(ui->SetSelection(9), "Abort fixture selection");
    Check(ui->Abort(), "Abort queues behind in-flight selection");
    Require(ui->Finalize() == E_PENDING, "Abort did not seal terminal order");
    peer.ReleaseGate(); PumpUntil([&] { return CandidateActionRegression::Idle(service); });
    Require(peer.Commits() == 1 && store->BufferSnapshot() == L"▽かな", "Abort committed or lost reading");
    std::puts("PASS direct UIBehavior abort restores reading and seals terminal order");
    ui->Release(); ui = nullptr;
    CandidateActionRegression::Restart(service, context, store);
    ui = CandidateActionRegression::UI(service);
    store->DelayWrites();
    Check(ui->SetSelection(4), "Delayed edit selection");
    PumpUntil([&] { return CandidateActionRegression::ProviderReturned(service); });
    const auto requests_before_finalize = peer.Requests();
    Check(ui->Finalize(), "Finalize queued behind delayed selection edit");
    Require(peer.Requests() == requests_before_finalize, "Finalize bypassed pending TSF edit");
    store->FlushWrites(); PumpUntil([&] { return CandidateActionRegression::Idle(service); });
    Require(store->BufferSnapshot() == L"word4" && peer.Commits() == 2, "Delayed selection/finalize order changed");
    std::puts("PASS delayed TSF selection edit releases queued finalize in order");
    ui->Release(); ui = nullptr;
    peer.Count(300); CandidateActionRegression::Restart(service, context, store, 300);
    ui = CandidateActionRegression::UI(service);
    const auto large_steps = peer.Steps(), large_atomic = peer.Atomic();
    Check(ui->SetSelection(260), "Legacy index beyond atomic cap");
    PumpUntil([&] { return CandidateActionRegression::Idle(service); });
    Require(peer.Steps() - large_steps == 260 && peer.Atomic() == large_atomic, "Index>255 legacy compatibility changed");
    Check(ui->Finalize(), "Large-index commit");
    PumpUntil([&] { return CandidateActionRegression::Idle(service); });
    Require(store->BufferSnapshot() == L"word260", "Large-index commit identity");
    std::puts("PASS index260 retains bounded legacy traversal and commit identity");
    ui->Release(); ui = nullptr; peer.Count(12);
    CandidateActionRegression::Restart(service, context, store);
    ui = CandidateActionRegression::UI(service);
    const auto baseline_refs = CandidateActionRegression::References(service);
    peer.Gate(); Check(ui->SetSelection(8), "Stale fixture selection");
    PumpUntil([&] { return peer.Entered(); });
    Require(!service->CoreQuiescent(), "Core handoff allowed an in-flight callback");
    CandidateActionRegression::Cancel(service);
    const auto unchanged = store->BufferSnapshot();
    peer.ReleaseGate(); PumpUntil([&] { return CandidateActionRegression::References(service) == baseline_refs; });
    Require(store->BufferSnapshot() == unchanged, "Cancelled generation applied a stale selection");
    std::puts("PASS cancellation invalidates delayed callback and blocks core handoff until worker release");
    ui->Release(); ui = nullptr;
    CandidateActionRegression::Detach(service); service->Release(); service = nullptr;
    std::printf("PASS candidate-actions cases=14 legacy=%d requests=%u\n", legacy, peer.Requests());
    result = 0;
    }
  } catch (const std::exception& error) { std::printf("FAIL %s\n", error.what()); }
  if (ui) ui->Release();
  if (service) { CandidateActionRegression::Detach(service); service->Release(); }
  if (document) document->Pop(TF_POPF_ALL);
  if (context) context->Release(); if (store) store->Release(); if (document) document->Release();
  if (activated) manager->Deactivate(); if (manager) manager->Release();
  if (window) DestroyWindow(window); CoUninitialize();
  return result;
}
