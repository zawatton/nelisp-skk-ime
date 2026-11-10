// SPDX-License-Identifier: GPL-3.0-or-later
#include "background_dispatcher.h"

namespace ddskk {

BackgroundDispatcher::BackgroundDispatcher(BackgroundBackend* backend, Notify notify,
                                           Options options)
    : backend_(backend), notify_(std::move(notify)), options_(options) {
  worker_ = std::thread([this] {
    Run();
    worker_done_ = true;
  });
}

BackgroundDispatcher::SubmitResult BackgroundDispatcher::Submit(
    BackgroundCommand command, uint64_t generation) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stop_) return SubmitResult::Stopped;
    if (generation != generation_.load()) return SubmitResult::Stale;
    // Only consecutive plain text of the same context merges; controls,
    // selections and resets are boundaries that never merge.
    if (command.kind == BackgroundCommand::Kind::Text && !queue_.empty() &&
        queue_.back().command.kind == BackgroundCommand::Kind::Text &&
        queue_.back().generation == generation) {
      queue_.back().command.text += command.text;
      cv_.notify_all();
      return SubmitResult::Coalesced;
    }
    if (queue_.size() >= options_.queue_limit) return SubmitResult::Full;
    queue_.push_back({std::move(command), generation});
  }
  cv_.notify_all();
  return SubmitResult::Queued;
}

void BackgroundDispatcher::CancelStaleLocked(uint64_t generation) {
  for (auto it = queue_.begin(); it != queue_.end();) {
    if (it->generation == generation) { ++it; continue; }
    BackgroundEvent event;
    event.kind = BackgroundEvent::Kind::Cancelled;
    event.origin = it->command.kind;
    event.generation = it->generation;
    event.command = std::move(it->command);
    events_.push_back(std::move(event));
    it = queue_.erase(it);
  }
}

void BackgroundDispatcher::SetGeneration(uint64_t generation) {
  bool cancelled = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    generation_ = generation;
    const size_t before = events_.size();
    CancelStaleLocked(generation);
    cancelled = events_.size() != before;
  }
  cv_.notify_all();
  if (cancelled && notify_ && !stop_) notify_();
}

void BackgroundDispatcher::Invalidate() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (awaiting_token_) invalidate_ = true;
  }
  cv_.notify_all();
}

bool BackgroundDispatcher::InputPending() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return !queue_.empty();
}

void BackgroundDispatcher::TakeEvents(std::vector<BackgroundEvent>* out) {
  std::lock_guard<std::mutex> lock(mutex_);
  for (auto& event : events_) out->push_back(std::move(event));
  events_.clear();
  cv_.notify_all();  // releases event back-pressure
}

void BackgroundDispatcher::Displayed(uint64_t seq) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (seq > last_displayed_seq_) last_displayed_seq_ = seq;
  }
  cv_.notify_all();
}

bool BackgroundDispatcher::ApplyFailed(uint64_t seq) {
  bool armed = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!stop_ && seq != 0 && seq > last_displayed_seq_ && seq == last_reply_seq_) {
      needs_recover_ = true;  // the next command (or the recovery Reset) resets the session
      want_poll_ = false;     // never poll state the document does not show
      armed = true;
    }
  }
  cv_.notify_all();
  return armed;
}

bool BackgroundDispatcher::Decide(uint64_t token, bool applied) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stop_ || token == 0 || token != awaiting_token_ || decision_ready_) return false;
    decision_ready_ = true;
    decision_applied_ = applied;
  }
  cv_.notify_all();
  return true;
}

void BackgroundDispatcher::Stop() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    stop_ = true;
    queue_.clear();
    events_.clear();
  }
  if (worker_.joinable() && worker_.get_id() != std::this_thread::get_id()) {
    // Cancel repeatedly: a cancel issued just before the worker enters its
    // next blocking backend call would otherwise be missed.
    while (!worker_done_.load()) {
      backend_->CancelPendingIo();
      cv_.notify_all();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    worker_.join();
  } else {
    backend_->CancelPendingIo();
    cv_.notify_all();
  }
}

void BackgroundDispatcher::MarkRecover() {
  std::lock_guard<std::mutex> lock(mutex_);
  needs_recover_ = true;
  want_poll_ = false;
}

void BackgroundDispatcher::Emit(BackgroundEvent event) {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (stop_) return;
    events_.push_back(std::move(event));
  }
  if (notify_) notify_();  // worker is joined by Stop(): never runs afterwards
}

void BackgroundDispatcher::FinishReply(const BackgroundCommand& command,
                                       uint64_t generation, BackgroundReply reply) {
  BackgroundEvent event;
  event.origin = command.kind;
  event.generation = generation;
  const bool failed = !reply.ok || !reply.state;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    event.seq = next_seq_++;
    last_reply_seq_ = event.seq;
    if (failed) {
      needs_recover_ = true;
      want_poll_ = false;
    } else {
      // Idle polling runs only while a composition or pending work exists.
      want_poll_ = !reply.state->text.empty() || !reply.state->pending_romaji.empty() ||
                   reply.pending;
    }
  }
  if (failed) {
    event.kind = BackgroundEvent::Kind::Failed;
    event.command = command;
  } else {
    event.state = std::move(*reply.state);
  }
  Emit(std::move(event));
}

void BackgroundDispatcher::RunCommand(const BackgroundCommand& command, uint64_t generation) {
  bool need_recover;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    need_recover = needs_recover_;
  }
  if (need_recover) {
    if (!backend_->Recover()) {
      FinishReply(command, generation, BackgroundReply{});  // explicit, not silent
      return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    needs_recover_ = false;
  }
  BackgroundReply reply;
  switch (command.kind) {
    case BackgroundCommand::Kind::Text: reply = backend_->Feed(command.text); break;
    case BackgroundCommand::Kind::Control: reply = backend_->Control(command.control); break;
    case BackgroundCommand::Kind::Select:
      reply = backend_->Select(command.index, command.commit);
      break;
    case BackgroundCommand::Kind::Reset: reply = backend_->Reset(); break;
  }
  if (stop_) return;
  FinishReply(command, generation, std::move(reply));
}

void BackgroundDispatcher::Run() {
  using Clock = std::chrono::steady_clock;
  std::unique_lock<std::mutex> lock(mutex_);
  while (!stop_) {
    // 1. A UI decision on the outstanding proposal always comes first.
    if (awaiting_token_ && decision_ready_) {
      const uint64_t token = awaiting_token_;
      const bool applied = decision_applied_;
      awaiting_token_ = 0;
      decision_ready_ = false;
      invalidate_ = false;
      lock.unlock();
      // Publication is acknowledged only after the edit really applied.
      const bool ok = applied ? backend_->Publish(token).ok : backend_->Discard(token);
      if (!ok && !stop_) MarkRecover();
      lock.lock();
      continue;
    }
    // 2. Input or a context change arrived while the proposal was unseen:
    //    discard before any later stateful command.
    if (awaiting_token_ && (!queue_.empty() || invalidate_ ||
                            awaiting_generation_ != generation_.load())) {
      const uint64_t token = awaiting_token_;
      awaiting_token_ = 0;
      invalidate_ = false;
      lock.unlock();
      if (!backend_->Discard(token) && !stop_) MarkRecover();
      lock.lock();
      continue;
    }
    // Back-pressure: never drop replies; wait for the UI to drain events.
    if (events_.size() >= options_.event_limit) {
      cv_.wait(lock);
      continue;
    }
    // 3. Ordered stateful commands.
    if (!queue_.empty()) {
      Queued item = std::move(queue_.front());
      queue_.pop_front();
      if (item.generation != generation_.load()) {
        // Defensive: SetGeneration normally removes these under the lock.
        BackgroundEvent event;
        event.kind = BackgroundEvent::Kind::Cancelled;
        event.origin = item.command.kind;
        event.generation = item.generation;
        event.command = std::move(item.command);
        events_.push_back(std::move(event));
        lock.unlock();
        if (notify_) notify_();
        lock.lock();
        continue;
      }
      last_command_generation_ = item.generation;
      lock.unlock();
      RunCommand(item.command, item.generation);
      lock.lock();
      continue;
    }
    // 4. One idle POLL, only once the prior reply is displayed and input idle.
    if (!awaiting_token_ && want_poll_ && !needs_recover_ &&
        last_displayed_seq_ >= last_reply_seq_) {
      if (Clock::now() < next_poll_) {
        cv_.wait_until(lock, next_poll_);
        continue;
      }
      const uint64_t generation = last_command_generation_;
      lock.unlock();
      BackgroundReply reply = backend_->Poll();
      lock.lock();
      if (stop_) break;
      next_poll_ = Clock::now() + std::chrono::milliseconds(options_.poll_interval_ms);
      if (!reply.ok || !reply.state || !reply.has_pending) {
        needs_recover_ = true;
        want_poll_ = false;
        BackgroundEvent failed;
        failed.kind = BackgroundEvent::Kind::Failed;
        failed.origin = BackgroundCommand::Kind::Reset;
        failed.command.kind = BackgroundCommand::Kind::Reset;
        failed.from_poll = true;
        failed.generation = generation;
        failed.seq = next_seq_++;
        last_reply_seq_ = failed.seq;
        lock.unlock();
        Emit(std::move(failed));
        lock.lock();
      } else if (reply.proposal) {
        if (generation != generation_.load() || !queue_.empty()) {
          // Stale before it was even shown.
          lock.unlock();
          if (!backend_->Discard(reply.proposal) && !stop_) MarkRecover();
          lock.lock();
        } else {
          awaiting_token_ = reply.proposal;
          awaiting_generation_ = generation;
          decision_ready_ = false;
          BackgroundEvent event;
          event.kind = BackgroundEvent::Kind::Proposal;
          event.generation = generation;
          event.token = reply.proposal;
          event.state = std::move(*reply.state);
          lock.unlock();
          Emit(std::move(event));
          lock.lock();
        }
      } else if (!reply.pending) {
        want_poll_ = false;  // nothing left in flight: stop polling
      }
      continue;
    }
    cv_.wait(lock);
  }
}

}  // namespace ddskk
