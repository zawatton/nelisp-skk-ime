// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// UI-thread side of the opt-in background input profile. It owns the single
// BackgroundDispatcher, maps claimed keys to ordered commands, and drives the
// proposal protocol through a Sink that applies states with a real TSF edit
// session (TextService implements it; tests use a deferred fake).
//
// Threading: every method except the dispatcher's own worker runs on the UI
// thread. The Sink is only called from Drain(). Edit completions may arrive
// after Stop() or after this object is gone; they hold a weak_ptr and are then
// no-ops (an unapplied proposal was already discarded by Stop's teardown).
#include "background_dispatcher.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace ddskk {

// Pure key->command mapping for the background profile's non-text keys.
// Returns nullopt for keys the IME does not claim. `composing` is the same
// predicate OnTestKeyDown uses (document composition, pending romaji or
// commands still in flight).
std::optional<BackgroundCommand> MapBackgroundControlKey(unsigned virtual_key, bool ctrl,
                                                         bool shift, bool composing);

// Pure gate for the opt-in profile (no I/O, no pipe query: safe on the key
// path and at Activate). `flag` is the NELISP_IME_BACKGROUND_POLL value,
// `engine_id` the engine selected from the registry/NELISP_IME_ENGINE
// override, `engine_enabled` whether an engine (not passthrough) is active.
bool BackgroundProfileSupported(std::wstring_view flag, std::string_view engine_id,
                                bool engine_enabled);

class BackgroundInput : public std::enable_shared_from_this<BackgroundInput> {
 public:
  using ApplyDone = std::function<void(bool applied)>;
  using Notify = BackgroundDispatcher::Notify;
  using SubmitResult = BackgroundDispatcher::SubmitResult;

  class Sink {
   public:
    virtual ~Sink() = default;
    // Apply `state` in the active document with a TSF edit session.
    // `valid` is evaluated by the edit session immediately before it touches
    // the document; when false it must skip the apply. `done(true)` is called
    // exactly once, only after the edit really applied; `done(false)` when the
    // request was rejected, failed, skipped or destroyed without running.
    virtual void RequestApply(const EngineState& state, uint64_t generation,
                              std::function<bool()> valid, ApplyDone done) = 0;
    // Explicit, non-silent report of a stale/cancelled/failed/lost event.
    virtual void Report(const char* what, const BackgroundEvent& event) = 0;
  };

  static std::shared_ptr<BackgroundInput> Create(BackgroundBackend* backend, Sink* sink,
                                                 Notify notify,
                                                 BackgroundDispatcher::Options options = {});
  ~BackgroundInput() { Stop(); }

  // A claimed key. Invalidates any unseen proposal edit first, then queues.
  SubmitResult SubmitKey(BackgroundCommand command);
  // Context/document change: new generation, queued old-context commands are
  // cancelled with events; optionally queue a Reset for the new context.
  uint64_t Barrier(bool reset);
  // Focus/selection change in the same document: unseen proposals are
  // discarded; queued input stays.
  void Invalidate();
  // Apply ordered events (UI thread, on notify/timer).
  void Drain();
  // Commands submitted whose reply/failure/cancellation was not drained yet.
  size_t Outstanding() const { return outstanding_; }
  uint64_t Generation() const { return generation_; }
  uint64_t Epoch() const { return epoch_; }
  bool Stopped() const { return stopped_; }
  // Cancel I/O, wake, join the worker. Safe to call repeatedly.
  void Stop();
  // Test hook: the dispatcher this object owns.
  BackgroundDispatcher& dispatcher() { return *dispatcher_; }

 private:
  BackgroundInput(Sink* sink) : sink_(sink) {}
  void HandleProposal(BackgroundEvent event);

  Sink* sink_;
  std::unique_ptr<BackgroundDispatcher> dispatcher_;
  uint64_t generation_ = 1;
  uint64_t epoch_ = 1;  // bumps on every key/context/focus event
  size_t outstanding_ = 0;
  bool stopped_ = false;
};

}  // namespace ddskk
