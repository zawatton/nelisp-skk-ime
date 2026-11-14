// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Adapter from the dispatcher's BackgroundBackend to the real EngineClient.
// Every method (except CancelPendingIo) runs on the dispatcher's single
// worker, which is therefore the only Transact() caller in the background
// profile: the UI thread never competes for the EngineClient transaction
// mutex or waits on the pipe. The EngineClient must outlive the dispatcher
// (TextService stops the dispatcher before the engine member is destroyed).
#include "background_dispatcher.h"
#include "engine_backend.h"

#include <atomic>

namespace ddskk {

class EngineClientBackend final : public BackgroundBackend {
 public:
  // Conversion on the full dictionary can take >10 s; the worker waits, the
  // UI never does. Stop() cancels the pending I/O instead of waiting this out.
  static constexpr DWORD kStatefulTimeoutMs = 30000;
  static constexpr DWORD kPollTimeoutMs = 5000;

  explicit EngineClientBackend(EngineBackend* client) : client_(client) {}

  BackgroundReply Feed(const std::u32string& keys) override {
    return Wrap(cancelled_ ? std::nullopt : client_->SendKeys(keys, kStatefulTimeoutMs));
  }
  BackgroundReply Control(EngineControl control) override {
    return Wrap(cancelled_ ? std::nullopt : client_->SendControl(control, kStatefulTimeoutMs));
  }
  BackgroundReply Select(unsigned index, bool commit) override {
    if (cancelled_) return {};
    return Wrap(client_->SelectCandidate(index, last_.candidate_index, last_.candidates.size(),
                                         commit, kStatefulTimeoutMs,
                                         [this] { return cancelled_.load(); }));
  }
  BackgroundReply Reset() override {
    return Wrap(cancelled_ ? std::nullopt : client_->Reset(kPollTimeoutMs));
  }
  BackgroundReply Poll() override {
    if (cancelled_) return {};
    auto reply = client_->PollBackground(kPollTimeoutMs);
    if (reply.ok && reply.state) last_ = *reply.state;
    return reply;
  }
  BackgroundReply Publish(uint64_t token) override {
    if (cancelled_) return {};
    auto reply = client_->PublishProposal(token, kPollTimeoutMs);
    if (reply.ok && reply.state) last_ = *reply.state;
    return reply;
  }
  bool Discard(uint64_t token) override {
    return !cancelled_ && client_->DiscardProposal(token, kPollTimeoutMs);
  }
  bool Recover() override {
    if (cancelled_) return false;
    client_->Disconnect();
    client_->MarkNeedsResync();
    return client_->Reset(kPollTimeoutMs).has_value();
  }
  void CancelPendingIo() override {
    cancelled_ = true;
    client_->CancelPendingIo();
  }

 private:
  BackgroundReply Wrap(std::optional<EngineState> state) {
    BackgroundReply reply;
    if (!state) return reply;
    last_ = *state;
    reply.ok = true;
    reply.state = std::move(state);
    return reply;
  }

  EngineBackend* client_;
  std::atomic<bool> cancelled_{false};
  EngineState last_;  // worker-only: current candidate selection for SELECT
};

}  // namespace ddskk
