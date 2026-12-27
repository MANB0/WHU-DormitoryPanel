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

void since_charge_cases() {
  const int32_t today = calendar::day_number(2024, 3, 2);
  Series s{};
  s.end_day = today - 1;
  for (Day &day : s.days) day = Day{-1, -1};
  Order latest{calendar::day_number(2024, 2, 28), 1000, 1439};
  assert(since_charge_average(s, latest, today) == -1);
  assert(since_charge_fee(s, latest, today) == -1);
  s.days[27] = Day{99999, 1}; // Recharge day is excluded.
  s.days[28] = Day{201, -1};  // Missing daily fees don't affect kWh.
  s.days[29] = Day{0, 0};
  assert(since_charge_average(s, latest, today) == 101);
  assert(since_charge_fee(s, latest, today) == -1);
  s.days[28] = Day{-1, 117};
  assert(since_charge_average(s, latest, today) == -1);
  assert(since_charge_fee(s, latest, today) == 59);
  s.days[28] = Day{201, 117};
  const ChargeAverages both = since_charge_averages(s, latest, today);
  assert(both.centi_kwh == 101 && both.cents == 59);
  ++latest.day;
  assert(since_charge_average(s, latest, today) == 0);
  assert(since_charge_fee(s, latest, today) == 0);
  for (latest.day = today - 1; latest.day <= today + 1; ++latest.day) {
    assert(since_charge_average(s, latest, today) == -1);
    assert(since_charge_fee(s, latest, today) == -1);
  }
  const int32_t january = calendar::day_number(2025, 1, 3);
  s.end_day = january - 1;
  latest = Order{calendar::day_number(2024, 12, 30), 100, 0xffff};
  s.days[27] = Day{100, -1};
  assert(since_charge_average(s, latest, january) == 100);
  s.days[28].centi_kwh = -1;
  assert(since_charge_average(s, latest, january) == -1);
  for (Day &day : s.days) day = Day{INT32_MAX, INT32_MAX};
  latest.day = s.end_day - kDays;
  assert(since_charge_average(s, latest, january) == INT32_MAX);
  assert(since_charge_fee(s, latest, january) == INT32_MAX);
  assert(since_charge_fee(s, latest, january + 1) == -1);
  assert(since_charge_average(s, latest, january + 1) == -1);
  assert(since_charge_average(s, latest, january - 1) == -1);
  assert(since_charge_average(s, latest, -1) == -1);
  assert(since_charge_average(s, latest, INT32_MIN) == -1);
  assert(since_charge_average(s, Order{}, january) == -1);
  --latest.day;
  assert(since_charge_average(s, latest, january) == -1);
  for (Day &day : s.days) day = Day{123, 50};
  PriorCredit old{january, latest, {154, 81, 1, 1}};
  auto extended = since_charge_averages(s, latest, january, &old);
  assert(extended.centi_kwh == 124 && extended.cents == 51);
  old.earlier.fee_count = 0;
  extended = since_charge_averages(s, latest, january, &old);
  assert(extended.centi_kwh == 124 && extended.cents == -1);
  --old.as_of;
  assert(since_charge_averages(s, latest, january, &old).centi_kwh == -1);
  latest.day = january - 119;
  old = PriorCredit{january, latest, {88 * 123, 88 * 50, 88, 88}};
  extended = since_charge_averages(s, latest, january, &old);
  assert(extended.centi_kwh == 123 && extended.cents == 50);
  assert(since_charge_fee(s, latest, january) == -1);
  latest.day = INT32_MIN;
  assert(since_charge_average(s, latest, january) == -1);
  latest = Order{january - 2, 100, 1440};
  assert(since_charge_average(s, latest, january) == -1);
  latest = Order{january - 2, 0, 0};
  assert(since_charge_average(s, latest, january) == -1);
}

int main() {
  calendar_cases();
  aggregate_cases();
  since_charge_cases();
  puts("PASS usage calendar, complete-day totals, post-credit average, sparse fees and estimate");
}
