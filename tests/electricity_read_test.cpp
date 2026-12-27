// Deterministic C++11 tests. No board, school login or external services.
#include <assert.h>
#include <stdio.h>

#include "../include/electricity_read_policy.h"

namespace {
using namespace electricity_read;
using E = ElectricityError;

void session_lifetime() {
  const uint32_t issued = UINT32_MAX - 500;
  const uint32_t ip = 0x0a001234;
  assert(session_valid(issued, issued, ip, ip));
  assert(session_valid(issued + kSessionMs - 1, issued, ip, ip));
  assert(!session_valid(issued + kSessionMs, issued, ip, ip));
  assert(!session_valid(issued + 1, issued, 0, ip));
  assert(!session_valid(issued + 1, issued, ip + 1, ip));
}

void retry_limits() {
  const uint32_t start = UINT32_MAX - 200;
  RetryBudget budget(start);
  assert(budget.next(http_error(-1), false, true, start + 500) == Action::kRetry);
  assert(budget.next(http_error(503), true, true, start + 800) == Action::kStop);
  assert(budget.next(http_error(401), true, true, start + 801) == Action::kStop);
  assert(RetryBudget(0).next(http_error(401), true, true, 1) == Action::kRenew);
  assert(RetryBudget(0).next(http_error(403), false, true, 1) == Action::kStop);
  assert(RetryBudget(0).next(http_error(404), true, true, 1) == Action::kStop);
  assert(RetryBudget(0).next(http_error(429), false, true, 1) == Action::kBackoff);
  assert(RetryBudget(0).next(http_error(408), false, true, 1) == Action::kRetry);
  assert(RetryBudget(0).next(http_error(502), false, true, 1) == Action::kRetry);
  assert(RetryBudget(0).next(E::kInvalidData, true, true, 1) == Action::kRetry);
  assert(RetryBudget(0).next(E::kUnconfigured, true, true, 1) == Action::kStop);
  assert(RetryBudget(0).next(E::kNetwork, true, false, 1) == Action::kStop);
  assert(RetryBudget(start).next(E::kNetwork, false, true,
                                 start + kRetryWindowMs) == Action::kStop);
}

void read_fields() {
  assert(decimal(" 0 ", NAN) == 0);
  assert(decimal("-1.25", NAN) == -1.25);
  assert(decimal("+2.5e1 ", NAN) == 25);
  assert(decimal("-.5", NAN) == -.5);
  const char *invalid[] = {nullptr, "", "  ", "pending", "2.0x", "NaN",
                           "-inf", "1.0.0", "0x2", "1e40", "1e999"};
  for (const char *value : invalid) assert(isnan(decimal(value, NAN)));
  assert(option_fits("0001", 5));
  assert(option_fits("room 1", 7));
  assert(!option_fits("0001", 4));
  assert(!option_fits("101\n102", 32));
  assert(!option_fits("101\r", 32));
  assert(!option_fits("001\x7f", 32));
  assert(!option_fits("", 32));
  assert(!option_fits(nullptr, 32));
}
}  // namespace

int main() {
  session_lifetime();
  retry_limits();
  read_fields();
  puts("electricity read policy: PASS");
}
