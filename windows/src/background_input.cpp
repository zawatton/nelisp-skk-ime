// SPDX-License-Identifier: GPL-3.0-or-later
#include "background_input.h"

#ifndef VK_BACK
// Virtual-key codes (winuser.h) so the pure mapping builds without windows.h.
#define VK_BACK 0x08
#define VK_RETURN 0x0D
#define VK_ESCAPE 0x1B
#define VK_SPACE 0x20
#define VK_END 0x23
#define VK_HOME 0x24
#define VK_LEFT 0x25
#define VK_RIGHT 0x27
#define VK_DELETE 0x2E
#define VK_F6 0x75
#define VK_F10 0x79
#endif

namespace ddskk {

namespace {
BackgroundCommand Control(EngineControl control) {
  BackgroundCommand command;
  command.kind = BackgroundCommand::Kind::Control;
  command.control = control;
  return command;
}
}  // namespace

std::optional<BackgroundCommand> MapBackgroundControlKey(unsigned vk, bool ctrl, bool shift,
                                                         bool composing) {
  (void)shift;
  if (ctrl) {
    if (vk == 'G') return composing ? std::optional(Control(EngineControl::kQuit)) : std::nullopt;
    if (vk == 'J') return Control(EngineControl::kCancel);  // unconditional, like the legacy path
    return std::nullopt;
  }
  if (!composing) return std::nullopt;  // idle Enter/Back/Space/arrows belong to the app
  switch (vk) {
    case VK_RETURN: return Control(EngineControl::kCommit);
    case VK_BACK: return Control(EngineControl::kBackspace);
    case VK_ESCAPE: return Control(EngineControl::kQuit);
    case VK_SPACE: return Control(EngineControl::kConvert);
    case VK_LEFT: return Control(EngineControl::kLeft);
    case VK_RIGHT: return Control(EngineControl::kRight);
    case VK_HOME: return Control(EngineControl::kHome);
    case VK_END: return Control(EngineControl::kEnd);
    case VK_DELETE: return Control(EngineControl::kDelete);
    default: break;
  }
  if (vk >= VK_F6 && vk <= VK_F10) {
    constexpr EngineControl controls[] = {EngineControl::kToHiragana, EngineControl::kToKatakana,
                                          EngineControl::kToHalfKatakana,
                                          EngineControl::kToWideLatin, EngineControl::kToLatin};
    return Control(controls[vk - VK_F6]);
  }
  return std::nullopt;
}

bool BackgroundProfileSupported(std::wstring_view flag, std::string_view engine_id,
                                bool engine_enabled) {
  // Only the supported Meltype asynchronous private profile, and only when the
  // process explicitly opted in. A bare/inherited flag with any other engine
  // (ddskk, lattice, dictionary, passthrough, ...) keeps the legacy path.
  return flag == L"1" && engine_enabled && engine_id == "meltype";
}

std::shared_ptr<BackgroundInput> BackgroundInput::Create(
    BackgroundBackend* backend, Sink* sink, Notify notify, BackgroundDispatcher::Options options) {
  std::shared_ptr<BackgroundInput> input(new BackgroundInput(sink));
  input->dispatcher_ = std::make_unique<BackgroundDispatcher>(backend, std::move(notify), options);
  input->dispatcher_->SetGeneration(input->generation_);
  return input;
}

BackgroundInput::SubmitResult BackgroundInput::SubmitKey(BackgroundCommand command) {
  if (stopped_) return SubmitResult::Stopped;
  // Any key invalidates an unseen proposal edit *before* the command is
  // visible to the worker, so Enter can never commit an unseen candidate.
  ++epoch_;
  const auto result = dispatcher_->Submit(std::move(command), generation_);
  if (result == SubmitResult::Queued) ++outstanding_;
  return result;
}

uint64_t BackgroundInput::Barrier(bool reset) {
  if (stopped_) return generation_;
  ++epoch_;
  ++generation_;
  dispatcher_->SetGeneration(generation_);  // old queued commands -> Cancelled events
  if (reset) {
    BackgroundCommand command;
    command.kind = BackgroundCommand::Kind::Reset;
    if (dispatcher_->Submit(std::move(command), generation_) == SubmitResult::Queued) ++outstanding_;
  }
  return generation_;
}

void BackgroundInput::Invalidate() {
  if (stopped_) return;
  ++epoch_;
  dispatcher_->Invalidate();
}

void BackgroundInput::Stop() {
  if (stopped_) return;
  stopped_ = true;
  ++epoch_;  // any not-yet-run edit session skips its apply
  dispatcher_->Stop();
  outstanding_ = 0;
}

void BackgroundInput::HandleProposal(BackgroundEvent event) {
  const uint64_t token = event.token;
  if (event.generation != generation_) {
    // The proposal belongs to a document that is no longer active.
    sink_->Report("stale-proposal", event);
    dispatcher_->Decide(token, false);
    return;
  }
  const uint64_t epoch = epoch_;
  std::weak_ptr<BackgroundInput> weak = weak_from_this();
  auto valid = [weak, epoch, generation = event.generation] {
    auto self = weak.lock();
    return self && !self->stopped_ && self->epoch_ == epoch && self->generation_ == generation;
  };
  auto done = [weak, token](bool applied) {
    auto self = weak.lock();
    if (!self || self->stopped_) return;
    // Acknowledge only a real apply; everything else discards.
    self->dispatcher_->Decide(token, applied);
  };
  sink_->RequestApply(event.state, event.generation, std::move(valid), std::move(done));
}

void BackgroundInput::Drain() {
  if (stopped_) return;
  std::vector<BackgroundEvent> events;
  dispatcher_->TakeEvents(&events);
  for (auto& event : events) {
    if (stopped_) return;
    switch (event.kind) {
      case BackgroundEvent::Kind::Proposal:
        HandleProposal(std::move(event));
        break;
      case BackgroundEvent::Kind::Cancelled:
        if (outstanding_) --outstanding_;
        sink_->Report("cancelled", event);
        break;
      case BackgroundEvent::Kind::Failed:
        if (!event.from_poll && outstanding_) --outstanding_;
        sink_->Report("failed", event);
        dispatcher_->Displayed(event.seq);
        break;
      case BackgroundEvent::Kind::Reply: {
        if (outstanding_) --outstanding_;
        if (event.generation != generation_) {
          sink_->Report("stale-reply", event);
          dispatcher_->Displayed(event.seq);
          break;
        }
        if (event.origin == BackgroundCommand::Kind::Reset) {
          dispatcher_->Displayed(event.seq);  // empty new-context state: nothing to show
          break;
        }
        std::weak_ptr<BackgroundInput> weak = weak_from_this();
        const uint64_t generation = event.generation, seq = event.seq;
        auto valid = [weak, generation] {
          auto self = weak.lock();
          return self && !self->stopped_ && self->generation_ == generation;
        };
        auto done = [weak, seq, event_copy = event](bool applied) mutable {
          auto self = weak.lock();
          if (!self || self->stopped_) return;
          if (applied) {
            self->dispatcher_->Displayed(seq);
            return;
          }
          // Not displayed: never acknowledge it. Abandon the hidden engine
          // state with one ordered Reset (bounded: the Reset reply is
          // displayed without an apply, so this cannot loop), then report.
          if (self->dispatcher_->ApplyFailed(seq)) {
            BackgroundCommand reset;
            reset.kind = BackgroundCommand::Kind::Reset;
            const auto result = self->dispatcher_->Submit(std::move(reset), self->generation_);
            if (result == SubmitResult::Queued) ++self->outstanding_;
            // Full/Stale: the armed recovery still resets before the next command.
          }
          self->sink_->Report("reply-not-applied", event_copy);
        };
        sink_->RequestApply(event.state, generation, std::move(valid), std::move(done));
        break;
      }
    }
  }
}

}  // namespace ddskk
