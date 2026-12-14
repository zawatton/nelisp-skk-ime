// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Opt-in background input dispatcher. One owned worker serializes every
// stateful FEED/control/RESET/SELECT command and the scoped POLL traffic for
// a single engine session. The UI thread only calls Submit/Decide/Displayed/
// TakeEvents (all non-blocking, short mutex) and is woken through a notify
// callback. The worker never touches COM or TextService: it only sees copied
// EngineState values, a context generation and request identities.
#include "engine_protocol.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace ddskk {

// Reply decoded from a stateline; `proposal` is a uint64 token (0 = none).
struct BackgroundReply {
  bool ok = false;  // false: transport/protocol failure
  std::optional<EngineState> state;
  uint64_t proposal = 0;  // 0 = no proposal
  bool pending = false;
  bool has_proposal = false;  // keyed `proposal=` present (POLL replies)
  bool has_pending = false;   // keyed `pending=` present (POLL replies)
};

// Wire codec for the scoped POLL/PUBLISH/DISCARD stateline. POLL replies are
// the normal STATE line followed by canonical lowercase keyed
// `proposal=<uint64> pending=<0|1>` (token 0 = none; pending may still be 1);
// PUBLISH/DISCARD replies are plain STATE lines.
std::string EncodePollRequest();
std::string EncodePublishRequest(uint64_t token);
std::string EncodeDiscardRequest(uint64_t token);
std::optional<BackgroundReply> ParseBackgroundStateResponse(const std::string& line);

// Backend used only from the worker thread, except CancelPendingIo which must
// be callable from any thread while a call is in flight.
class BackgroundBackend {
 public:
  virtual ~BackgroundBackend() = default;
  virtual BackgroundReply Feed(const std::u32string& keys) = 0;
  virtual BackgroundReply Control(EngineControl control) = 0;
  virtual BackgroundReply Select(unsigned index, bool commit) = 0;
  virtual BackgroundReply Reset() = 0;
  virtual BackgroundReply Poll() = 0;
  virtual BackgroundReply Publish(uint64_t token) = 0;
  virtual bool Discard(uint64_t token) = 0;
  // Reconnect after a failed reply; must leave the session reset.
  virtual bool Recover() = 0;
  virtual void CancelPendingIo() = 0;
};

struct BackgroundCommand {
  enum class Kind { Text, Control, Select, Reset } kind = Kind::Text;
  std::u32string text;  // Kind::Text
  EngineControl control = EngineControl::kCancel;
  unsigned index = 0;  // Kind::Select
  bool commit = false;
};

struct BackgroundEvent {
  // Cancelled: a queued command was rejected because its context generation
  // went stale before it ran; `command` preserves the captured data and
  // `generation` its intended scope. Failed also carries the failed command
  // (Reset origin for idle-poll failures). Neither is ever silent.
  enum class Kind { Reply, Proposal, Failed, Cancelled } kind = Kind::Reply;
  BackgroundCommand::Kind origin = BackgroundCommand::Kind::Text;
  uint64_t generation = 0;  // context generation captured by the command
  uint64_t seq = 0;         // ordered reply sequence (Reply/Failed)
  uint64_t token = 0;       // Proposal
  EngineState state;        // copied state; never COM objects
  BackgroundCommand command;  // Failed/Cancelled: the captured command
  bool from_poll = false;     // Failed: idle POLL failure (no command was lost)
};

class BackgroundDispatcher final {
 public:
  struct Options {
    size_t queue_limit = 64;
    // Worker back-pressure: while this many events are undrained the worker
    // stops taking commands (never drops a reply). SetGeneration's Cancelled
    // events may exceed it by at most queue_limit.
    size_t event_limit = 128;
    unsigned poll_interval_ms = 25;
  };
  // Stale: `generation` is not the current context generation (the caller
  // raced a context change); nothing was queued.
  enum class SubmitResult { Queued, Coalesced, Full, Stopped, Stale };
  using Notify = std::function<void()>;

  BackgroundDispatcher(BackgroundBackend* backend, Notify notify, Options options);
  BackgroundDispatcher(BackgroundBackend* backend, Notify notify)
      : BackgroundDispatcher(backend, std::move(notify), Options{}) {}
  ~BackgroundDispatcher() { Stop(); }
  BackgroundDispatcher(const BackgroundDispatcher&) = delete;
  BackgroundDispatcher& operator=(const BackgroundDispatcher&) = delete;

  // UI thread. Never blocks on the backend. Full means nothing was queued:
  // the caller must surface that rather than drop the key silently.
  SubmitResult Submit(BackgroundCommand command, uint64_t generation);
  // Context change barrier. Queued commands of any other generation are
  // removed atomically and reported as Cancelled events; an unseen proposal is
  // discarded by the worker before any later command. An in-flight command
  // finishes and its reply keeps its (now stale) generation for the UI.
  void SetGeneration(uint64_t generation);
  // Focus/selection change: discard an unseen proposal before later commands
  // without cancelling queued input.
  void Invalidate();
  uint64_t Generation() const { return generation_.load(); }
  bool InputPending() const;
  // Move ordered events to *out (non-blocking).
  void TakeEvents(std::vector<BackgroundEvent>* out);
  // UI: the reply with this seq is on screen (starts idle polling when quiet).
  void Displayed(uint64_t seq);
  // UI: the reply with this seq could NOT be applied to the document (edit
  // rejected, failed, skipped or destroyed). The state is never acknowledged
  // as displayed. When it is still the newest unseen reply, idle polling is
  // stopped and the backend session is armed for recovery (reset) before the
  // next command, so the hidden engine state cannot be polled, published or
  // committed. Returns true when recovery was armed; false when a newer reply
  // supersedes it, it was already displayed, or the dispatcher is stopped.
  bool ApplyFailed(uint64_t seq);
  // UI: decision for a Proposal event. `applied` only after the edit session
  // really applied. Returns false when the token is no longer current.
  bool Decide(uint64_t token, bool applied);
  // Cancel I/O, invalidate, wake, join. No notify is issued after return.
  void Stop();
  bool Stopped() const { return stop_.load(); }

 private:
  void Run();
  void Emit(BackgroundEvent event);
  void FinishReply(const BackgroundCommand& command, uint64_t generation,
                   BackgroundReply reply);
  void RunCommand(const BackgroundCommand& command, uint64_t generation);
  void MarkRecover();
  void CancelStaleLocked(uint64_t generation);

  BackgroundBackend* backend_;
  Notify notify_;
  Options options_;
  std::atomic<bool> stop_{false};
  std::atomic<bool> worker_done_{false};
  std::atomic<uint64_t> generation_{0};
  std::thread worker_;
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  struct Queued {
    BackgroundCommand command;
    uint64_t generation;
  };
  std::deque<Queued> queue_;
  std::vector<BackgroundEvent> events_;
  uint64_t next_seq_ = 1;
  uint64_t last_displayed_seq_ = 0;
  uint64_t last_reply_seq_ = 0;
  bool want_poll_ = false;
  bool needs_recover_ = false;
  // One outstanding proposal awaiting the UI decision.
  uint64_t awaiting_token_ = 0;
  uint64_t awaiting_generation_ = 0;
  uint64_t last_command_generation_ = 0;  // context the in-flight keys belong to
  bool invalidate_ = false;
  bool decision_ready_ = false;
  bool decision_applied_ = false;
  std::chrono::steady_clock::time_point next_poll_{};
};

}  // namespace ddskk
