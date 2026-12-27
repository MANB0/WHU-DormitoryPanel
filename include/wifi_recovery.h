#pragma once

#include <stdint.h>

// Runs on the UI thread. All timers use unsigned elapsed time so that a
// rollover of millis() does not cancel an attempt or postpone a retry.
class WifiRecovery {
 public:
  enum class Action {
    kNone,
    kJoin,
    kOnline,
    kLost,
    kRetry,
    kTimeout,
    kResetRadio,
  };

  static constexpr uint32_t kConnectTimeoutMs = 20000;
  static constexpr uint32_t kScanTimeoutMs = 20000;

  bool connected() const { return state_ == State::kConnected; }
  bool connecting() const {
    return state_ == State::kDisconnecting || state_ == State::kConnecting;
  }

  // The caller requests a disconnect before joining. Never accept the
  // previous association as proof that a newly entered password works.
  void start(uint32_t now, bool manual) {
    if (manual) reset_backoff();
    state_ = State::kDisconnecting;
    since_ = now;
  }

  // A user-requested scan takes priority over a background join. Keep a
  // retry scheduled without counting the interruption as a failed attempt.
  void pause_for_scan(uint32_t now) {
    if (!connecting()) return;
    state_ = State::kWaiting;
    since_ = now;
    if (!retry_ms_) retry_ms_ = 2000;
  }

  // 'linked' includes a stale driver status. 'ready' additionally requires
  // the expected access point and a valid IPv4 address.
  Action poll(uint32_t now, bool linked, bool ready, bool scanning,
              bool has_saved_network) {
    const uint32_t elapsed = now - since_;
    switch (state_) {
      case State::kIdle:
        break;
      case State::kDisconnecting:
        if (!linked && elapsed >= 150) {
          state_ = State::kConnecting;
          since_ = now;
          return Action::kJoin;
        }
        if (elapsed >= 2000) {
          wait_for_retry(now, has_saved_network);
          return Action::kResetRadio;
        }
        break;
      case State::kConnecting:
        if (ready) return online();
        if (elapsed >= kConnectTimeoutMs) {
          wait_for_retry(now, has_saved_network);
          // Escalate prolonged failures without rebooting the panel.
          if (has_saved_network && ++timeouts_ == 4) {
            timeouts_ = 0;
            return Action::kResetRadio;
          }
          return Action::kTimeout;
        }
        break;
      case State::kConnected:
        if (!ready) {
          wait_for_retry(now, has_saved_network);
          return Action::kLost;
        }
        break;
      case State::kWaiting:
        // A transient loss can clear by itself before the retry is due.
        if (ready) return online();
        if (!scanning && elapsed >= retry_ms_) return Action::kRetry;
        break;
    }
    return Action::kNone;
  }

 private:
  enum class State { kIdle, kDisconnecting, kConnecting, kConnected, kWaiting };
  State state_ = State::kIdle;
  uint32_t since_ = 0;
  uint32_t retry_ms_ = 0;
  uint8_t timeouts_ = 0;

  void reset_backoff() {
    retry_ms_ = 0;
    timeouts_ = 0;
  }

  Action online() {
    state_ = State::kConnected;
    reset_backoff();
    return Action::kOnline;
  }

  void wait_for_retry(uint32_t now, bool has_saved_network) {
    state_ = has_saved_network ? State::kWaiting : State::kIdle;
    since_ = now;
    retry_ms_ = retry_ms_ == 0 ? 2000 : retry_ms_ * 2;
    if (retry_ms_ > 60000) retry_ms_ = 60000;
  }
};
