#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "payment_guard.h"

// A single NVS blob is committed per logical change. Keep fixed-width fields
// and versioned keys. Do not persist QR payloads, cookies or network sessions.
namespace panel_records {

template <size_t N>
inline bool field(const char (&value)[N]) {
  for (size_t i = 0; i < N; ++i) {
    unsigned char c = value[i];
    if (!c) return i > 0;
    if (c < 32 || c == 127) return false;
  }
  return false;
}

template <size_t N>
inline bool copy(char (&dest)[N], const char *src) {
  if (!src || strlen(src) >= N) return false;
  strcpy(dest, src);
  return field(dest);
}

struct Room {
  char area[64], area_id[32], building[64], building_id[32], name[64], id[32];
  int16_t floor;
  bool valid() const {
    return field(area) && field(area_id) && field(building) &&
           field(building_id) && field(name) && field(id) && floor != 0;
  }
};

struct Reading {
  char room[32];
  ElectricityData value;
  bool valid(const char *selected) const {
    return field(room) && payment_guard::equal(room, selected) &&
           isfinite(value.balance_yuan) &&
           memchr(value.last_read, 0, sizeof(value.last_read)) &&
           memchr(value.fetched_at, 0, sizeof(value.fetched_at));
  }
};

enum class Progress : uint8_t { kUncertain = 1, kPending, kChannelPaid };

struct Order {
  uint64_t created_at;
  uint32_t cents;
  float previous_balance;
  char id[40], room[32];
  ElectricityPaymentMethod method;
  Progress progress;

  bool matches_room(const char *selected) const {
    return field(room) && payment_guard::equal(room, selected) &&
           payment_guard::valid_method(method) && payment_guard::valid_amount(cents);
  }
  bool verifiable(const char *selected) const {
    return matches_room(selected) && created_at > 1700000000ULL &&
           field(id) && payment_guard::valid_order(id) &&
           (progress == Progress::kPending || progress == Progress::kChannelPaid);
  }
};

// In-memory observations only. A change in a shared room's balance does not
// establish the identity of a particular payment or complete its NVS record.
struct PaidFollowUp {
  bool balance_increased = false;
  uint8_t retries = 0;
  uint32_t checked_at = 0;

  void observe(float before, float after, uint32_t cents) {
    // At 2^17 yuan a float can no longer distinguish adjacent cents.
    if (!isfinite(before) || !isfinite(after) || !payment_guard::valid_amount(cents) ||
        after <= before || fabs(before) >= 131072 || fabs(after) >= 131072) return;
    // Balances may be negative. Compare their displayed amounts to the cent.
    if (round(double(after) * 100) - round(double(before) * 100) == cents)
      balance_increased = true;
  }

  bool pending() const { return !balance_increased && retries < 3; }
  bool due(uint32_t now) const {
    const uint32_t delays[] = {15000, 45000, 120000};
    return pending() && now - checked_at >= delays[retries];
  }
};

// Use a monotonic upper bound as well as the server time. A clock adjustment
// must never extend an already displayed QR or wrap the subtraction.
inline uint32_t seconds_left(uint64_t created, uint64_t now,
                             uint32_t shown_ms, uint32_t tick,
                             uint32_t lifetime) {
  if (!created || now < created || now - created >= lifetime) return 0;
  const uint32_t ticks = (tick - shown_ms) / 1000;
  if (ticks >= lifetime) return 0;
  const uint32_t age = static_cast<uint32_t>(now - created);
  return lifetime - (age > ticks ? age : ticks);
}
}  // namespace panel_records
