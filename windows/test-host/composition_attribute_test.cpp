// Exercise production TextService edits against real TSF properties in a
// private in-memory document. No engine, registry, foreground input or Word.
#define wmain UnusedHarnessMain
#include "tsf_host.cpp"
#undef wmain
#include "../src/text_service.h"
#include <functional>
#include <stdexcept>

namespace {
void Require(bool value, const char* message) {
  if (!value) throw std::runtime_error(message);
}
void Check(HRESULT result, const char* message) {
  if (FAILED(result)) { std::printf("FAILED hr=%08lx %s\n", result, message); throw std::runtime_error(message); }
}
class TestEdit final : public ITfEditSession {
 public:
  explicit TestEdit(std::function<void(TfEditCookie)> body) : body_(std::move(body)) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
    if (!object) return E_POINTER;
    *object = nullptr;
    if (iid != IID_IUnknown && iid != IID_ITfEditSession) return E_NOINTERFACE;
    *object = this; AddRef(); return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override { auto refs = --refs_; if (!refs) delete this; return refs; }
  HRESULT STDMETHODCALLTYPE DoEditSession(TfEditCookie cookie) override {
    try { body_(cookie); return S_OK; }
    catch (const std::exception& error) { std::printf("FAIL %s\n", error.what()); return E_FAIL; }
  }
 private:
  ULONG refs_ = 1;
  std::function<void(TfEditCookie)> body_;
};
ITfRange* Span(ITfContext* context, TfEditCookie cookie, LONG start, LONG end) {
  ITfRange* range = nullptr; LONG moved = 0;
  Check(context->GetStart(cookie, &range), "GetStart");
  Check(range->ShiftEnd(cookie, end, &moved, nullptr), "ShiftEnd");
  Check(range->ShiftStart(cookie, start, &moved, nullptr), "ShiftStart");
  return range;
}
GUID AttributeAt(ITfContext* context, TfEditCookie cookie, LONG offset) {
  ITfRange* range = Span(context, cookie, offset, offset + 1);
  ITfProperty* property = nullptr;
  Check(context->GetProperty(GUID_PROP_ATTRIBUTE, &property), "GetProperty");
  VARIANT value; VariantInit(&value);
  Check(property->GetValue(cookie, range, &value), "GetValue");
  GUID guid = GUID_NULL;
  if (value.vt == VT_I4) {
    ITfCategoryMgr* categories = nullptr;
    Check(CoCreateInstance(CLSID_TF_CategoryMgr, nullptr, CLSCTX_INPROC_SERVER,
        IID_ITfCategoryMgr, reinterpret_cast<void**>(&categories)), "CategoryMgr");
    Check(categories->GetGUID(value.lVal, &guid), "GetGUID");
    categories->Release();
  }
  VariantClear(&value); property->Release(); range->Release();
  return guid;
}
// Refuse EndComposition once without changing the underlying document. Its
// canonical identity remains the real composition, including sink callbacks.
class RefusingComposition final : public ITfComposition {
 public:
  explicit RefusingComposition(ITfComposition* inner) : inner_(inner) { inner_->AddRef(); }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override { return inner_->QueryInterface(iid, object); }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override { auto refs = --refs_; if (!refs) delete this; return refs; }
  HRESULT STDMETHODCALLTYPE GetRange(ITfRange** range) override { return inner_->GetRange(range); }
  HRESULT STDMETHODCALLTYPE ShiftStart(TfEditCookie cookie, ITfRange* range) override { return inner_->ShiftStart(cookie, range); }
  HRESULT STDMETHODCALLTYPE ShiftEnd(TfEditCookie cookie, ITfRange* range) override { return inner_->ShiftEnd(cookie, range); }
  HRESULT STDMETHODCALLTYPE EndComposition(TfEditCookie cookie) override {
    if (refuse_) { refuse_ = false; return E_FAIL; }
    return inner_->EndComposition(cookie);
  }
 private:
  ~RefusingComposition() { inner_->Release(); }
  ULONG refs_ = 1;
  ITfComposition* inner_;
  bool refuse_ = true;
};
}

struct DisplayAttributeRegression {
  static void Attach(TextService* service, ITfThreadMgr* manager, TfClientId id) {
    service->thread_manager_ = manager; service->client_id_ = id;
  }
  static void Detach(TextService* service) { service->thread_manager_ = nullptr; }
  static void Apply(TextService* service, TfEditCookie cookie, ITfContext* context,
                    const std::wstring& text, bool preedit, bool candidate = false) {
    ddskk::EngineState state;
    state.mode = candidate ? L"candidate" : L"hiragana";
    state.text = text; state.composition_start = preedit ? 1 : -1;
    Check(service->ApplyEngineState(cookie, context, state), "ApplyEngineState");
  }
  static void Commit(TextService* service, TfEditCookie cookie, ITfContext* context,
                     DocumentStore* store, bool candidate) {
    Apply(service, cookie, context, L"▽かな", true, candidate);
    const LONG offset = store->CompositionStart();
    Require(AttributeAt(context, cookie, offset) ==
        (candidate ? GUID_DdskkCandidateAttribute : GUID_DdskkPreeditAttribute),
        "Preedit/candidate decoration disappeared");
    Apply(service, cookie, context, L"仮名", false);
    Require(!service->composition_, "Composition remained after successful commit");
    Require(AttributeAt(context, cookie, offset) == GUID_NULL,
            "IME underline property remained AFTER commit");
  }
  static void RefusedEnd(TextService* service, TfEditCookie cookie, ITfContext* context) {
    Apply(service, cookie, context, L"▽かな", true);
    auto* proxy = new RefusingComposition(service->composition_);
    service->composition_->Release(); service->composition_ = proxy;
    ddskk::EngineState committed; committed.mode = L"hiragana"; committed.text = L"仮名";
    Require(FAILED(service->ApplyEngineState(cookie, context, committed)), "End refusal was swallowed");
    Require(service->composition_ == proxy, "Failed EndComposition discarded active ownership");
    Apply(service, cookie, context, L"仮名", false);
    Require(!service->composition_, "Composition could not finish after refusal");
  }
  static void Pending(TextService* service, TfEditCookie cookie, ITfContext* context,
                       DocumentStore* store) {
    ddskk::EngineState pending; pending.mode = L"hiragana"; pending.pending_romaji = L"k";
    Check(service->ApplyEngineState(cookie, context, pending), "Pending romaji");
    Require(service->composition_ != nullptr, "Pending-only composition ended prematurely");
    Require(AttributeAt(context, cookie, store->CompositionStart()) == GUID_DdskkPreeditAttribute,
            "Pending-only decoration missing");
    Apply(service, cookie, context, L"か", false);
  }
  static void FailedText(TextService* service, TfEditCookie cookie, ITfContext* context,
                          DocumentStore* store) {
    Apply(service, cookie, context, L"▽かな", true);
    const auto before = store->BufferSnapshot(); const LONG start = store->CompositionStart();
    auto* active = service->composition_;
    store->FailNextSetText();
    ddskk::EngineState committed; committed.mode = L"hiragana"; committed.text = L"仮名";
    Require(FAILED(service->ApplyEngineState(cookie, context, committed)), "Failed text replacement swallowed");
    Require(service->composition_ == active && store->BufferSnapshot() == before,
            "Failed SetText changed composition ownership or document");
    Require(AttributeAt(context, cookie, start) == GUID_DdskkPreeditAttribute,
            "Failed SetText cleared active decoration");
    Apply(service, cookie, context, L"仮名", false);
  }
  static void FailedCleanup(TextService* service, TfEditCookie cookie, ITfContext* context) {
    Apply(service, cookie, context, L"▽かな", true);
    auto* active = service->composition_; ITfRange* range = nullptr;
    Check(active->GetRange(&range), "Cleanup fixture range");
    Require(FAILED(ClearImeDisplayAttributes(static_cast<TfEditCookie>(-1), range)),
            "Cleanup without an edit cookie unexpectedly succeeded");
    Require(service->composition_ == active, "Cleanup failure released active composition");
    Require(AttributeAt(context, cookie, CurrentStart(active)) == GUID_DdskkPreeditAttribute,
            "Rejected cleanup erased active decoration");
    range->Release();
    Apply(service, cookie, context, L"仮名", false);
  }
  static LONG CurrentStart(ITfComposition* composition) {
    ITfRange* range = nullptr; Check(composition->GetRange(&range), "Composition range");
    ITfRangeACP* acp = nullptr; Check(range->QueryInterface(IID_ITfRangeACP, reinterpret_cast<void**>(&acp)), "Range ACP");
    LONG start = 0, length = 0; Check(acp->GetExtent(&start, &length), "Range extent");
    acp->Release(); range->Release(); return start;
  }
  static void Settle(TextService* service, ITfContext* context, bool cancel) {
    if (cancel) service->ForceCancelComposition(context);
    else service->SettleContextComposition(context);
    Require(!service->composition_, "Settled composition retained ownership");
  }
  static void DelayedAck(TextService* service, TfEditCookie cookie, ITfContext* context) {
    Apply(service, cookie, context, L"▽かな", true);
    auto* old = service->composition_; old->AddRef();
    Apply(service, cookie, context, L"仮名", false);
    Apply(service, cookie, context, L"▽つぎ", true);
    auto* current = service->composition_;
    // The real synchronous sink was exercised above. Requeue the old identity
    // to model the same acknowledgment arriving after a newer composition.
    service->TrackEndingComposition(old);
    Check(service->OnCompositionTerminated(cookie, old), "Delayed acknowledgment");
    Require(service->composition_ == current, "Old acknowledgment cleared newer composition");
    ITfRange* range = nullptr; Check(current->GetRange(&range), "Current composition range");
    ITfRangeACP* acp = nullptr; Check(range->QueryInterface(IID_ITfRangeACP, reinterpret_cast<void**>(&acp)), "Current ACP");
    LONG start = 0, length = 0; Check(acp->GetExtent(&start, &length), "Current extent");
    Require(AttributeAt(context, cookie, start) == GUID_DdskkPreeditAttribute,
            "Old acknowledgment erased newer decoration");
    acp->Release(); range->Release(); old->Release();
    Apply(service, cookie, context, L"次", false);
  }
  static void Ownership(TextService* service, TfEditCookie cookie, ITfContext* context) {
    ITfRange* all = nullptr;
    Check(context->GetStart(cookie, &all), "GetStart");
    Check(all->SetText(cookie, 0, L"abcdef", 6), "Fixture SetText");
    all->Release();
    const GUID foreign = {0xa0ac7368, 0xa810, 0x442d, {0xa4,0xee,0x11,0x93,0xd9,0x7e,0x88,0x14}};
    ITfRange* owned = Span(context, cookie, 0, 2);
    ITfRange* candidate = Span(context, cookie, 2, 4);
    ITfRange* other = Span(context, cookie, 4, 6);
    Check(service->ApplyDisplayAttribute(cookie, context, owned, GUID_DdskkConvertedAttribute), "Owned attribute");
    Check(service->ApplyDisplayAttribute(cookie, context, candidate, GUID_DdskkCandidateAttribute), "Candidate attribute");
    Check(service->ApplyDisplayAttribute(cookie, context, other, foreign), "Foreign attribute");
    ITfRange* partial = Span(context, cookie, 1, 5);
    Check(ClearImeDisplayAttributes(cookie, partial), "Partial cleanup");
    Require(AttributeAt(context, cookie, 0) == GUID_DdskkConvertedAttribute, "Cleanup escaped owned range");
    Require(AttributeAt(context, cookie, 1) == GUID_NULL, "Owned committed prefix retained decoration");
    Require(AttributeAt(context, cookie, 2) == GUID_NULL, "Second owned attribute span retained decoration");
    Require(AttributeAt(context, cookie, 4) == foreign, "Foreign display attribute was erased");
    partial->Release(); owned->Release(); candidate->Release(); other->Release();
  }
  static ITfCompositionView* BeginTermination(TextService* service, TfEditCookie cookie, ITfContext* context) {
    Apply(service, cookie, context, L"▽かな", true);
    ITfCompositionView* view = nullptr;
    Check(service->composition_->QueryInterface(IID_ITfCompositionView,
        reinterpret_cast<void**>(&view)), "Composition view");
    return view;
  }
  static void UnknownOwnership(TextService* service, TfEditCookie cookie, ITfContext* context) {
    ITfRange* all = nullptr;
    Check(context->GetStart(cookie, &all), "Unknown atom fixture start");
    Check(all->SetText(cookie, 0, L"abcd", 4), "Unknown atom fixture text");
    all->Release();
    ITfRange* unknown = Span(context, cookie, 0, 2);
    ITfRange* owned = Span(context, cookie, 2, 4);
    ITfProperty* property = nullptr;
    Check(context->GetProperty(GUID_PROP_ATTRIBUTE, &property), "Unknown atom property");
    VARIANT value; VariantInit(&value); value.vt = VT_I4; value.lVal = 0x7fffffff;
    Check(property->SetValue(cookie, unknown, &value), "Unknown atom fixture value");
    Check(service->ApplyDisplayAttribute(cookie, context, owned, GUID_DdskkPreeditAttribute), "Adjacent owned attribute");
    all = Span(context, cookie, 0, 4);
    Check(ClearImeDisplayAttributes(cookie, all), "Cleanup beside unknown atom");
    Require(AttributeAt(context, cookie, 2) == GUID_NULL, "Unknown atom blocked adjacent owned cleanup");
    VARIANT remaining; VariantInit(&remaining);
    Check(property->GetValue(cookie, unknown, &remaining), "Read preserved unknown atom");
    Require(remaining.vt == VT_I4 && remaining.lVal == value.lVal, "Unknown atom was erased");
    VariantClear(&remaining); property->Release(); unknown->Release(); owned->Release(); all->Release();
  }
};

int wmain() {
  ITfThreadMgr* manager = nullptr; ITfDocumentMgr* document = nullptr;
  ITfContext* context = nullptr; DocumentStore* store = nullptr; TextService* service = nullptr;
  HWND window = nullptr; TfClientId id = TF_CLIENTID_NULL; bool activated = false;
  int result = 1;
  Check(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED), "CoInitializeEx");
  try {
    window = CreateHiddenWindow(GetModuleHandleW(nullptr));
    Require(window != nullptr, "Private test window unavailable");
    Check(CoCreateInstance(CLSID_TF_ThreadMgr, nullptr, CLSCTX_INPROC_SERVER,
        IID_ITfThreadMgr, reinterpret_cast<void**>(&manager)), "ThreadMgr");
    Check(manager->Activate(&id), "Activate"); activated = true;
    Check(manager->CreateDocumentMgr(&document), "CreateDocumentMgr");
    store = new DocumentStore(window); TfEditCookie cookie = 0;
    Check(document->CreateContext(id, 0, static_cast<ITextStoreACP*>(store), &context, &cookie), "CreateContext");
    Check(document->Push(context), "Push");
    service = new TextService(); DisplayAttributeRegression::Attach(service, manager, id);
    auto edit = [&](std::function<void(TfEditCookie)> body) {
      auto* session = new TestEdit(std::move(body)); HRESULT outcome = E_FAIL;
      const HRESULT request = context->RequestEditSession(id, session, TF_ES_SYNC | TF_ES_READWRITE, &outcome);
      session->Release(); Check(request, "RequestEditSession"); Check(outcome, "EditSession");
    };
    edit([&](TfEditCookie ec) { DisplayAttributeRegression::Commit(service, ec, context, store, false); });
    std::puts("PASS direct-commit property cleared; preedit decoration retained");
    edit([&](TfEditCookie ec) { DisplayAttributeRegression::Commit(service, ec, context, store, true); });
    std::puts("PASS candidate-confirm property cleared; candidate decoration retained");
    edit([&](TfEditCookie ec) { DisplayAttributeRegression::RefusedEnd(service, ec, context); });
    std::puts("PASS refused EndComposition retains ownership and can finish");
    edit([&](TfEditCookie ec) { DisplayAttributeRegression::Pending(service, ec, context, store); });
    std::puts("PASS pending-only preedit retains composition and decoration");
    edit([&](TfEditCookie ec) { DisplayAttributeRegression::FailedText(service, ec, context, store); });
    std::puts("PASS failed SetText preserves document, composition and decoration");
    edit([&](TfEditCookie ec) { DisplayAttributeRegression::FailedCleanup(service, ec, context); });
    std::puts("PASS invalid-cookie cleanup fails without releasing composition or decoration");
    edit([&](TfEditCookie ec) { DisplayAttributeRegression::DelayedAck(service, ec, context); });
    std::puts("PASS delayed old acknowledgment preserves newer composition and decoration");
    ITfCompositionView* view = nullptr; LONG start = 0;
    edit([&](TfEditCookie ec) { view = DisplayAttributeRegression::BeginTermination(service, ec, context); start = store->CompositionStart(); });
    ITfContextOwnerCompositionServices* owner = nullptr;
    Check(context->QueryInterface(IID_ITfContextOwnerCompositionServices, reinterpret_cast<void**>(&owner)), "Owner services");
    Check(owner->TerminateComposition(view), "App-driven termination"); owner->Release(); view->Release();
    edit([&](TfEditCookie ec) { Require(AttributeAt(context, ec, start) == GUID_NULL, "App termination retained underline"); });
    std::puts("PASS app-driven termination clears property");
    for (bool cancel : {false, true}) {
      edit([&](TfEditCookie ec) { DisplayAttributeRegression::Apply(service, ec, context, L"▽かな", true); start = store->CompositionStart(); });
      DisplayAttributeRegression::Settle(service, context, cancel);
      edit([&](TfEditCookie ec) { Require(AttributeAt(context, ec, start) == GUID_NULL, "Settle/cancel retained underline"); });
      std::puts(cancel ? "PASS force-cancel clears property" : "PASS focus-settle clears property");
    }
    edit([&](TfEditCookie ec) { DisplayAttributeRegression::Ownership(service, ec, context); });
    std::puts("PASS partial-range cleanup preserves uncommitted prefix and foreign formatting");
    edit([&](TfEditCookie ec) { DisplayAttributeRegression::UnknownOwnership(service, ec, context); });
    std::puts("PASS unknown foreign atom survives without blocking adjacent owned cleanup");
    result = 0;
    std::puts("PASS composition-attributes cases=12 real-tsf=1");
  } catch (const std::exception& error) { std::printf("FAIL %s\n", error.what()); }
  if (service) { DisplayAttributeRegression::Detach(service); service->Release(); }
  if (document) document->Pop(TF_POPF_ALL);
  if (context) context->Release(); if (store) store->Release(); if (document) document->Release();
  if (activated) manager->Deactivate(); if (manager) manager->Release();
  if (window) DestroyWindow(window); CoUninitialize();
  return result;
}
