// Offline fixtures for the exact production policy. No network or QR payment.
#include <assert.h>
#include <stdio.h>

#include "../include/payment_guard.h"

namespace {
using namespace payment_guard;
using Method = ElectricityPaymentMethod;
constexpr char id[] = "A20260101010101001";
constexpr char same_second[] = "A20260101010101002";

void amounts() {
  assert(amount_cents("0.01") == 1);
  assert(amount_cents("0002.3") == 230);
  assert(amount_cents("19.99") == 1999);
  assert(amount_cents("100000.00") == kMaxCents);
  const char *invalid[] = {nullptr, "", "0.00", "-1", "1.", ".1", "0.009",
                           "0.999", "1e2", "NaN", "100000.01", "1.2.3",
                           " 10.00", "99999999999999999999999999999999"};
  for (const char *s : invalid) assert(!amount_cents(s));
  assert(numeric_cents(19.99) == 1999);
  assert(numeric_cents(0.01) == 1);
  assert(!numeric_cents(0.009) && !numeric_cents(-1) && !numeric_cents(NAN));
  assert(!numeric_cents(100000.01));
}

void order_request() {
  assert(valid_order(id));
  assert(!valid_order("A20") && !valid_order("A2098\n"));
  assert(!valid_order("A20123456789012345678901234567890123456789"));
  assert(!valid_order(nullptr));
  assert(can_continue(0, 0, false, "gateway"));
  assert(!can_continue(0, 0, true, "unfinished order 428"));
  assert(!can_continue(428, 0, false, "old order"));
  assert(!can_continue(0, 428, false, "old order"));
  assert(!can_continue(0, 0, false, ""));
  assert(!can_continue(NAN, 0, false, "malformed"));
  assert(cooldown_seconds(0, 0) == 60);
  assert(cooldown_seconds(59999, 0) == 1);
  assert(cooldown_seconds(60000, 0) == 0);
  assert(cooldown_seconds(500, UINT32_MAX - 499) == 59);
}

void gateway_binding() {
  OrderFields fields;
  assert(fields.scan("{\"channelOrderNo\":\"A20260101010101001\","
                     "\"orderAmount\" : \"12.30\"}"));
  assert(fields.matches(nullptr, 1230, true));
  assert(fields.matches(id, 1230, true));
  assert(!fields.matches(same_second, 1230, false));
  assert(!fields.matches(id, 1231, true));
  assert(fields.scan("{\\\"out_trade_no\\\":\\\"A20260101010101001\\\","
                     "\\\"total_amount\\\":\\\"12.30\\\"}"));
  assert(fields.scan("{&quot;orderAmount&quot;:&quot;12.30&quot;}"));
  assert(fields.scan("{\"orderAmount\":12.30}"));
  assert(fields.scan("var payAmt = '12.30';"));
  assert(!fields.scan("var payAmt = '1.23';"));
  assert(!fields.scan("{\"orderAmount\":\"12.309\"}"));
  assert(!fields.scan("{\"channelOrderNo\":\"A20260101010101002\"}"));
  OrderFields missing;
  assert(missing.scan("{\"orderAmount\":12.30}"));
  assert(!missing.matches(nullptr, 1230, true));
  OrderFields no_amount;
  assert(no_amount.scan("{\"channelOrderNo\":\"A20260101010101001\"}"));
  assert(!no_amount.matches(nullptr, 1230, true));
  assert(!OrderFields{}.scan("{\"orderAmount\":1,\"orderAmount\":2}"));
  assert(!OrderFields{}.scan("{\"orderAmount\":12e3}"));
  assert(!OrderFields{}.scan("{\"channelOrderNo\":\"\"}"));
  const char *wechat = "weixin://wxpay/test-only";
  const char *alipay = "https://qr.alipay.com/test-only";
  assert(valid_qr(Method::kWechat, wechat));
  assert(valid_qr(Method::kAlipay, alipay));
  assert(!valid_qr(Method::kWechat, alipay));
  assert(!valid_qr(Method::kAlipay, wechat));
  assert(!valid_qr(Method::kAlipay, "https://qr.alipay.com.invalid/q"));
  assert(!valid_qr(Method::kWechat, "weixin://wxpay/"));
  assert(!valid_qr(Method::kWechat, "weixin://wxpay/x\ny"));
  char long_qr[385];
  memset(long_qr, 'x', sizeof(long_qr));
  memcpy(long_qr, wechat, strlen(wechat));
  long_qr[384] = 0;
  assert(!valid_qr(Method::kWechat, long_qr));
}

void confirmation() {
  assert(wechat_state("00", "00") == Channel::kPaid);
  assert(wechat_state("00", "") != Channel::kPaid);
  assert(wechat_state("error", "00") != Channel::kPaid);
  assert(alipay_state("", "", "TRADE_SUCCESS", "") == Channel::kPaid);
  assert(alipay_state("", "", "NOT_TRADE_SUCCESS", "") == Channel::kPending);
  assert(alipay_state("", "", "SUCCESS", "") == Channel::kPending);
  assert(alipay_state("0", "EXPIRED", "", "") == Channel::kExpired);
  assert(alipay_state("0", "", "WAIT_BUYER_PAY", "") == Channel::kPending);
  assert(alipay_state("0", "", "", "") == Channel::kPaid);
  assert(current(7, 7, "R1", "R1"));
  assert(!current(7, 8, "R1", "R1"));
  assert(!current(7, 7, "R1", "R2"));
  assert(!current(7, 7, "", ""));
  assert(!current(0, 0, "R1", "R1"));
  assert(credited(id, 1230, id, "", "", 1230, "充值成功"));
  assert(credited(id, 1230, "", id, "", 1230, "CREDITED"));
  assert(!credited(id, 1230, "", "", "", 1230, "充值成功"));
  assert(!credited(id, 1230, id, "", "", 1231, "充值成功"));
  assert(!credited(id, 1230, same_second, "", "", 1230, "充值成功"));
  assert(!credited(id, 1230, "XA20260101010101001", "", "", 1230, "充值成功"));
  const char *states[] = {nullptr, "", "待支付", "已退款", "失败", "PENDING",
                          "充值成功后退款", "UNKNOWN"};
  for (const char *s : states) assert(!credited(id, 1230, id, "", "", 1230, s));
}
}  // namespace

int main() {
  amounts();
  order_request();
  gateway_binding();
  confirmation();
  puts("payment order, channel, credit and cancellation checks: PASS");
}
