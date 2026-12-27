#pragma once

#include <limits.h>
#include <math.h>
#include <stdint.h>

namespace usage {

static constexpr int kDays = 30;
static constexpr int kMaxOrders = 24;
static constexpr int kLookbackDays = 120;

// Copyable records only. Each metric uses -1 for missing data; zero is real.
struct Day {
  int32_t centi_kwh;
  int32_t cents;
};
struct Series {
  int32_t end_day;  // Beijing yesterday, inclusive, at index kDays-1.
  Day days[kDays];
};
struct Order {
  int32_t day;
  int32_t cents;
  uint16_t minute;  // Minutes since local midnight, or 0xffff for date only.
};
struct Totals {
  int64_t centi_kwh;
  int64_t cents;
  int count;
  int fee_count;
};
// Optional continuation when the most recent credit predates the chart.
// Keep just one credit and the totals strictly preceding the chart window.
struct PriorCredit {
  int32_t as_of;
  Order last;
  Totals earlier;
};
struct History {
  int32_t end_day;  // Beijing today, inclusive.
  Order orders[kMaxOrders];
  uint16_t count;
  bool truncated;
  PriorCredit prior;
};

namespace calendar {
inline bool leap(int year) {
  return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}
inline int days_in_month(int year, int month) {
  static const uint8_t lengths[] = {31,28,31,30,31,30,31,31,30,31,30,31};
  return month == 2 && leap(year) ? 29 : lengths[month - 1];
}
inline int32_t jan1(int year) {
  const int y = year - 1;
  // 477 Gregorian leap years precede the Unix epoch.
  return (year - 1970) * 365 + y / 4 - y / 100 + y / 400 - 477;
}
inline int32_t day_number(int year, int month, int day) {
  if (year < 1970 || year > 9999 || month < 1 || month > 12 ||
      day < 1 || day > days_in_month(year, month)) return -1;
  int32_t result = jan1(year) + day - 1;
  for (int i = 1; i < month; ++i) result += days_in_month(year, i);
  return result;
}
inline bool split(int32_t day, int &year, int &month, int &date) {
  if (day < 0 || day >= jan1(10000)) return false;
  year = 1970;
  int upper = 10000;
  while (upper - year > 1) {
    const int mid = (year + upper) / 2;
    if (jan1(mid) <= day) year = mid;
    else upper = mid;
  }
  day -= jan1(year);
  month = 1;
  while (day >= days_in_month(year, month)) {
    day -= days_in_month(year, month++);
  }
  date = day + 1;
  return true;
}
}  // namespace calendar

// Match the panel's clock-ready test. UTC+8 is independent of host timezone
// and does not rely on 32-bit time_t for 2038 and later.
inline int32_t beijing_day(int64_t unix_seconds) {
  if (unix_seconds <= 1700000000LL ||
      unix_seconds >= int64_t(calendar::jan1(10000)) * 86400 - 28800) return -1;
  return int32_t((unix_seconds + 28800) / 86400);
}

// Destination must have 11 bytes. An invalid day produces an empty string.
inline void date_text(int32_t day, char *out) {
  if (!out) return;
  int y, m, d;
  out[0] = '\0';
  if (!calendar::split(day, y, m, d)) return;
  for (int i = 3; i >= 0; --i, y /= 10) out[i] = char('0' + y % 10);
  out[4] = out[7] = '-';
  out[5] = char('0' + m / 10);
  out[6] = char('0' + m % 10);
  out[8] = char('0' + d / 10);
  out[9] = char('0' + d % 10);
  out[10] = '\0';
}

inline Totals totals(const Series &s, int last_n) {
  Totals sum{};
  if (last_n <= 0) return sum;
  const int first = last_n >= kDays ? 0 : kDays - last_n;
  for (int i = first; i < kDays; ++i) {
    const Day &day = s.days[i];
    if (day.centi_kwh >= 0) {
      sum.centi_kwh += day.centi_kwh;
      ++sum.count;
    }
    if (day.cents >= 0) {
      sum.cents += day.cents;
      ++sum.fee_count;
    }
  }
  return sum;
}

inline int month_days(int32_t today) {
  int y, m, d;
  return calendar::split(today, y, m, d) ? d - 1 : 0;
}

// Daily readings cannot separate consumption before and after a recharge.
// Include only whole Beijing days after the credit, through yesterday.
// Each daily mean needs complete coverage of its own metric only.
struct ChargeAverages {
  int64_t centi_kwh;
  int64_t cents;
};

inline ChargeAverages since_charge_averages(const Series &s, const Order &latest,
                                           int32_t today, const PriorCredit *prior = nullptr) {
  ChargeAverages result{-1, -1};
  if (today <= 0 || today >= calendar::jan1(10000) || s.end_day != today - 1 ||
      latest.day <= 0 || latest.cents <= 0 ||
      (latest.minute >= 1440 && latest.minute != 0xffff)) return result;
  const int days = s.end_day - latest.day;
  if (days <= 0 || days >= kLookbackDays) return result;
  Totals sum = totals(s, days);
  if (days > kDays) {
    if (!prior || prior->as_of != today || prior->last.day != latest.day) return result;
    sum.centi_kwh += prior->earlier.centi_kwh;
    sum.cents += prior->earlier.cents;
    sum.count += prior->earlier.count;
    sum.fee_count += prior->earlier.fee_count;
  }
  if (sum.count == days) result.centi_kwh = (sum.centi_kwh + days / 2) / days;
  if (sum.fee_count == days) result.cents = (sum.cents + days / 2) / days;
  return result;
}

inline int64_t since_charge_average(const Series &s, const Order &latest,
                                    int32_t today) {
  return since_charge_averages(s, latest, today).centi_kwh;
}

inline int64_t since_charge_fee(const Series &s, const Order &latest,
                               int32_t today) {
  return since_charge_averages(s, latest, today).cents;
}

inline int estimated_days(const Series &s, float balance_yuan) {
  const Totals week = totals(s, 7);
  if (!isfinite(balance_yuan) || week.fee_count < 5 || week.cents <= 0) return -1;
  if (balance_yuan <= 0) return 0;
  // Recover integer cents from the client's two-decimal float before taking
  // the floor of balance / average daily fee. Never infer a tariff from kWh.
  const double raw = double(balance_yuan) * 100.0;
  const double nearest = floor(raw + 0.5);
  const double available = float(nearest / 100.0) == balance_yuan
                               ? nearest : floor(raw);
  const double days = floor(available * week.fee_count / week.cents);
  return days <= INT_MAX ? int(days) : -1;
}

}  // namespace usage
