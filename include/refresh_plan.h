#pragma once

#include <stdint.h>

// Owned by the UI task. millis() differences remain valid across rollover.
// The API semaphore is claimed separately; a busy API never consumes a request.
class RefreshPlan {
 public:
  static constexpr uint32_t kRegularMs = 30UL * 60 * 1000;
  static constexpr uint32_t kMaxBackoffMs = 15UL * 60 * 1000;

  void clear() { *this = RefreshPlan{}; }

  void request(uint32_t now) {
    // Manual refresh can skip ordinary backoff, but not a server cooldown.
    if (limited(now) || running_) return;
    schedule(now, 0);
  }

  void connected(uint32_t now) {
    if (running_) {
      reconnected_ = true;
    } else {
      request(now);
    }
  }

  void after_credit(uint32_t now) {
    if (running_) follow_up_ = true;
    else request(now);
  }

  // A read started before payment confirmation cannot verify a new balance.
  bool superseded() const { return follow_up_; }

  bool due(uint32_t now) const {
    return scheduled_ && !running_ && now - since_ >= delay_;
  }

  // Do not start optional work just before a scheduled balance query.
  bool idle_for(uint32_t now, uint32_t window_ms) const {
    if (running_) return false;
    const uint32_t elapsed = now - since_;
    return !scheduled_ || (elapsed < delay_ && delay_ - elapsed > window_ms);
  }

  bool limited(uint32_t now) const {
    return limited_ && scheduled_ && now - since_ < delay_;
  }

  void started() {
    scheduled_ = false;
    running_ = true;
    reconnected_ = false;
    limited_ = false;
  }

  void success(uint32_t now) {
    failures_ = 0;
    schedule(now, follow_up_ ? 0 : kRegularMs);
  }

  void failure(uint32_t now, bool rate_limited = false,
               bool configuration = false) {
    // Even a failed first query must schedule the next attempt. A late failure
    // from the old connection deserves one prompt retry on the new network.
    uint32_t delay = 30000UL << failures_;
    if (delay > kMaxBackoffMs) delay = kMaxBackoffMs;
    if (failures_ < 5) ++failures_;
    if (reconnected_ || follow_up_) delay = 2000;
    if (rate_limited && delay < 120000UL) delay = 120000UL;
    if (configuration) delay = kRegularMs;
    schedule(now, delay);
    limited_ = rate_limited;
  }

 private:
  void schedule(uint32_t now, uint32_t delay) {
    since_ = now;
    delay_ = delay;
    scheduled_ = true;
    running_ = false;
    follow_up_ = false;
    reconnected_ = false;
    limited_ = false;
  }

  uint32_t since_ = 0;
  uint32_t delay_ = 0;
  uint8_t failures_ = 0;
  bool scheduled_ = false;
  bool running_ = false;
  bool follow_up_ = false;
  bool reconnected_ = false;
  bool limited_ = false;
};
