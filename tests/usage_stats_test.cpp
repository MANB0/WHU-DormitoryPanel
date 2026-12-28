// Portable calendar and aggregate tests. No real meter records are used.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <type_traits>
#include "../include/usage_stats.h"

using namespace usage;
static_assert(std::is_pod<Series>::value && std::is_pod<History>::value,
              "Stats must remain plain records safe for queue copies");

void calendar_cases() {
  char date[11];
  date_text(0, date);
  assert(!strcmp(date, "1970-01-01"));
  date_text(-1, date);
  assert(!date[0]);
  const int64_t midnight = 1709222400LL; // 2024-02-29 16:00 UTC.
  const int32_t today = beijing_day(midnight);
  assert(today == 19783 && today - 1 == beijing_day(midnight - 1));
  date_text(today - 1, date);
  assert(!strcmp(date, "2024-02-29"));
  date_text(today, date);
  assert(!strcmp(date, "2024-03-01"));
  assert(month_days(today) == 0 && month_days(today - 1) == 28);
  assert(month_days(today + 30) == 30);
  assert(month_days(20089) == 0 && month_days(20088) == 30);
  assert(calendar::day_number(2000, 2, 29) == 11016);
  assert(calendar::day_number(2100, 2, 29) == -1);
  assert(calendar::day_number(2024, 4, 31) == -1);
  assert(beijing_day(0) == -1 && beijing_day(1700000000) == -1);
  assert(beijing_day(INT64_MAX) == -1 && beijing_day(INT64_MIN) == -1);
  date_text(beijing_day(2147483648LL), date);
  assert(!strcmp(date, "2038-01-19"));
  date_text(2932896, date);
  assert(!strcmp(date, "9999-12-31"));
  date_text(2932897, date);
  assert(!date[0]);
}

void aggregate_cases() {
  Series s{};
  for (Day &day : s.days) day = Day{-1, -1};
  assert(totals(s, 30).count == 0 && estimated_days(s, 45) == -1);
  s.days[0] = Day{INT32_MAX, INT32_MAX};
  s.days[1] = Day{INT32_MAX, INT32_MAX};
  s.days[22] = Day{500, 800};  // Outside the forecast window.
  s.days[23] = Day{100, 10};
  s.days[24] = Day{-1, 40};
  s.days[25] = Day{32, -1};
  s.days[26] = Day{0, 0};
  s.days[27] = Day{222, 33};
  assert(estimated_days(s, 10.00f) == -1);
  s.days[29] = Day{-1, 17};
  const Totals week = totals(s, 7);
  assert(week.count == 4 && week.fee_count == 5);
  assert(week.centi_kwh == 354 && week.cents == 100);
  assert(estimated_days(s, 0.60f) == 3);
  assert(estimated_days(s, 0.59f) == 2);
  assert(estimated_days(s, 0.599f) == 2);
  assert(estimated_days(s, 0) == 0 && estimated_days(s, -1) == 0);
  assert(estimated_days(s, NAN) == -1 && estimated_days(s, INFINITY) == -1);
  assert(totals(s, INT_MAX).centi_kwh == 2LL * INT32_MAX + 854);
  assert(totals(s, 31).cents == 2LL * INT32_MAX + 900);
  assert(totals(s, 0).count == 0 && totals(s, INT_MIN).fee_count == 0);
  assert(totals(s, 1).count == 0 && totals(s, 1).fee_count == 1);
  for (Day &day : s.days) day = Day{0, 0};
  assert(estimated_days(s, 1.00f) == -1);
}

void month_cases() {
  Series s{};
  const int32_t march = beijing_day(1709222400LL);  // Local March 1, 2024.
  auto unavailable = [&s](int32_t today) {
    const MonthStats m = month_stats(s, today);
    assert(m.kwh == -1 && m.fee == -1 && m.avg_kwh == -1 && m.avg_fee == -1);
  };

  for (Day &d : s.days) d = Day{200, 110};
  s.end_day = march - 1;  // Leap day falls in the previous month.
  unavailable(march);
  unavailable(march + 1);  // Stale end date.
  unavailable(march - 1);  // Unexpected future end date.
  unavailable(-1);
  unavailable(INT32_MIN);
  unavailable(INT32_MAX);

  s.end_day = march;
  s.days[29] = Day{0, 0};
  MonthStats m = month_stats(s, march + 1);
  assert(m.kwh == 0 && m.avg_kwh == 0 && m.fee == 0 && m.avg_fee == 0);

  s.end_day = march + 1;
  s.days[28] = Day{201, -1};
  m = month_stats(s, march + 2);
  assert(m.kwh == 201 && m.avg_kwh == 101 && m.fee == -1 && m.avg_fee == -1);
  s.days[28] = Day{-1, 117};
  m = month_stats(s, march + 2);
  assert(m.kwh == -1 && m.avg_kwh == -1 && m.fee == 117 && m.avg_fee == 59);
  s.days[28] = Day{-1, -1};
  unavailable(march + 2);

  // Only the three completed days in January count; exclude December.
  const int32_t january = calendar::day_number(2025, 1, 4);
  s.end_day = january - 1;
  s.days[27] = Day{301, 158};
  s.days[28] = Day{0, 0};
  m = month_stats(s, january);
  assert(m.kwh == 301 && m.avg_kwh == 100 && m.fee == 158 && m.avg_fee == 53);

  // A 31st has exactly 30 complete days. Totals need more than 32 bits.
  for (Day &d : s.days) d = Day{INT32_MAX, INT32_MAX};
  s.end_day = march + 29;
  m = month_stats(s, march + 30);
  assert(m.kwh == 30LL * INT32_MAX && m.avg_kwh == INT32_MAX);
  assert(m.fee == 30LL * INT32_MAX && m.avg_fee == INT32_MAX);
  s.days[0] = Day{-1, -1};
  unavailable(march + 30);
}

int main() {
  calendar_cases();
  aggregate_cases();
  month_cases();
  puts("PASS usage calendar, complete-day totals, monthly averages, sparse fees and estimate");
}
