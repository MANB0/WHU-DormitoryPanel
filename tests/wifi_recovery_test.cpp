// Host-only C++11 test. No Arduino SDK, wall clock or network required.
#include <assert.h>
#include <stdio.h>

#include "../include/wifi_recovery.h"

namespace {
using Action = WifiRecovery::Action;

void first_setup() {
  WifiRecovery wifi;
  assert(wifi.poll(100, false, false, false, false) == Action::kNone);
  wifi.start(100, true);
  assert(wifi.connecting());
  assert(wifi.poll(300, false, false, false, false) == Action::kJoin);
  // An association with no usable IPv4 address is not a successful join.
  assert(wifi.poll(20299, true, false, false, false) == Action::kNone);
  assert(wifi.poll(20300, true, false, false, false) == Action::kTimeout);
  assert(!wifi.connected() && !wifi.connecting());
  assert(wifi.poll(120000, false, false, false, false) == Action::kNone);
}

void sustained_outage() {
  WifiRecovery wifi;
  // Begin shortly before millis() wraps, then advance past another wrap.
  uint32_t now = UINT32_MAX - 1000;
  constexpr uint32_t delays[] = {2000, 4000, 8000, 16000, 32000, 60000};
  for (unsigned attempt = 0; attempt < 60000; ++attempt) {
    wifi.start(now, false);
    now += 200;
    assert(wifi.poll(now, false, false, false, true) == Action::kJoin);
    now += WifiRecovery::kConnectTimeoutMs;
    const Action timeout = (attempt % 4 == 3) ? Action::kResetRadio
                                               : Action::kTimeout;
    assert(wifi.poll(now, false, false, false, true) == timeout);
    now += delays[attempt < 5 ? attempt : 5];
    assert(wifi.poll(now - 1, false, false, false, true) == Action::kNone);
    assert(wifi.poll(now, false, false, false, true) == Action::kRetry);
  }
  wifi.start(now, false);
  assert(wifi.poll(now + 200, false, false, false, true) == Action::kJoin);
  assert(wifi.poll(now + 400, true, true, false, true) == Action::kOnline);
  assert(wifi.connected());
  // The UI refresh is emitted only once, and success resets the retry delay.
  assert(wifi.poll(now + 600, true, true, false, true) == Action::kNone);
  assert(wifi.poll(now + 800, true, false, false, true) == Action::kLost);
  assert(!wifi.connected());
  assert(wifi.poll(now + 2799, false, false, false, true) == Action::kNone);
  assert(wifi.poll(now + 2800, false, false, false, true) == Action::kRetry);
}

void loss_during_scan() {
  WifiRecovery wifi;
  wifi.start(0, false);
  assert(wifi.poll(200, false, false, false, true) == Action::kJoin);
  assert(wifi.poll(400, true, true, false, true) == Action::kOnline);
  const uint32_t now = UINT32_MAX - 700;
  assert(wifi.poll(now, false, false, true, true) == Action::kLost);
  assert(wifi.poll(now + 2000, false, false, true, true) == Action::kNone);
  assert(wifi.poll(now + 2200, true, true, true, true) == Action::kOnline);
  assert(wifi.poll(now + 2400, false, false, true, true) == Action::kLost);
  assert(wifi.poll(now + 4500, false, false, true, true) == Action::kNone);
  assert(wifi.poll(now + 4700, false, false, false, true) == Action::kRetry);
}

void manual_override() {
  WifiRecovery wifi;
  wifi.start(0, false);
  assert(wifi.poll(200, false, false, false, true) == Action::kJoin);
  wifi.start(600, true);
  // Neither a stale previous link nor a mismatching AP can confirm the
  // entered credentials. The saved network is still eligible for retry.
  assert(wifi.poll(800, true, true, false, true) == Action::kNone);
  assert(wifi.poll(1000, false, false, false, true) == Action::kJoin);
  assert(wifi.poll(3000, true, false, false, true) == Action::kNone);
  assert(wifi.poll(21000, true, false, false, true) == Action::kTimeout);
  assert(wifi.poll(23000, false, false, false, true) == Action::kRetry);
  wifi.start(23000, false);
  assert(wifi.poll(25000, true, true, false, true) == Action::kResetRadio);
  assert(!wifi.connected());
}
}  // namespace

int main() {
  first_setup();
  sustained_outage();
  loss_during_scan();
  manual_override();
  puts("Wi-Fi recovery tests passed");
}
