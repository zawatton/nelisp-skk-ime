// Direct ITfCandidateListUIElementBehavior calls against production TextService,
// a private TSF document, and a gated pipe peer. No foreground input or Word.
#include <winsock2.h>
#include <ws2tcpip.h>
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
  if (index < 0 || static_cast<unsigned>(index) >= count) {
    state.mode = L"registration"; state.registration_reading = L"かな"; return state;
  }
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
      " - " + std::to_string(state.candidate_index) + " " + (words.empty() ? "-" : words) +
      (state.registration_reading.empty() ? "" : " " + ddskk::local::ScalarHex(state.registration_reading));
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
  int Index() const { return index_; }
  void Count(unsigned count) { count_ = count; }
  void Reply(const ddskk::EngineState& state) { std::lock_guard lock(reply_mutex_); reply_ = state; }
  void Learning(DWORD delay, bool failed = false, bool failed_commit = false) {
    metadata_delay_ = delay; metadata_failed_ = failed; commit_failed_ = failed_commit;
    metadata_entered_ = false; metadata_released_ = false; ResetEvent(release_);
  }
  bool MetadataEntered() const { return metadata_entered_; }
  bool MetadataReleased() const { return metadata_released_; }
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
      } else if (request.starts_with("CONTROL CONVERT-KEYS ")) { index_ = 0; }
      else if (request.starts_with("CONTROL CONVERT")) {
        ++steps_;
        index_ = count_ == 24 && index_ >= 4 ? 4 + (index_ - 4) / 7 * 7 + 7 : index_ + 1;
      }
      else if (request.starts_with("CONTROL PREVIOUS")) { ++steps_; --index_; }
      else if (request.starts_with("CONTROL COMMIT")) commit = true;
      else if (request.starts_with("CONTROL CANCEL")) cancel = true;
      else if (request.starts_with("OPEN 2")) response = "ERR REQUEST";
      else if (request.starts_with("ENGINE SET ")) response = "OK ENGINE ddskk";
      else if (request.starts_with("LOCAL SERVER-WAIT ")) response = count_ == 24 ? "SERVER 4" : "SERVER 1/serverExtra/";
      else if (request.starts_with("RESET")) { index_ = 0; cancel = true; }
      else response = "ERR REQUEST";
      if (request.starts_with("REGISTRATION-LEARNING") && metadata_delay_) {
        ResetEvent(release_);
        metadata_entered_ = true;
        WaitForSingleObject(release_, metadata_delay_);
        metadata_released_ = true;
        ddskk::EngineState learned; learned.mode = L"registration";
        learned.text = L"新語"; learned.registration_reading = L"ぴぴぴ";
        response = metadata_failed_ ? "ERR REQUEST" : "REGISTRATION-LEARNED " +
            Wire(learned).substr(std::string("STATE registration 0 -1 ").size());
      }
      {
        std::lock_guard lock(reply_mutex_);
        if (reply_ && request.starts_with("CONTROL ")) {
          response = Wire(*reply_);
          if (commit) ++commits_;
        }
      }
      if (commit && commit_failed_) response = "ERR LOCAL STORAGE";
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
  std::atomic<unsigned> requests_{0}, atomic_{0}, steps_{0}, commits_{0};
  std::atomic<int> index_{0};
  std::atomic<unsigned> count_{12};
  std::mutex reply_mutex_; std::optional<ddskk::EngineState> reply_;
  DWORD metadata_delay_ = 0; bool metadata_failed_ = false, commit_failed_ = false;
  std::atomic<bool> metadata_entered_{false}, metadata_released_{false};
};
}

struct CandidateActionRegression {
  static void AttachReading(TextService* service, ITfThreadMgr* manager, TfClientId id, ITfContext* context) {
    service->engine_id_ = "ddskk"; service->keyboard_open_ = true; service->kana_mode_ = true;
    const auto settings = std::make_shared<const TextService::ProviderSettings>(service->ReadProviderSettings("ddskk"));
    service->provider_settings_.store(settings); service->applied_provider_settings_.store(settings);
    service->thread_manager_ = manager; manager->AddRef(); service->client_id_ = id;
    service->active_context_ = context; context->AddRef();
    Require(service->CreateProviderWindow(), "CreateProviderWindow");
  }
  static void Frame(TextService* service, ITfContext* context, const ddskk::EngineState& state) {
    service->ObserveRegistrationLearning(state, {});
    Check(service->ApplyLocalState(context, state), "Actual TSF state edit");
  }
  static void ProviderOwned(TextService* service) { service->provider_composition_active_ = true; }
  static void ProviderDraft(TextService* service) { Require(service->BeginProviderControl(ddskk::EngineControl::kConvert), "Provider draft response"); }
  static void Inline(TextService* service) { service->inline_enabled_ = true; service->inline_channel_.Start(nullptr, 0); }
  static bool InlineReady(TextService* service) { return service->inline_channel_.Epoch() != 0; }
  static void DropInline(TextService* service) { service->inline_channel_.Stop(); service->HandleInlineEvent(); }
  static bool Composing(TextService* service) { return service->composition_ != nullptr; }
  static bool DraftSnapshot(TextService* service, const ddskk::EngineState& state) {
    return service->inline_state_.mode == state.mode && service->inline_state_.text == state.text &&
        service->inline_state_.registration_reading == state.registration_reading;
  }
  static void Navigation(TextService* service, ITfContext* context, bool local) {
    if (local) {
      const auto directory = ddskk::local::Directory() / "navigation";
      std::filesystem::create_directories(directory);
      std::string row = "kana /";
      for (unsigned n = 0; n < 24; ++n) row += "word" + std::to_string(n) + "/";
      row += "\n";
      const auto dictionary = directory / "fixture.utf8";
      std::ofstream(dictionary, std::ios::binary) << row;
      ddskk::local::Publish(directory, {dictionary}, "", "RULES 1 000061:-:003042:0030a2:-", 3);
      Require(service->local_conversion_.Begin(ddskk::local::OpenPublished(directory), L"kana"), "Local24 candidates");
      for (char32_t key : std::u32string(U"Kana")) service->realtime_frontend_.Feed(key);
      service->local_enabled_ = true;
      Check(service->ApplyLocalState(context, service->local_conversion_.State()), "Local candidate state");
    } else {
      service->local_enabled_ = false;
      service->provider_candidate_state_ = Candidate(0, 24);
      Check(service->ApplyLocalState(context, *service->provider_candidate_state_), "Provider candidate state");
      service->provider_composition_active_ = true;
    }
  }
  static int Index(TextService* service) { return service->candidate_index_; }
  static bool Registration(TextService* service) { return service->registration_mode_; }
  static void Attach(TextService* service, ITfThreadMgr* manager, TfClientId id, ITfContext* context) {
    service->engine_id_ = "ddskk";
    const auto settings = std::make_shared<const TextService::ProviderSettings>(service->ReadProviderSettings("ddskk"));
    service->provider_settings_.store(settings); service->applied_provider_settings_.store(settings);
    service->thread_manager_ = manager; manager->AddRef(); service->client_id_ = id;
    service->active_context_ = context; context->AddRef();
    Require(service->CreateProviderWindow(), "CreateProviderWindow");
    service->provider_candidate_state_ = Candidate(0);
    Check(service->ApplyLocalState(context, Candidate(0)), "Initial candidate edit");
    Require(service->candidate_ui_ != nullptr, "Candidate UI not created");
  }
  static bool Idle(TextService* service) { return !service->provider_pending_ && service->pending_state_edits_ == 0; }
  static void EnableLearning(TextService* service) { service->local_enabled_ = true; }
  static size_t Learned(TextService* service) { return service->local_store_.Unsaved(); }
  static bool Pending(TextService* service) { return service->provider_pending_; }
  static void FollowingKey(TextService* service) { Require(service->BeginProviderKey(U'x'), "Following provider key launch"); }
  static void DropDispatcher(TextService* service) { DestroyWindow(service->provider_window_); service->provider_window_ = nullptr; }
  static CandidateUI* UI(TextService* service) { service->candidate_ui_->AddRef(); return service->candidate_ui_; }
  static void Restart(TextService* service, ITfContext* context, DocumentStore* store, unsigned count = 12) {
    Require(service->engine_->Reset(1000).has_value(), "Fixture RESET");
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
    service->CancelPendingProvider(); service->engine_->Disconnect();
    service->CloseCandidateUi();
    if (service->thread_manager_) service->thread_manager_->Release();
    service->thread_manager_ = nullptr;
  }
};

int ExistingCandidateActionMain(int argc, wchar_t** argv) {
  const bool legacy = argc > 1 && std::wstring(argv[1]) == L"legacy";
  const bool enrichment = argc > 1 && std::wstring(argv[1]) == L"enrichment";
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
    service = new TextService(); CandidateActionRegression::Attach(service, manager, id, context);
    ui = CandidateActionRegression::UI(service);
    if (enrichment) {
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

namespace {
class InlinePeer {
 public:
  InlinePeer() {
    WSADATA data{}; Require(WSAStartup(MAKEWORD(2, 2), &data) == 0, "Winsock");
    listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{}; address.sin_family = AF_INET; address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    Require(bind(listener_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0, "Bind owned inline peer");
    int size = sizeof(address); Require(getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &size) == 0, "Owned port");
    Require(listen(listener_, 1) == 0, "Listen owned inline peer");
    wchar_t base[32768]{}; Require(GetEnvironmentVariableW(L"LOCALAPPDATA", base, _countof(base)) != 0, "Private artifacts");
    const auto directory = std::filesystem::path(base) / "inline-peer";
    std::filesystem::create_directories(directory);
    SetEnvironmentVariableW(L"NELISP_IME_INLINE_DIR", directory.c_str());
    std::ofstream(directory / (std::to_string(GetCurrentProcessId()) + ".json"))
      << "{\"version\":1,\"port\":" << ntohs(address.sin_port) << ",\"token\":\"0123456789abcdef0123456789abcdef\"}";
    thread_ = std::thread([this] {
      client_ = accept(listener_, nullptr, nullptr);
      std::string pending;
      while (!stopping_) {
        char bytes[4096]{}; const int n = recv(client_, bytes, sizeof(bytes), 0);
        if (n <= 0) break;
        pending.append(bytes, n);
        for (auto end = pending.find('\n'); end != std::string::npos; end = pending.find('\n')) {
          const auto line = pending.substr(0, end); pending.erase(0, end + 1);
          if (line.starts_with("HELLO 1 ")) {
            const std::string reply = "OK 1 pair\nCARET 10 20 16\n"; send(client_, reply.data(), static_cast<int>(reply.size()), 0);
          } else if (line.starts_with("PREEDIT ")) {
            const auto begin = line.find(' ', line.find(' ', 8) + 1);
            std::lock_guard lock(mutex_); latest_ = line.substr(begin + 1);
          } else if (line.starts_with("CLEAR ")) { std::lock_guard lock(mutex_); latest_.clear(); }
        }
      }
    });
  }
  ~InlinePeer() {
    stopping_ = true; if (client_ != INVALID_SOCKET) shutdown(client_, SD_BOTH);
    closesocket(listener_); if (thread_.joinable()) thread_.join();
    if (client_ != INVALID_SOCKET) closesocket(client_); WSACleanup();
  }
  std::string Latest() { std::lock_guard lock(mutex_); return latest_; }
 private:
  SOCKET listener_ = INVALID_SOCKET; std::atomic<SOCKET> client_{INVALID_SOCKET};
  std::atomic<bool> stopping_{false}; std::thread thread_; std::mutex mutex_; std::string latest_;
};
void Key(TextService* service, ITfContext* context, WPARAM key, bool control = false) {
  std::printf("KEY key=%lu index=%d\n", static_cast<unsigned long>(key), CandidateActionRegression::Index(service));
  BYTE keyboard[256]{}; if (control) keyboard[VK_CONTROL] = 0x80; SetKeyboardState(keyboard);
  BOOL tested = FALSE, eaten = FALSE;
  Check(service->OnTestKeyDown(context, key, 0, &tested), "Actual OnTestKeyDown");
  Require(tested, "Candidate key was not claimed");
  Check(service->OnKeyDown(context, key, 0, &eaten), "Actual OnKeyDown");
  Require(eaten, "Candidate key was not eaten");
}
}
int wmain(int argc, wchar_t** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const bool drop = argc > 1 && std::wstring(argv[1]) == L"reading-drop";
  const std::wstring mode = argc > 1 ? argv[1] : L"";
  const bool learning = mode.starts_with(L"learning");
  const bool reading = learning || drop || (argc > 1 && std::wstring(argv[1]) == L"reading");
  const bool local = argc > 1 && std::wstring(argv[1]) == L"local";
  ITfThreadMgr* manager = nullptr; ITfDocumentMgr* document = nullptr; ITfContext* context = nullptr;
  DocumentStore* store = nullptr; TextService* service = nullptr; HWND window = nullptr;
  TfClientId id = TF_CLIENTID_NULL; bool activated = false; int result = 1;
  std::unique_ptr<InlinePeer> inline_peer;
  Check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), "COM");
  try {
    Peer peer(false); peer.Count(24);
    window = CreateHiddenWindow(GetModuleHandleW(nullptr));
    Check(CoCreateInstance(CLSID_TF_ThreadMgr, nullptr, CLSCTX_INPROC_SERVER, IID_ITfThreadMgr,
        reinterpret_cast<void**>(&manager)), "Private ThreadMgr");
    ITfThreadMgrEx* extended = nullptr; Check(manager->QueryInterface(IID_ITfThreadMgrEx, reinterpret_cast<void**>(&extended)), "ThreadMgrEx");
    Check(extended->ActivateEx(&id, TF_TMAE_NOACTIVATETIP), "Private activation"); extended->Release(); activated = true;
    Check(manager->CreateDocumentMgr(&document), "Private document");
    store = new DocumentStore(window); TfEditCookie cookie = 0;
    Check(document->CreateContext(id, 0, static_cast<ITextStoreACP*>(store), &context, &cookie), "Private context");
    Check(document->Push(context), "Push");
    service = new TextService(); CandidateActionRegression::AttachReading(service, manager, id, context);
    if (reading) {
      ddskk::EngineState prefix; prefix.mode = L"hiragana"; prefix.text = L"confirmed:";
      prefix.cursor = static_cast<int>(prefix.text.size());
      CandidateActionRegression::Frame(service, context, prefix);
      Require(store->BufferSnapshot() == prefix.text, "Confirmed prefix setup");
      inline_peer = std::make_unique<InlinePeer>(); CandidateActionRegression::Inline(service);
      PumpUntil([&] { return CandidateActionRegression::InlineReady(service); });
      ddskk::EngineState preedit; preedit.mode = L"preedit"; preedit.text = L"▽ぴぴぴ";
      preedit.composition_start = 0; preedit.cursor = static_cast<int>(preedit.text.size());
      CandidateActionRegression::Frame(service, context, preedit);
      PumpUntil([&] { return inline_peer->Latest() == ddskk::local::Utf8(preedit.text); });
      ddskk::EngineState registration; registration.mode = L"registration"; registration.registration_reading = L"ぴぴぴ";
      peer.Reply(registration); CandidateActionRegression::ProviderOwned(service);
      Key(service, context, VK_SPACE);
      PumpUntil([&] { return CandidateActionRegression::Idle(service); });
      PumpUntil([&] { return inline_peer->Latest() == ddskk::local::Utf8(registration.registration_reading); });
      Require(store->BufferSnapshot() == prefix.text, "Registration erased or committed reading");
      registration.text = L"draft"; registration.cursor = 5;
      peer.Reply(registration); CandidateActionRegression::ProviderDraft(service);
      PumpUntil([&] { return CandidateActionRegression::Idle(service); });
      Require(store->BufferSnapshot() == prefix.text, "Registration draft leaked into document");
      Require(CandidateActionRegression::DraftSnapshot(service, registration), "Provider draft snapshot was changed by presentation");
      const auto retained = inline_peer->Latest();
      auto malformed = registration; malformed.registration_reading.clear(); malformed.text = L"must-not-insert";
      CandidateActionRegression::Frame(service, context, malformed);
      Require(store->BufferSnapshot() == prefix.text && inline_peer->Latest() == retained,
          "Reading-less registration must preserve presentation without inserting draft");
      if (learning) {
        CandidateActionRegression::Frame(service, context, registration);
        CandidateActionRegression::EnableLearning(service);
        const bool failed_commit = mode == L"learning-failed-commit";
        const bool first_post_failure = mode == L"learning-first-post-fail";
        peer.Learning(mode == L"learning-timeout" ? 1800 : 300, mode == L"learning-failure", failed_commit);
        ddskk::EngineState commit; commit.mode = L"hiragana"; commit.text = L"新語"; commit.cursor = 2;
        peer.Reply(commit);
        if (first_post_failure) peer.Gate();
        const auto start = std::chrono::steady_clock::now();
        Key(service, context, VK_RETURN);
        const auto callback_us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-start).count();
        Require(callback_us <= 25000, "Registration Enter callback exceeded unchanged25ms ceiling");
        if (first_post_failure) {
          PumpUntil([&] { return peer.Entered(); });
          unsigned filled = 0;
          while (filled < 20000 && PostMessageW(window, WM_NULL, 0, 0)) ++filled;
          Require(filled < 20000 && GetLastError() == ERROR_NOT_ENOUGH_QUOTA, "Owned UI queue quota control did not engage");
          peer.ReleaseGate();
          const auto until = GetTickCount64() + 1000;
          while (!peer.MetadataEntered() && GetTickCount64() < until) Sleep(1);
          Require(peer.MetadataEntered() && !peer.MetadataReleased() && store->BufferSnapshot() == prefix.text,
              "First-post failure must retain reading until combined fallback");
          MSG queued;
          while (PeekMessageW(&queued, window, WM_NULL, WM_NULL, PM_REMOVE)) {}
          PumpUntil([&] { return CandidateActionRegression::Idle(service) && CandidateActionRegression::References(service) == 1 &&
              store->BufferSnapshot() == prefix.text + commit.text; });
          Require(CandidateActionRegression::Learned(service) == 1 && peer.Commits() == 1,
              "Combined fallback after first-post failure lost or duplicated commit/learning");
          std::printf("FIRST_POST_QUOTA filled=%u combined_recovery=1\n", filled);
        } else if (failed_commit) {
          PumpUntil([&] { return peer.Commits() == 1 && CandidateActionRegression::Idle(service); });
          Require(store->BufferSnapshot() == prefix.text && !peer.MetadataEntered() && CandidateActionRegression::Learned(service) == 0,
              "Failed durable COMMIT must not publish word or learning");
        } else {
          PumpUntil([&] { return peer.MetadataEntered(); });
          PumpUntil([&] { return store->BufferSnapshot() == prefix.text + commit.text || peer.MetadataReleased(); });
          Require(store->BufferSnapshot() == prefix.text + commit.text && !peer.MetadataReleased(),
              "Visible registered word waited for gated metadata reply");
          Require(CandidateActionRegression::Learned(service) == 0 && !service->CoreQuiescent(),
              "Pending metadata must suppress fallback learning and core swap");
          std::printf("EARLY_REGISTERED_WORD callback_us=%lld metadata_released=0\n", static_cast<long long>(callback_us));
          if (mode == L"learning-close") {
            Check(service->Deactivate(), "Deactivate with metadata in flight");
            PumpUntil([&] { return CandidateActionRegression::References(service) == 1; });
            Require(CandidateActionRegression::Learned(service) == 0, "Late metadata mutated stopped UI store");
          } else if (mode == L"learning-post-fail") {
            CandidateActionRegression::DropDispatcher(service);
            PumpUntil([&] { return CandidateActionRegression::References(service) == 1; });
          } else {
            const bool following = mode == L"learning";
            if (following) {
              ddskk::EngineState empty; empty.mode = L"hiragana";
              peer.Reply(empty); peer.Gate(); CandidateActionRegression::FollowingKey(service);
              const auto until = GetTickCount64() + 2000;
              while (!peer.Entered() && GetTickCount64() < until) Sleep(1);
              MSG queued;
              Require(peer.Entered() && (CandidateActionRegression::Learned(service) == 1 ||
                  PeekMessageW(&queued, nullptr, WM_APP + 0x4e5, WM_APP + 0x4e5, PM_NOREMOVE)),
                  "Following provider wire outran learning completion enqueue");
            }
            PumpUntil([&] { return CandidateActionRegression::Learned(service) == 1; });
            if (following) {
              PumpUntil([&] { return peer.Entered(); });
              Require(CandidateActionRegression::Pending(service), "Learning completion cleared newer provider pending state");
              peer.ReleaseGate();
            }
            PumpUntil([&] { return CandidateActionRegression::Idle(service) && CandidateActionRegression::References(service) == 1; });
            Require(CandidateActionRegression::Learned(service) == 1 && peer.Commits() == 1 &&
                store->BufferSnapshot() == prefix.text + commit.text, "Learning/word was duplicated or dropped");
          }
        }
        std::printf("PASS two-phase registration mode=%ls callback_us=%lld\n", mode.c_str(), static_cast<long long>(callback_us));
      } else {
      if (drop) {
        CandidateActionRegression::DropInline(service);
        PumpUntil([&] { return CandidateActionRegression::Idle(service); });
        Require(store->BufferSnapshot() == prefix.text + registration.registration_reading &&
            CandidateActionRegression::Composing(service), "Lost peer must materialize only unconfirmed reading, never draft");
      }
      peer.Reply(preedit); Key(service, context, 'G', true);
      PumpUntil([&] { return CandidateActionRegression::Idle(service) &&
          (!drop || store->BufferSnapshot() == prefix.text + preedit.text); });
      if (!drop) PumpUntil([&] { return inline_peer->Latest() == ddskk::local::Utf8(preedit.text); });
      Require(store->BufferSnapshot() == (drop ? prefix.text + preedit.text : prefix.text), "Restored reading altered confirmed prefix");
      ddskk::EngineState commit; commit.mode = L"hiragana"; commit.text = L"新語"; commit.cursor = 2;
      peer.Reply(registration); Key(service, context, VK_SPACE);
      PumpUntil([&] { return CandidateActionRegression::Idle(service); });
      peer.Reply(commit); Key(service, context, VK_RETURN);
      PumpUntil([&] { return CandidateActionRegression::Idle(service) && peer.Commits() == 1 &&
          store->BufferSnapshot() == prefix.text + commit.text; });
      Require(store->BufferSnapshot() == prefix.text + commit.text, "New word must commit exactly once at original anchor");
      Require(peer.Commits() == 1, "Provider word acknowledgement must occur once");
      std::puts("PASS INLINE actual TSF registration reading/draft/restore/commit; prefix preserved");
      }
    } else {
      CandidateActionRegression::Navigation(service, context, local);
      for (int index = 1; index <= 14; ++index) {
        Key(service, context, VK_SPACE); PumpUntil([&] { return CandidateActionRegression::Idle(service); });
        Require(CandidateActionRegression::Index(service) == index, "Space must advance exactly one across menu boundaries");
      }
      for (WPARAM key : {WPARAM(VK_LEFT), WPARAM(VK_UP), WPARAM(VK_RIGHT), WPARAM(VK_DOWN)}) {
        const int old = CandidateActionRegression::Index(service);
        Key(service, context, key); PumpUntil([&] { return CandidateActionRegression::Idle(service); });
        Require(CandidateActionRegression::Index(service) == old + ((key == VK_LEFT || key == VK_UP) ? -1 : 1), "Arrow must move one");
      }
      Key(service, context, VK_HOME); PumpUntil([&] { return CandidateActionRegression::Idle(service); });
      if (!local) peer.Gate();
      for (int n = 0; n < 10; ++n) Key(service, context, VK_SPACE);
      peer.ReleaseGate(); PumpUntil([&] { return CandidateActionRegression::Idle(service) && CandidateActionRegression::Index(service) == 10; });
      Key(service, context, VK_NEXT); PumpUntil([&] { return CandidateActionRegression::Idle(service); });
      Require(CandidateActionRegression::Index(service) == 11, "PageDown preserves 4 then 7 offsets");
      Key(service, context, VK_PRIOR); PumpUntil([&] { return CandidateActionRegression::Idle(service); });
      Require(CandidateActionRegression::Index(service) == 4, "PageUp preserves menu offsets");
      Key(service, context, VK_END); PumpUntil([&] { return CandidateActionRegression::Idle(service); });
      Require(CandidateActionRegression::Index(service) == 23, "End selects final candidate");
      Key(service, context, VK_NEXT); PumpUntil([&] { return CandidateActionRegression::Idle(service); });
      Require(CandidateActionRegression::Index(service) == 23, "PageDown must clamp without registration");
      Key(service, context, VK_SPACE);
      PumpUntil([&] { return CandidateActionRegression::Idle(service) && CandidateActionRegression::Registration(service); });
      std::printf("PASS actual OnTest/OnDown unit Space/arrows/rapid10/pages local=%d\n", local);
    }
    result = 0;
  } catch (const std::exception& error) { std::fprintf(stderr, "FAIL %s\n", error.what()); }
  if (service) { CandidateActionRegression::Detach(service); service->Release(); }
  inline_peer.reset();
  if (document) document->Pop(TF_POPF_ALL);
  if (context) context->Release(); if (store) store->Release(); if (document) document->Release();
  if (activated) manager->Deactivate(); if (manager) manager->Release(); if (window) DestroyWindow(window);
  CoUninitialize(); return result;
}
