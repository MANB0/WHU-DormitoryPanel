#pragma once

#include <ctype.h>
#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>

#include "electricity_client.h"

namespace electricity_read {

// A school login is expensive on the S3. Share it across the few requests
// made while choosing a room, not indefinitely or across different IPs.
constexpr uint32_t kSessionMs = 5UL * 60UL * 1000UL;
constexpr uint32_t kRetryWindowMs = 15000;
constexpr uint32_t kMaxBodyBytes = 512UL * 1024UL;
constexpr uint16_t kMaxOptions = 1024;

inline bool session_valid(uint32_t now, uint32_t issued, uint32_t current_ip,
                          uint32_t issued_ip) {
  return current_ip != 0 && current_ip == issued_ip &&
         now - issued < kSessionMs;
}

inline ElectricityError http_error(int status) {
  if (status == 401 || status == 403) return ElectricityError::kAuthentication;
  if (status == 429) return ElectricityError::kRateLimited;
  if (status <= 0 || status == 408 || (status >= 500 && status <= 599)) {
    return ElectricityError::kNetwork;
  }
  return ElectricityError::kOther;
}

enum class Action : uint8_t { kStop, kRetry, kBackoff, kRenew };

// One retry budget for the *whole* read, including login. No nested retry
// loops, extra sign-ins for an incorrect password, or retries for optional
// day statistics. Payment requests never enter this state machine.
struct RetryBudget {
  explicit RetryBudget(uint32_t now) : started(now) {}
  const uint32_t started;
  bool spent = false;

  Action next(ElectricityError reason, bool cached_login, bool online,
              uint32_t now) {
    if (spent || !online || now - started >= kRetryWindowMs) return Action::kStop;
    Action action = Action::kStop;
    if (reason == ElectricityError::kAuthentication && cached_login) {
      action = Action::kRenew;
    } else if (reason == ElectricityError::kRateLimited) {
      action = Action::kBackoff;
    } else if (reason == ElectricityError::kNetwork ||
               reason == ElectricityError::kInvalidData) {
      action = Action::kRetry;
    }
    if (action != Action::kStop) spent = true;
    return action;
  }
};

inline double decimal(const char *value, double fallback) {
  if (value == nullptr) return fallback;
  while (isspace(static_cast<unsigned char>(*value))) ++value;
  const char *start = value;
  if (*value == '+' || *value == '-') ++value;
  if ((*value < '0' || *value > '9') && *value != '.') return fallback;
  if (value[0] == '0' && (value[1] == 'x' || value[1] == 'X')) return fallback;
  char *end = nullptr;
  const double parsed = strtod(start, &end);
  if (end == start || !isfinite(parsed) || fabs(parsed) > FLT_MAX) return fallback;
  while (isspace(static_cast<unsigned char>(*end))) ++end;
  return *end == '\0' ? parsed : fallback;
}

// LVGL uses newline-delimited dropdown options. Each accepted entry must
// produce precisely one line and fit in its destination without truncation.
inline bool option_fits(const char *text, size_t capacity) {
  if (!text || !*text) return false;
  for (size_t i = 0; i < capacity; ++i) {
    const unsigned char c = text[i];
    if (c == 0) return true;
    if (c < 32 || c == 127) return false;
  }
  return false;
}

}  // namespace electricity_read
