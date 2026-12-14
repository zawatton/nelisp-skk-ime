// SPDX-License-Identifier: GPL-3.0-or-later
// Permanent native tests for the opt-in background dispatcher. The engine is a
// scripted FAKE backend (model-free): this proves ordering/serialization and
// publication rules of the real dispatcher, never conversion quality.
#include "background_dispatcher.h"
#include "background_input.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace ddskk;
using namespace std::chrono;

namespace {
int g_pass = 0, g_fail = 0;
void Check(bool ok, const char* name) {
  if (ok) ++g_pass; else { ++g_fail; std::printf("FAIL %s\n", name); }
}
#define CHECK(expr) Check((expr), #expr)

// Negative controls: deliberately violate the contract in the FAKE so the
// matching test must go RED (exit nonzero, fail>0).
std::string g_negative;

BackgroundReply Ok(const std::wstring& text, uint64_t proposal = 0, bool pending = true) {
  BackgroundReply r;
  r.ok = true;
  r.state.emplace();
  r.state->mode = L"hiragana";
  r.state->text = text;
  r.proposal = proposal;
  r.pending = pending;
  r.has_proposal = r.has_pending = true;  // canonical POLL reply carries both keyed fields
  return r;
}

// PUBLISH/DISCARD acknowledgement: a plain STATE line with no proposal/pending.
BackgroundReply Ack(const std::wstring& text) {
  BackgroundReply r = Ok(text, 0, false);
  r.has_proposal = r.has_pending = false;
  return r;
}

std::string Narrow(const std::u32string& s) {
  std::string out;
  for (char32_t c : s) out.push_back(static_cast<char>(c));
  return out;
}

class Fake final : public BackgroundBackend {
 public:
  std::mutex m;
  std::condition_variable cv;
  std::vector<std::string> log;
  bool gate_closed = false, cancelled = false, recover_ok = true;
  int fail_feeds = 0;
  std::deque<BackgroundReply> polls;
  std::wstring text;

  void Log(const std::string& s) { log.push_back(s); }
  std::vector<std::string> Log() { std::lock_guard<std::mutex> l(m); return log; }
  size_t Count(const std::string& prefix) {
    std::lock_guard<std::mutex> l(m);
    return std::count_if(log.begin(), log.end(), [&](const std::string& e) { return e.rfind(prefix, 0) == 0; });
  }
  long Index(const std::string& entry) {
    std::lock_guard<std::mutex> l(m);
    for (size_t i = 0; i < log.size(); ++i) if (log[i] == entry) return static_cast<long>(i);
    return -1;
  }
  void OpenGate() { std::lock_guard<std::mutex> l(m); gate_closed = false; cv.notify_all(); }
  void CloseGate() { std::lock_guard<std::mutex> l(m); gate_closed = true; }
  void QueuePoll(BackgroundReply r) { std::lock_guard<std::mutex> l(m); polls.push_back(std::move(r)); }

  BackgroundReply Feed(const std::u32string& keys) override {
    std::unique_lock<std::mutex> l(m);
    Log("FEED:" + Narrow(keys));
    cv.wait(l, [&] { return !gate_closed || cancelled; });
    if (cancelled) return {};
    if (fail_feeds > 0) { --fail_feeds; return {}; }
    for (char32_t c : keys) text.push_back(static_cast<wchar_t>(c));
    return Ok(text);
  }
  BackgroundReply Control(EngineControl c) override {
    std::lock_guard<std::mutex> l(m);
    Log(c == EngineControl::kCommit ? "CTRL:commit" : "CTRL:other");
    if (c == EngineControl::kCommit) {
      if (g_negative == "drop-commit") { text.clear(); return Ok(L"", 0, false); }
      std::wstring done = L"確定" + text;
      text.clear();
      auto r = Ok(L"", 0, false);
      r.state->registration_reading = done;  // carries the committed text in the model
      return r;
    }
    return Ok(text);
  }
  BackgroundReply Select(unsigned i, bool) override {
    std::lock_guard<std::mutex> l(m); Log("SELECT:" + std::to_string(i)); return Ok(text);
  }
  BackgroundReply Reset() override {
    std::lock_guard<std::mutex> l(m); Log("RESET"); text.clear(); return Ok(L"", 0, false);
  }
  BackgroundReply Poll() override {
    std::lock_guard<std::mutex> l(m);
    Log("POLL");
    if (g_negative == "publish-on-poll") Log("PUBLISH:early");
    if (polls.empty()) return Ok(text, 0, false);
    auto r = std::move(polls.front());
    polls.pop_front();
    return r;
  }
  BackgroundReply Publish(uint64_t t) override {
    std::lock_guard<std::mutex> l(m); Log("PUBLISH:" + std::to_string(t)); return Ack(text);
  }
  bool Discard(uint64_t t) override {
    std::lock_guard<std::mutex> l(m); Log("DISCARD:" + std::to_string(t)); return true;
  }
  bool Recover() override {
    std::lock_guard<std::mutex> l(m); Log("RECOVER"); return recover_ok;
  }
  void CancelPendingIo() override {
    std::lock_guard<std::mutex> l(m); cancelled = true; cv.notify_all();
  }
};

template <class P>
bool WaitFor(P pred, int ms = 3000) {
  const auto end = steady_clock::now() + milliseconds(ms);
  while (steady_clock::now() < end) {
    if (pred()) return true;
    std::this_thread::sleep_for(milliseconds(1));
  }
  return pred();
}

struct Harness {
  Fake fake;
  std::atomic<int> notifies{0};
  std::vector<BackgroundEvent> events;
  BackgroundDispatcher d;
  explicit Harness(size_t limit = 64)
      : d(&fake, [this] { ++notifies; }, MakeOptions(limit)) { d.SetGeneration(1); }
  static BackgroundDispatcher::Options MakeOptions(size_t limit) {
    BackgroundDispatcher::Options options;
    options.queue_limit = limit;
    options.poll_interval_ms = 5;
    return options;
  }
  void Pump() { d.TakeEvents(&events); }
  size_t Count(BackgroundEvent::Kind k) {
    Pump();
    return std::count_if(events.begin(), events.end(), [&](auto& e) { return e.kind == k; });
  }
  // Display every ordered reply so idle polling may start.
  void AckAll() {
    Pump();
    for (auto& e : events)
      if (e.kind != BackgroundEvent::Kind::Proposal) d.Displayed(e.seq);
  }
};

BackgroundCommand Text(const char32_t* s) { BackgroundCommand c; c.text = s; return c; }
BackgroundCommand Ctl(EngineControl e) {
  BackgroundCommand c; c.kind = BackgroundCommand::Kind::Control; c.control = e; return c;
}

void TestCodec() {
  const std::string head = "STATE hiragana 0 -1 - - -1 -";
  auto r = ParseBackgroundStateResponse(head + " proposal=18446744073709551615 pending=1");
  CHECK(r && r->has_proposal && r->has_pending && r->proposal == 18446744073709551615ull && r->pending && r->state);
  r = ParseBackgroundStateResponse(head + " proposal=0 pending=1");  // token 0 = none, pending may be true
  CHECK(r && r->has_proposal && r->proposal == 0 && r->pending);
  r = ParseBackgroundStateResponse(head + " proposal=0 pending=0");
  CHECK(r && r->proposal == 0 && !r->pending && r->has_pending);
  r = ParseBackgroundStateResponse(head + " pending=1 proposal=7\n");  // either order, trailing newline
  CHECK(r && r->proposal == 7 && r->pending);
  r = ParseBackgroundStateResponse(head);  // PUBLISH/DISCARD plain STATE
  CHECK(r && !r->has_proposal && !r->has_pending && r->proposal == 0 && !r->pending && r->state);
  // The old upper-case native contract is NOT the producer's form.
  CHECK(!ParseBackgroundStateResponse(head + " PROPOSAL 5 PENDING 1"));
  CHECK(!ParseBackgroundStateResponse(head + " proposal=x pending=1"));
  CHECK(!ParseBackgroundStateResponse(head + " proposal=18446744073709551616 pending=1"));  // overflow
  CHECK(!ParseBackgroundStateResponse(head + " proposal=007 pending=1"));                    // leading zero
  CHECK(!ParseBackgroundStateResponse(head + " proposal=-1 pending=1"));
  CHECK(!ParseBackgroundStateResponse(head + " proposal= pending=1"));
  CHECK(!ParseBackgroundStateResponse(head + " proposal=5 pending=2"));
  CHECK(!ParseBackgroundStateResponse(head + " proposal=5 proposal=6 pending=1"));  // duplicate
  CHECK(!ParseBackgroundStateResponse(head + " proposal=5 pending=1 pending=0"));
  CHECK(!ParseBackgroundStateResponse(head + " proposal=5 pending=1 other=1"));  // unknown key
  CHECK(!ParseBackgroundStateResponse("ERR SESSION LOST"));
  CHECK(!ParseBackgroundStateResponse("ERR TOKEN proposal=1 pending=0"));
  CHECK(EncodePollRequest() == "POLL\n");
  CHECK(EncodePublishRequest(7) == "PUBLISH 7\n" && EncodeDiscardRequest(7) == "DISCARD 7\n");
  CHECK(EncodePublishRequest(0).empty() && EncodeDiscardRequest(0).empty());
}

void TestOrderingAndCoalescing() {
  Harness h;
  h.fake.CloseGate();
  CHECK(h.d.Submit(Text(U"x"), 1) == BackgroundDispatcher::SubmitResult::Queued);
  WaitFor([&] { return h.fake.Count("FEED:") == 1; });  // worker now blocked in x
  CHECK(h.d.Submit(Text(U"a"), 1) == BackgroundDispatcher::SubmitResult::Queued);
  CHECK(h.d.Submit(Text(U"b"), 1) == BackgroundDispatcher::SubmitResult::Coalesced);
  CHECK(h.d.Submit(Text(U"c"), 1) == BackgroundDispatcher::SubmitResult::Coalesced);
  CHECK(h.d.Submit(Ctl(EngineControl::kConvert), 1) == BackgroundDispatcher::SubmitResult::Queued);
  CHECK(h.d.Submit(Text(U"d"), 1) == BackgroundDispatcher::SubmitResult::Queued);  // never across control
  CHECK(h.d.Submit(Ctl(EngineControl::kCommit), 1) == BackgroundDispatcher::SubmitResult::Queued);
  CHECK(h.d.Submit(Text(U"e"), 1) == BackgroundDispatcher::SubmitResult::Queued);  // never across commit
  h.fake.OpenGate();
  WaitFor([&] { return h.fake.Count("FEED:e") == 1; });
  const auto log = h.fake.Log();
  const std::vector<std::string> expect{"FEED:x", "FEED:abc", "CTRL:other", "FEED:d", "CTRL:commit", "FEED:e"};
  CHECK(std::vector<std::string>(log.begin(), log.begin() + std::min(log.size(), expect.size())) == expect);
  h.Pump();
  uint64_t last = 0; bool ordered = true;
  for (auto& e : h.events) { ordered = ordered && e.seq > last; last = e.seq; }
  CHECK(ordered);
  // A different context generation never merges, and is rejected up front.
  Harness g;
  g.fake.CloseGate();
  g.d.Submit(Text(U"x"), 1);
  WaitFor([&] { return g.fake.Count("FEED:") == 1; });
  g.d.Submit(Text(U"a"), 1);
  g.d.SetGeneration(2);
  CHECK(g.d.Submit(Text(U"b"), 1) == BackgroundDispatcher::SubmitResult::Stale);
  CHECK(g.d.Submit(Text(U"c"), 2) == BackgroundDispatcher::SubmitResult::Queued);
  g.fake.OpenGate();
  WaitFor([&] { return g.fake.Count("FEED:c") == 1; });
  CHECK(g.fake.Count("FEED:a") == 0 && g.fake.Count("FEED:b") == 0);
}

void TestQueueBound() {
  Harness h(2);
  h.fake.CloseGate();
  h.d.Submit(Text(U"x"), 1);
  WaitFor([&] { return h.fake.Count("FEED:") == 1; });
  CHECK(h.d.Submit(Ctl(EngineControl::kConvert), 1) == BackgroundDispatcher::SubmitResult::Queued);
  CHECK(h.d.Submit(Ctl(EngineControl::kConvert), 1) == BackgroundDispatcher::SubmitResult::Queued);
  CHECK(h.d.Submit(Ctl(EngineControl::kConvert), 1) == BackgroundDispatcher::SubmitResult::Full);  // explicit
  h.fake.OpenGate();
  WaitFor([&] { return h.fake.Count("CTRL:other") == 2; });
  CHECK(h.fake.Count("CTRL:other") == 2);
}

// Concrete bug: SetGeneration only changed the stamp, so old queued FEED and
// control still executed against the new context.
void TestStaleQueuedCommandsRejected() {
  Harness h;
  h.fake.CloseGate();
  h.d.Submit(Text(U"x"), 1);  // in flight when the context changes
  WaitFor([&] { return h.fake.Count("FEED:") == 1; });
  h.d.Submit(Text(U"old"), 1);
  h.d.Submit(Ctl(EngineControl::kCommit), 1);
  if (g_negative != "skip-barrier") h.d.SetGeneration(2);  // negative: caller forgets the barrier
  BackgroundCommand reset; reset.kind = BackgroundCommand::Kind::Reset;
  h.d.Submit(reset, g_negative == "skip-barrier" ? 1 : 2);
  h.d.Submit(Text(U"new"), g_negative == "skip-barrier" ? 1 : 2);
  h.fake.OpenGate();
  WaitFor([&] { return h.fake.Count("FEED:new") == 1; });
  CHECK(h.fake.Count("FEED:old") == 0 && h.fake.Count("CTRL:commit") == 0);  // never run in the new context
  h.Pump();
  size_t cancelled = 0; bool preserved_text = false, preserved_control = false, scope = true;
  for (auto& e : h.events) {
    if (e.kind != BackgroundEvent::Kind::Cancelled) continue;
    ++cancelled;
    scope = scope && e.generation == 1;
    if (e.command.kind == BackgroundCommand::Kind::Text && e.command.text == U"old") preserved_text = true;
    if (e.command.kind == BackgroundCommand::Kind::Control && e.command.control == EngineControl::kCommit)
      preserved_control = true;
  }
  CHECK(cancelled == 2 && preserved_text && preserved_control && scope);  // explicit, data kept
  // The in-flight command's reply keeps its intended (old) generation.
  bool inflight_stamped = false;
  for (auto& e : h.events)
    if (e.kind == BackgroundEvent::Kind::Reply && e.origin == BackgroundCommand::Kind::Text && e.generation == 1)
      inflight_stamped = true;
  CHECK(inflight_stamped);
  CHECK(h.fake.Index("RESET") < h.fake.Index("FEED:new"));
}

// Bounded event queue: the worker waits (back-pressure) rather than dropping a
// commit/control reply while the UI is not draining.
void TestEventQueueBoundedNoLoss() {
  BackgroundDispatcher::Options options;
  options.event_limit = 3;
  options.poll_interval_ms = 5;
  Fake fake;
  std::atomic<int> notifies{0};
  BackgroundDispatcher d(&fake, [&] { ++notifies; }, options);
  d.SetGeneration(1);
  for (int i = 0; i < 6; ++i) d.Submit(Ctl(EngineControl::kConvert), 1);
  d.Submit(Ctl(EngineControl::kCommit), 1);
  std::this_thread::sleep_for(milliseconds(80));
  CHECK(fake.Count("CTRL:") <= 3);  // paused at the event limit, nothing dropped
  std::vector<BackgroundEvent> events;
  for (int rounds = 0; rounds < 200 && events.size() < 7; ++rounds) {
    d.TakeEvents(&events);
    std::this_thread::sleep_for(milliseconds(2));
  }
  CHECK(events.size() == 7);
  CHECK(fake.Count("CTRL:commit") == 1 && !events.empty() &&
        events.back().state.registration_reading == L"確定");  // the commit reply arrived last, intact
  uint64_t last = 0; bool ordered = true;
  for (auto& e : events) { ordered = ordered && e.seq > last; last = e.seq; }
  CHECK(ordered);
}

void TestNoUiWaitOnBlockedBackend() {
  Harness h;
  h.fake.CloseGate();  // models a long backend call: it never answers until released
  h.d.Submit(Text(U"k"), 1);
  WaitFor([&] { return h.fake.Count("FEED:") == 1; });
  const auto start = steady_clock::now();
  for (int i = 0; i < 20; ++i) {
    h.d.Submit(i % 2 ? Text(U"z") : Ctl(EngineControl::kConvert), 1);
    h.d.TakeEvents(&h.events);
    h.d.Displayed(0);
    h.d.InputPending();
  }
  CHECK(duration_cast<milliseconds>(steady_clock::now() - start).count() < 100);
  const auto stop_start = steady_clock::now();
  h.d.Stop();  // cancels the stuck call and joins
  CHECK(duration_cast<milliseconds>(steady_clock::now() - stop_start).count() < 1000);
  CHECK(h.d.Submit(Text(U"q"), 1) == BackgroundDispatcher::SubmitResult::Stopped);
}

void TestOnePollAndNoPollBeforeDisplay() {
  Harness h;
  h.d.Submit(Text(U"k"), 1);
  WaitFor([&] { return h.fake.Count("FEED:") == 1; });
  std::this_thread::sleep_for(milliseconds(60));
  CHECK(h.fake.Count("POLL") == 0);  // prior feed not displayed yet
  h.fake.QueuePoll(Ok(L"候補", 41, true));
  h.AckAll();
  WaitFor([&] { return h.Count(BackgroundEvent::Kind::Proposal) == 1; });
  std::this_thread::sleep_for(milliseconds(80));
  CHECK(h.fake.Count("POLL") == 1);  // exactly one POLL while a proposal awaits the UI
  CHECK(h.Count(BackgroundEvent::Kind::Proposal) == 1);
  CHECK(h.d.Decide(41, true));
  WaitFor([&] { return h.fake.Count("PUBLISH:41") == 1; });
  CHECK(h.fake.Count("PUBLISH:41") == 1 && h.fake.Index("PUBLISH:41") > h.fake.Index("POLL"));
  CHECK(!h.d.Decide(41, true));  // token settled once
  CHECK(h.fake.Count("PUBLISH:early") == 0);  // POLL itself never publishes
}

// WIRE: the PUBLISH ack is a plain STATE (no pending field). It must not stop
// polls that a prior pending=1 reply asked for.
void TestPublishAckWithoutPendingKeepsPolling() {
  Harness h;
  h.d.Submit(Text(U"k"), 1);
  WaitFor([&] { return h.fake.Count("FEED:") == 1; });
  h.fake.QueuePoll(Ok(L"候補", 45, true));   // proposal with pending=1
  h.fake.QueuePoll(Ok(L"候補2", 46, false)); // later proposal, nothing more pending
  h.AckAll();
  WaitFor([&] { return h.Count(BackgroundEvent::Kind::Proposal) == 1; });
  CHECK(h.d.Decide(45, true));
  WaitFor([&] { return h.fake.Count("PUBLISH:45") == 1; });
  WaitFor([&] { return h.fake.Count("POLL") >= 2; });
  CHECK(h.fake.Count("POLL") >= 2);  // polling continued after the ack-without-pending
  WaitFor([&] { h.Pump(); return h.Count(BackgroundEvent::Kind::Proposal) == 2; });
  CHECK(h.d.Decide(46, true));
  WaitFor([&] { return h.fake.Count("PUBLISH:46") == 1; });
  std::this_thread::sleep_for(milliseconds(60));
  const size_t polls = h.fake.Count("POLL");
  std::this_thread::sleep_for(milliseconds(60));
  CHECK(h.fake.Count("POLL") == polls);  // proposal=46 pending=0 then idle-polls stopped
}

void TestPollWithoutPendingFieldIsWireFailure() {
  Harness h;
  h.d.Submit(Text(U"k"), 1);
  WaitFor([&] { return h.fake.Count("FEED:") == 1; });
  auto bad = Ok(L"x", 0, true);
  bad.has_pending = false;  // POLL reply lacking the canonical keyed fields
  h.fake.QueuePoll(bad);
  h.AckAll();
  WaitFor([&] { h.Pump(); return h.Count(BackgroundEvent::Kind::Failed) == 1; });
  CHECK(h.Count(BackgroundEvent::Kind::Failed) == 1);
}

void TestPollStopsWhenNoPending() {
  Harness h;
  h.d.Submit(Text(U"k"), 1);
  WaitFor([&] { return h.fake.Count("FEED:") == 1; });
  h.AckAll();
  WaitFor([&] { return h.fake.Count("POLL") >= 1; });
  std::this_thread::sleep_for(milliseconds(60));
  CHECK(h.fake.Count("POLL") == 1);  // pending=false: polling stopped
  h.d.Submit(Ctl(EngineControl::kCommit), 1);  // empty composition afterwards
  WaitFor([&] { return h.fake.Count("CTRL:commit") == 1; });
  h.AckAll();
  std::this_thread::sleep_for(milliseconds(60));
  CHECK(h.fake.Count("POLL") == 1);
}

void TestKeyBeforeApplyDiscards() {
  Harness h;
  h.d.Submit(Text(U"k"), 1);
  WaitFor([&] { return h.fake.Count("FEED:") == 1; });
  h.fake.QueuePoll(Ok(L"候補", 51, true));
  h.AckAll();
  WaitFor([&] { return h.Count(BackgroundEvent::Kind::Proposal) == 1; });
  h.d.Submit(Ctl(EngineControl::kCommit), 1);  // Enter before the UI applied
  WaitFor([&] { return h.fake.Count("CTRL:commit") == 1; });
  CHECK(h.fake.Count("DISCARD:51") == 1);
  CHECK(h.fake.Index("DISCARD:51") < h.fake.Index("CTRL:commit"));
  CHECK(h.fake.Count("PUBLISH:51") == 0);  // Enter cannot commit the unseen candidate
  CHECK(!h.d.Decide(51, true));            // late UI apply is rejected
}

void TestInvalidateDiscardsWithoutCancellingInput() {
  Harness h;
  h.d.Submit(Text(U"k"), 1);
  WaitFor([&] { return h.fake.Count("FEED:") == 1; });
  h.fake.QueuePoll(Ok(L"候補", 55, true));
  h.AckAll();
  WaitFor([&] { return h.Count(BackgroundEvent::Kind::Proposal) == 1; });
  h.d.Invalidate();  // focus/selection changed while the proposal awaits the UI
  WaitFor([&] { return h.fake.Count("DISCARD:55") == 1; });
  CHECK(h.fake.Count("DISCARD:55") == 1 && h.fake.Count("PUBLISH:55") == 0);
  CHECK(h.d.Submit(Text(U"m"), 1) == BackgroundDispatcher::SubmitResult::Queued);  // input not cancelled
  WaitFor([&] { return h.fake.Count("FEED:m") == 1; });
  CHECK(h.fake.Count("FEED:m") == 1);
}

void TestApplyThenPublishBeforeCommit() {
  Harness h;
  h.d.Submit(Text(U"k"), 1);
  WaitFor([&] { return h.fake.Count("FEED:") == 1; });
  h.fake.QueuePoll(Ok(L"候補", 61, true));
  h.AckAll();
  WaitFor([&] { return h.Count(BackgroundEvent::Kind::Proposal) == 1; });
  CHECK(h.d.Decide(61, true));                 // edit session applied
  h.d.Submit(Ctl(EngineControl::kCommit), 1);  // Enter right after
  WaitFor([&] { return h.fake.Count("CTRL:commit") == 1; });
  CHECK(h.fake.Index("PUBLISH:61") >= 0 && h.fake.Index("PUBLISH:61") < h.fake.Index("CTRL:commit"));
  CHECK(h.fake.Count("DISCARD:61") == 0);
}

void TestRejectedApplyDiscards() {
  Harness h;
  h.d.Submit(Text(U"k"), 1);
  WaitFor([&] { return h.fake.Count("FEED:") == 1; });
  h.fake.QueuePoll(Ok(L"候補", 71, true));
  h.AckAll();
  WaitFor([&] { return h.Count(BackgroundEvent::Kind::Proposal) == 1; });
  CHECK(h.d.Decide(71, false));  // edit rejected / request failed / destructor w/o apply
  WaitFor([&] { return h.fake.Count("DISCARD:71") == 1; });
  CHECK(h.fake.Count("DISCARD:71") == 1 && h.fake.Count("PUBLISH:71") == 0);
}

void TestStaleContext() {
  Harness h;
  h.d.Submit(Text(U"k"), 1);
  WaitFor([&] { return h.fake.Count("FEED:") == 1; });
  h.fake.QueuePoll(Ok(L"候補", 81, true));
  h.AckAll();
  WaitFor([&] { return h.Count(BackgroundEvent::Kind::Proposal) == 1; });
  h.d.SetGeneration(2);  // focus/context changed while the proposal awaits the UI
  WaitFor([&] { return h.fake.Count("DISCARD:81") == 1; });
  CHECK(h.fake.Count("DISCARD:81") == 1 && h.fake.Count("PUBLISH:81") == 0);
  h.Pump();
  for (auto& e : h.events)
    if (e.kind == BackgroundEvent::Kind::Proposal) CHECK(e.generation == 1);  // UI can reject the wrong doc
  // A proposal produced after the context already changed is dropped at once.
  Harness g;
  g.d.Submit(Text(U"k"), 1);
  WaitFor([&] { return g.fake.Count("FEED:") == 1; });
  g.fake.QueuePoll(Ok(L"候補", 82, true));
  g.d.SetGeneration(5);
  g.AckAll();
  WaitFor([&] { return g.fake.Count("DISCARD:82") == 1; });
  CHECK(g.fake.Count("DISCARD:82") == 1 && g.Count(BackgroundEvent::Kind::Proposal) == 0);
}

void TestCommittedTextNotLost() {
  Harness h;
  h.fake.CloseGate();
  h.d.Submit(Text(U"k"), 1);
  WaitFor([&] { return h.fake.Count("FEED:") == 1; });
  h.d.Submit(Ctl(EngineControl::kCommit), 1);
  h.d.Submit(Text(U"m"), 1);  // more keys captured before the commit reply is delivered
  h.fake.OpenGate();
  WaitFor([&] { return h.fake.Count("FEED:m") == 1; });
  WaitFor([&] { h.Pump(); return h.events.size() >= 3; });
  bool delivered = false;
  for (auto& e : h.events)
    if (e.origin == BackgroundCommand::Kind::Control && e.kind == BackgroundEvent::Kind::Reply &&
        e.state.registration_reading == L"確定k")
      delivered = e.generation == 1;
  CHECK(delivered);  // the ordered commit reply is never dropped as stale
}

void TestDisconnectReconnect() {
  Harness h;
  h.fake.fail_feeds = 1;
  h.d.Submit(Text(U"a"), 1);
  WaitFor([&] { return h.Count(BackgroundEvent::Kind::Failed) == 1; });
  CHECK(h.Count(BackgroundEvent::Kind::Failed) == 1);  // surfaced, not silent
  bool preserved = false;
  for (auto& e : h.events)
    if (e.kind == BackgroundEvent::Kind::Failed) preserved = e.command.text == U"a" && e.generation == 1;
  CHECK(preserved);  // the failed key is carried by the failure event
  h.d.Submit(Text(U"b"), 1);
  WaitFor([&] { return h.fake.Count("FEED:b") == 1; });
  CHECK(h.fake.Index("RECOVER") > h.fake.Index("FEED:a") && h.fake.Index("RECOVER") < h.fake.Index("FEED:b"));
  WaitFor([&] { return h.Count(BackgroundEvent::Kind::Reply) == 1; });
  CHECK(h.Count(BackgroundEvent::Kind::Reply) == 1);
  // Recover itself failing is also an explicit failure and retried next command.
  Harness g;
  g.fake.fail_feeds = 1;
  g.d.Submit(Text(U"a"), 1);
  WaitFor([&] { return g.Count(BackgroundEvent::Kind::Failed) == 1; });
  g.fake.recover_ok = false;
  g.d.Submit(Text(U"b"), 1);
  WaitFor([&] { return g.Count(BackgroundEvent::Kind::Failed) == 2; });
  CHECK(g.fake.Count("FEED:b") == 0 && g.Count(BackgroundEvent::Kind::Failed) == 2);
  g.fake.recover_ok = true;
  g.d.Submit(Text(U"c"), 1);
  WaitFor([&] { return g.fake.Count("FEED:c") == 1; });
  CHECK(g.fake.Count("FEED:c") == 1);
}

void TestShutdown() {
  // Busy backend.
  {
    auto h = std::make_unique<Harness>();
    h->fake.CloseGate();
    h->d.Submit(Text(U"k"), 1);
    WaitFor([&] { return h->fake.Count("FEED:") == 1; });
    h->d.Stop();
    const int after = h->notifies.load();
    std::this_thread::sleep_for(milliseconds(30));
    CHECK(h->notifies.load() == after);  // no notify (HWND post) after Stop returned
  }
  // Proposal pending: Stop wakes and joins; later Decide is rejected.
  {
    Harness h;
    h.d.Submit(Text(U"k"), 1);
    WaitFor([&] { return h.fake.Count("FEED:") == 1; });
    h.fake.QueuePoll(Ok(L"候補", 91, true));
    h.AckAll();
    WaitFor([&] { return h.Count(BackgroundEvent::Kind::Proposal) == 1; });
    h.d.Stop();
    CHECK(!h.d.Decide(91, true));
    const int after = h.notifies.load();
    CHECK(h.d.Submit(Text(U"z"), 1) == BackgroundDispatcher::SubmitResult::Stopped);
    std::this_thread::sleep_for(milliseconds(30));
    CHECK(h.notifies.load() == after);
    CHECK(h.fake.Count("PUBLISH:") == 0);  // an unapplied proposal is never published
  }
  // Destruction racing a notify callback that captures state: repeat to expose UAF.
  for (int i = 0; i < 50; ++i) {
    auto h = std::make_unique<Harness>();
    h->d.Submit(Text(U"k"), 1);
    h->d.Submit(Ctl(EngineControl::kConvert), 1);
    h.reset();
  }
  // Stop racing a worker that has not yet entered its blocking call: the cancel
  // must be re-issued until the worker exits (no multi-second hang).
  for (int i = 0; i < 20; ++i) {
    Harness h;
    h.fake.CloseGate();
    h.d.Submit(Text(U"k"), 1);
    const auto begin = steady_clock::now();
    h.d.Stop();
    CHECK(duration_cast<milliseconds>(steady_clock::now() - begin).count() < 1000);
  }
}

// ----------------------------------------------------------------------------
// UI controller: wire / order / stale / scope / lifetime against a deferred
// "edit session" fake (FAKE units: they prove the protocol, not a real TSF GUI).
// ----------------------------------------------------------------------------
class FakeSink final : public BackgroundInput::Sink {
 public:
  struct Edit {
    EngineState state;
    uint64_t generation;
    std::function<bool()> valid;
    BackgroundInput::ApplyDone done;
  };
  std::deque<Edit> pending;
  std::vector<std::wstring> applied;  // text the fake "document" received
  std::vector<std::string> reports;
  std::vector<BackgroundEvent> report_events;

  void RequestApply(const EngineState& state, uint64_t generation, std::function<bool()> valid,
                    BackgroundInput::ApplyDone done) override {
    pending.push_back({state, generation, std::move(valid), std::move(done)});
  }
  void Report(const char* what, const BackgroundEvent& event) override {
    reports.push_back(what);
    report_events.push_back(event);
  }
  size_t Reports(const char* what) const {
    return std::count(reports.begin(), reports.end(), std::string(what));
  }
  // DoEditSession: validity check, apply, then acknowledge.
  bool Run() {
    if (pending.empty()) return false;
    Edit edit = std::move(pending.front());
    pending.pop_front();
    const bool valid = edit.valid();
    if (!valid && g_negative != "ui-ignore-valid") {
      edit.done(false);
      return false;
    }
    applied.push_back(edit.state.text);
    edit.done(true);
    return true;
  }
  // Edit session destroyed without ever running (reject / request failure).
  void Destroy() {
    if (pending.empty()) return;
    Edit edit = std::move(pending.front());
    pending.pop_front();
    // Negative control: wrongly acknowledge an edit that never ran as applied.
    edit.done(g_negative == "ack-unseen");
  }
};

struct UiHarness {
  Fake fake;
  FakeSink sink;
  std::atomic<int> notifies{0};
  std::shared_ptr<BackgroundInput> input;
  UiHarness() {
    BackgroundDispatcher::Options options;
    options.poll_interval_ms = 5;
    input = BackgroundInput::Create(&fake, &sink, [this] { ++notifies; }, options);
  }
  bool DrainUntil(const std::function<bool()>& pred, int ms = 3000) {
    return WaitFor([&] { input->Drain(); return pred(); }, ms);
  }
};

EngineState Doc(const std::wstring& text) { EngineState s; s.mode = L"hiragana"; s.text = text; return s; }

// Old behaviour of TextService::StartBackgroundIfRequested: the flag alone.
bool Gate(std::wstring_view flag, std::string_view engine, bool enabled = true) {
  if (g_negative == "gate-flag-only") return flag == L"1";
  return BackgroundProfileSupported(flag, engine, enabled);
}

void TestProfileGate() {
  CHECK(Gate(L"1", "meltype"));                 // the supported private profile
  CHECK(!Gate(L"1", "ddskk"));                  // inherited flag must not hijack other engines
  CHECK(!Gate(L"1", "lattice"));
  CHECK(!Gate(L"1", "dictionary"));
  CHECK(!Gate(L"1", "passthrough"));
  CHECK(!Gate(L"1", ""));                       // engine not initialised yet
  CHECK(!Gate(L"1", "meltype", false));         // engine disabled (passthrough state)
  CHECK(!Gate(L"1", "Meltype"));                // exact id only
  CHECK(!Gate(L"1", "meltype2"));
  CHECK(!Gate(L"", "meltype"));                 // default off
  CHECK(!Gate(L"0", "meltype"));
  CHECK(!Gate(L"11", "meltype"));
  CHECK(!Gate(L"true", "meltype"));
}

// A reply that could not be applied must not leave idle polling suppressed
// forever, must never be acknowledged as displayed, and must not commit the
// hidden text. Recovery is one ordered reset, not a retry loop.
void TestApplyFailureRecovers() {
  UiHarness u;
  u.fake.QueuePoll(Ok(L"候補", 301, true));       // would be proposed once polling starts
  CHECK(u.input->SubmitKey(Text(U"k")) == BackgroundDispatcher::SubmitResult::Queued);
  CHECK(u.DrainUntil([&] { return !u.sink.pending.empty(); }));
  u.sink.Destroy();                               // the edit session failed / never ran
  CHECK(u.sink.Reports("reply-not-applied") == 1);
  // The hidden state is abandoned with exactly one recover+reset.
  CHECK(WaitFor([&] { return u.fake.Count("RESET") == 1; }));
  CHECK(u.fake.Count("RECOVER") == 1 && u.fake.Index("RECOVER") < u.fake.Index("RESET"));
  CHECK(u.DrainUntil([&] { return u.input->Outstanding() == 0; }));
  std::this_thread::sleep_for(milliseconds(150));  // would expose a retry/poll loop
  u.input->Drain();
  CHECK(u.fake.Count("RESET") == 1 && u.fake.Count("FEED:k") == 1);
  CHECK(u.fake.Count("POLL") == 0 && u.fake.Count("PUBLISH:") == 0);  // hidden state never polled
  CHECK(u.fake.Count("CTRL:commit") == 0 && u.sink.applied.empty());   // nothing committed or shown
  CHECK(u.sink.pending.empty());                  // the reset reply needs no document edit
  // Typing resumes in a clean session and idle polling works again.
  u.input->SubmitKey(Text(U"m"));
  CHECK(u.DrainUntil([&] { return !u.sink.pending.empty(); }));
  CHECK(u.fake.Index("RESET") < u.fake.Index("FEED:m"));
  CHECK(u.sink.Run());                            // displayed -> polling resumes
  CHECK(u.DrainUntil([&] { return !u.sink.pending.empty(); }));
  CHECK(u.fake.Count("PUBLISH:") == 0);
  CHECK(u.sink.Run());
  WaitFor([&] { return u.fake.Count("PUBLISH:301") == 1; });
  CHECK(u.fake.Count("PUBLISH:301") == 1);
  CHECK(u.sink.applied.size() == 2 && u.sink.applied[0] == L"m" && u.sink.applied[1] == L"候補");
}

void TestApplyFailedSeqSemantics() {
  Harness h;
  h.fake.CloseGate();
  h.d.Submit(Text(U"a"), 1);
  CHECK(WaitFor([&] { return h.fake.Count("FEED:a") == 1; }));
  // The first command is in flight, so queued text coalescing cannot merge it.
  h.d.Submit(Text(U"b"), 1);
  h.fake.OpenGate();
  CHECK(WaitFor([&] { return h.Count(BackgroundEvent::Kind::Reply) == 2; }));
  const uint64_t first = h.events[0].seq, second = h.events[1].seq;
  CHECK(!h.d.ApplyFailed(first));        // superseded by a newer reply: that one decides
  CHECK(!h.d.ApplyFailed(0));
  h.d.Displayed(second);
  CHECK(!h.d.ApplyFailed(second));       // already displayed: never "un-display"
  Harness g;
  g.d.Submit(Text(U"a"), 1);
  CHECK(WaitFor([&] { return g.Count(BackgroundEvent::Kind::Reply) == 1; }));
  CHECK(g.d.ApplyFailed(g.events[0].seq));  // newest unseen reply: recovery armed
  std::this_thread::sleep_for(milliseconds(60));
  CHECK(g.fake.Count("POLL") == 0);         // no polling of the abandoned state
  g.d.Submit(Text(U"b"), 1);
  CHECK(WaitFor([&] { return g.fake.Count("FEED:b") == 1; }));
  CHECK(g.fake.Count("RECOVER") == 1 && g.fake.Index("RECOVER") < g.fake.Index("FEED:b"));
  g.d.Stop();
  CHECK(!g.d.ApplyFailed(g.events[0].seq));
}

// The context changed while the edit was pending: the old reply fails its
// validity check; the barrier reset plus recovery leaves input working.
void TestApplyFailureAfterBarrierStillWorks() {
  UiHarness u;
  u.input->SubmitKey(Text(U"k"));
  CHECK(u.DrainUntil([&] { return !u.sink.pending.empty(); }));
  u.input->Barrier(true);
  CHECK(!u.sink.Run());                           // generation moved: apply skipped
  CHECK(u.sink.Reports("reply-not-applied") == 1);
  CHECK(u.DrainUntil([&] { return u.input->Outstanding() == 0; }));
  std::this_thread::sleep_for(milliseconds(100));
  u.input->Drain();
  CHECK(u.fake.Count("RESET") <= 2 && u.fake.Count("POLL") == 0);
  u.input->SubmitKey(Text(U"n"));
  CHECK(u.DrainUntil([&] { return !u.sink.pending.empty(); }));
  CHECK(u.sink.Run() && u.sink.applied.size() == 1 && u.sink.applied[0] == L"n");
}

void TestMapKeys() {
  CHECK(!MapBackgroundControlKey(0x0D, false, false, false));  // idle Enter belongs to the app
  auto enter = MapBackgroundControlKey(0x0D, false, false, true);
  CHECK(enter && enter->control == EngineControl::kCommit);
  auto esc = MapBackgroundControlKey(0x1B, false, false, true);
  CHECK(esc && esc->control == EngineControl::kQuit);
  auto g = MapBackgroundControlKey('G', true, false, true);
  CHECK(g && g->control == EngineControl::kQuit && !MapBackgroundControlKey('G', true, false, false));
  auto j = MapBackgroundControlKey('J', true, false, false);
  CHECK(j && j->control == EngineControl::kCancel);
  auto space = MapBackgroundControlKey(0x20, false, false, true);
  CHECK(space && space->control == EngineControl::kConvert);
  CHECK(!MapBackgroundControlKey(0x20, false, false, false));  // idle space is a plain space
  CHECK(!MapBackgroundControlKey('A', true, false, true));     // other Ctrl chords pass through
  auto f7 = MapBackgroundControlKey(0x76, false, false, true);
  CHECK(f7 && f7->control == EngineControl::kToKatakana);
}

void TestUiWireAndApplyThenPublish() {
  UiHarness u;
  CHECK(u.input->SubmitKey(Text(U"k")) == BackgroundDispatcher::SubmitResult::Queued);
  CHECK(u.input->Outstanding() == 1);
  CHECK(u.DrainUntil([&] { return !u.sink.pending.empty(); }));
  CHECK(u.input->Outstanding() == 0);
  u.fake.QueuePoll(Ok(L"候補", 101, true));
  CHECK(u.sink.Run());  // ordered reply applied -> Displayed -> idle polling may start
  CHECK(u.DrainUntil([&] { return !u.sink.pending.empty(); }));
  CHECK(u.fake.Count("PUBLISH:") == 0);   // proposed state is not backend-visible yet
  CHECK(u.sink.Run());                    // the edit really applied
  WaitFor([&] { return u.fake.Count("PUBLISH:101") == 1; });
  CHECK(u.fake.Count("PUBLISH:101") == 1 && u.fake.Count("DISCARD:") == 0);
  CHECK(u.sink.applied.size() == 2 && u.sink.applied[1] == L"候補");
}

void TestUiEnterBeforeApplyDiscards() {
  UiHarness u;
  u.input->SubmitKey(Text(U"k"));
  CHECK(u.DrainUntil([&] { return !u.sink.pending.empty(); }));
  u.fake.QueuePoll(Ok(L"候補", 111, true));
  u.sink.Run();
  CHECK(u.DrainUntil([&] { return !u.sink.pending.empty(); }));
  u.input->SubmitKey(Ctl(EngineControl::kCommit));  // Enter arrives before the edit session ran
  const bool applied_now = u.sink.Run();            // the late edit session
  CHECK(!applied_now);
  WaitFor([&] { return u.fake.Count("CTRL:commit") == 1; });
  CHECK(u.fake.Count("PUBLISH:111") == 0);          // Enter cannot commit the unseen candidate
  CHECK(u.fake.Count("DISCARD:111") == 1);
  CHECK(u.fake.Index("DISCARD:111") < u.fake.Index("CTRL:commit"));
  CHECK(std::count(u.sink.applied.begin(), u.sink.applied.end(), std::wstring(L"候補")) == 0);
}

void TestUiApplyThenEnterPublishesFirst() {
  UiHarness u;
  u.input->SubmitKey(Text(U"k"));
  CHECK(u.DrainUntil([&] { return !u.sink.pending.empty(); }));
  u.fake.QueuePoll(Ok(L"候補", 121, true));
  u.sink.Run();
  CHECK(u.DrainUntil([&] { return !u.sink.pending.empty(); }));
  CHECK(u.sink.Run());                              // applied: publication acknowledged
  u.input->SubmitKey(Ctl(EngineControl::kCommit));  // then Enter
  WaitFor([&] { return u.fake.Count("CTRL:commit") == 1; });
  CHECK(u.fake.Index("PUBLISH:121") >= 0 && u.fake.Index("PUBLISH:121") < u.fake.Index("CTRL:commit"));
}

void TestUiRejectedOrDestroyedEditDiscards() {
  UiHarness u;
  u.input->SubmitKey(Text(U"k"));
  CHECK(u.DrainUntil([&] { return !u.sink.pending.empty(); }));
  u.fake.QueuePoll(Ok(L"候補", 131, true));
  u.sink.Run();
  CHECK(u.DrainUntil([&] { return !u.sink.pending.empty(); }));
  u.sink.Destroy();  // RequestEditSession failed / session destructed unapplied
  WaitFor([&] { return u.fake.Count("DISCARD:131") == 1; });
  CHECK(u.fake.Count("DISCARD:131") == 1 && u.fake.Count("PUBLISH:131") == 0);
}

void TestUiFocusInvalidatesProposal() {
  UiHarness u;
  u.input->SubmitKey(Text(U"k"));
  CHECK(u.DrainUntil([&] { return !u.sink.pending.empty(); }));
  u.fake.QueuePoll(Ok(L"候補", 141, true));
  u.sink.Run();
  CHECK(u.DrainUntil([&] { return !u.sink.pending.empty(); }));
  u.input->Invalidate();  // OnSetFocus
  CHECK(!u.sink.Run());
  WaitFor([&] { return u.fake.Count("DISCARD:141") == 1; });
  CHECK(u.fake.Count("DISCARD:141") == 1 && u.fake.Count("PUBLISH:141") == 0);
}

void TestUiContextBarrierScope() {
  UiHarness u;
  u.fake.CloseGate();
  u.input->SubmitKey(Text(U"x"));  // in flight in the old document
  WaitFor([&] { return u.fake.Count("FEED:") == 1; });
  u.input->SubmitKey(Text(U"old"));
  u.input->SubmitKey(Ctl(EngineControl::kCommit));
  const uint64_t generation = u.input->Barrier(true);  // switch document
  CHECK(generation == 2);
  u.input->SubmitKey(Text(U"new"));
  u.fake.OpenGate();
  WaitFor([&] { return u.fake.Count("FEED:new") == 1; });
  CHECK(u.fake.Count("FEED:old") == 0 && u.fake.Count("CTRL:commit") == 0);  // no old keys into the new context
  CHECK(u.fake.Index("RESET") >= 0 && u.fake.Index("RESET") < u.fake.Index("FEED:new"));
  CHECK(u.DrainUntil([&] { return u.input->Outstanding() == 0; }));
  CHECK(u.sink.Reports("cancelled") == 2);       // explicit, not silent
  CHECK(u.sink.Reports("stale-reply") == 1);     // the in-flight old-context reply
  bool scope = true, kept = false;
  for (auto& e : u.sink.report_events)
    if (e.kind == BackgroundEvent::Kind::Cancelled) {
      scope = scope && e.generation == 1;
      if (e.command.text == U"old") kept = true;
    }
  CHECK(scope && kept);  // intended scope and captured data preserved
  // Only the new-context reply reaches the document.
  while (u.sink.Run()) {}
  CHECK(u.sink.applied.size() == 1 && u.sink.applied[0] == L"new");
}

void TestUiBlockedBackendKeysBounded() {
  UiHarness u;
  u.fake.CloseGate();  // backend stuck for "13 s"
  u.input->SubmitKey(Text(U"k"));
  WaitFor([&] { return u.fake.Count("FEED:") == 1; });
  const auto start = steady_clock::now();
  for (int i = 0; i < 30; ++i) {
    u.input->SubmitKey(i % 3 ? Text(U"z") : Ctl(EngineControl::kConvert));
    u.input->Invalidate();
    u.input->Drain();
  }
  u.input->Barrier(true);
  u.input->Drain();
  CHECK(duration_cast<milliseconds>(steady_clock::now() - start).count() < 150);
  const auto stop = steady_clock::now();
  u.input->Stop();
  CHECK(duration_cast<milliseconds>(steady_clock::now() - stop).count() < 1000);
  CHECK(u.input->SubmitKey(Text(U"q")) == BackgroundDispatcher::SubmitResult::Stopped);
}

void TestUiLifetime() {
  // Edit completions delivered after Stop() / after the controller died are
  // harmless and never publish.
  Fake fake;
  FakeSink sink;
  BackgroundDispatcher::Options options;
  options.poll_interval_ms = 5;
  auto input = BackgroundInput::Create(&fake, &sink, [] {}, options);
  input->SubmitKey(Text(U"k"));
  WaitFor([&] { input->Drain(); return !sink.pending.empty(); });
  fake.QueuePoll(Ok(L"候補", 151, true));
  sink.Run();
  WaitFor([&] { input->Drain(); return !sink.pending.empty(); });
  input->Stop();
  input->Stop();  // idempotent
  CHECK(!sink.Run());  // stopped: the edit session skips its apply
  input.reset();
  sink.pending.clear();
  CHECK(fake.Count("PUBLISH:") == 0);
  // Completion arriving after the controller object is destroyed.
  Fake fake2;
  FakeSink sink2;
  auto input2 = BackgroundInput::Create(&fake2, &sink2, [] {}, options);
  input2->SubmitKey(Text(U"k"));
  WaitFor([&] { input2->Drain(); return !sink2.pending.empty(); });
  fake2.QueuePoll(Ok(L"候補", 152, true));
  sink2.Run();
  WaitFor([&] { input2->Drain(); return !sink2.pending.empty(); });
  input2.reset();  // Stop() joins; the pending edit still holds weak callbacks
  sink2.Destroy();
  sink2.pending.clear();
  CHECK(fake2.Count("PUBLISH:") == 0);
}
}  // namespace

int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i)
    if (!std::strncmp(argv[i], "--negative=", 11)) g_negative = argv[i] + 11;
  TestCodec();
  TestOrderingAndCoalescing();
  TestQueueBound();
  TestStaleQueuedCommandsRejected();
  TestEventQueueBoundedNoLoss();
  TestNoUiWaitOnBlockedBackend();
  TestOnePollAndNoPollBeforeDisplay();
  TestPublishAckWithoutPendingKeepsPolling();
  TestPollWithoutPendingFieldIsWireFailure();
  TestPollStopsWhenNoPending();
  TestKeyBeforeApplyDiscards();
  TestInvalidateDiscardsWithoutCancellingInput();
  TestApplyThenPublishBeforeCommit();
  TestRejectedApplyDiscards();
  TestStaleContext();
  TestCommittedTextNotLost();
  TestDisconnectReconnect();
  TestShutdown();
  TestMapKeys();
  TestProfileGate();
  TestApplyFailureRecovers();
  TestApplyFailedSeqSemantics();
  TestApplyFailureAfterBarrierStillWorks();
  TestUiWireAndApplyThenPublish();
  TestUiEnterBeforeApplyDiscards();
  TestUiApplyThenEnterPublishesFirst();
  TestUiRejectedOrDestroyedEditDiscards();
  TestUiFocusInvalidatesProposal();
  TestUiContextBarrierScope();
  TestUiBlockedBackendKeysBounded();
  TestUiLifetime();
  std::printf("BINPUT_RESULT NATIVE-DISPATCHER pass=%d fail=%d\n", g_pass, g_fail);
  return g_fail == 0 && g_pass > 0 ? 0 : 1;
}
