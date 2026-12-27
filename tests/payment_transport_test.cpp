#include "payment_transport.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

using namespace payment_transport;

static Origin origin(const char *url) {
  Origin out;
  assert(parse(url, strlen(url), out));
  return out;
}

int main() {
  const auto gateway = origin("http://pay.whu.edu.cn/paycenter/submit");
  const auto upgrade = origin("https://PAY.whu.edu.cn:443/paycenter/query");
  const auto api = origin("http://zwhqbsd.whu.edu.cn/ICBS_V2_Server/");
  const auto alipay = origin("https://openapi.alipay.com/gateway.do");
  const auto cashier = origin("https://cashier.alipay.com?foo=/path");
  const auto wechat = origin("https://pay.weixin.qq.com/");
  const auto tenpay = origin("https://wx.tenpay.com/");
  assert(cashier.authority_end == strlen("https://cashier.alipay.com"));
  assert(!strcmp(upgrade.host, "pay.whu.edu.cn"));
  assert(upgrade.same_origin(origin("https://pay.whu.edu.cn/")));
  assert(!gateway.same_origin(upgrade));
  assert(valid_hop(gateway, upgrade) && !valid_hop(upgrade, gateway));
  assert(valid_hop(gateway, alipay) && valid_hop(gateway, wechat));
  assert(valid_hop(alipay, cashier) && valid_hop(wechat, tenpay));
  assert(!valid_hop(wechat, alipay) && !valid_hop(cashier, api));
  assert(!valid_hop(api, gateway) && !valid_hop(tenpay, gateway));

  const char *bad[] = {
      "http://qr.alipay.com/", "http://pay.weixin.qq.com/",
      "https://example.com/", "https://pay.whu.edu.cn.example.org/",
      "https://.alipay.com/", "https://a..alipay.com/",
      "https://a-.alipay.com/", "https://malipay.com/",
      "https://pay.whu.edu.cn@openapi.alipay.com/",
      "https://x%2e.alipay.com/", "https://pay.whu.edu.cn:4430/",
      "http://pay.whu.edu.cn:443/", "https://pay.whu.edu.cn:80/",
      "https://pay.whu.edu.cn/hi\r\nfoo", "https://pay.whu.edu.cn/a b",
      "https://pay.whu.edu.cn/#ref", "https://pay.whu.edu.cn\\@a/",
      "weixin://wxpay/foo", "//pay.whu.edu.cn/", ""};
  for (auto url : bad) {
    Origin out;
    assert(!parse(url, strlen(url), out));
  }
  const char embedded[] = "https://qr.alipay.com/\0another";
  Origin out;
  assert(!parse(embedded, sizeof(embedded) - 1, out));
  assert(!safe_text("x\ny", 3, 8));
  assert(!safe_text("abc", 3, 2));
  assert(!within(SIZE_MAX, 10, kPageLimit));
  assert(!within(kPageLimit, SIZE_MAX, kPageLimit));
  assert(within(kPageLimit - 5, 5, kPageLimit));
  assert(!within(kPageLimit - 5, 6, kPageLimit));

  for (int status = 300; status < 400; ++status) {
    bool switch_to_get = status == 301 || status == 302 || status == 303;
    assert(!redirect_to_get(status, true, true));
    assert(!redirect_to_get(status, false, true));
    assert(redirect_to_get(status, true, false) == switch_to_get);
    assert(redirect_to_get(status, false, false) ==
           (switch_to_get || status == 307 || status == 308));
  }
  assert(path_matches("/a/b", "/a") && path_matches("/a/b", "/a/"));
  assert(!path_matches("/abc", "/a") && !path_matches("/a", "/a/"));
  assert(cookie_applies(cashier, alipay.host, "alipay.com", "/a", "/", true));
  assert(!cookie_applies(cashier, alipay.host, "", "/a", "/", true));
  assert(!cookie_applies(cashier, gateway.host, "alipay.com", "/", "/", false));
  assert(!cookie_applies(cashier, alipay.host, "com", "/", "/", false));
  assert(!cookie_applies(gateway, upgrade.host, "", "/", "/", true));
  assert(cookie_applies(gateway, gateway.host, "", "/pay/c", "/pay", false));
  assert(!cookie_applies(gateway, gateway.host, "", "/pay2", "/pay", false));
  puts("Payment transport policy tests passed");
}
