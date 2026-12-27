#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Pure policy shared by the on-device HTTP client and the offline tests.
namespace payment_transport {

constexpr size_t kUrlLimit = 8192;
constexpr size_t kPostLimit = 64 * 1024;
constexpr size_t kPageLimit = 192 * 1024;
constexpr size_t kJsonLimit = 32 * 1024;
constexpr size_t kHeaderLimit = 24 * 1024;
constexpr size_t kCookieLimit = 4096;
constexpr size_t kJarLimit = 24;
constexpr size_t kCookieHeaderLimit = 8192;
constexpr unsigned kRedirectLimit = 6;

enum class Site { Unknown, School, Gateway, Alipay, Wechat };

inline bool within(size_t used, size_t incoming, size_t limit) {
  return used <= limit && incoming <= limit - used;
}

inline bool safe_text(const char *s, size_t n, size_t limit) {
  if (!s || n > limit) return false;
  for (size_t i = 0; i < n; ++i) {
    if (static_cast<unsigned char>(s[i]) < 32 || s[i] == 127) return false;
  }
  return true;
}

inline bool domain_matches(const char *host, const char *domain) {
  const size_t n = strlen(host), m = strlen(domain);
  return m && n >= m && (n == m || host[n - m - 1] == '.') &&
         !strcmp(host + n - m, domain);
}

inline Site site_for(const char *host) {
  if (!strcmp(host, "zwhqbsd.whu.edu.cn")) return Site::School;
  if (!strcmp(host, "pay.whu.edu.cn")) return Site::Gateway;
  if (domain_matches(host, "alipay.com")) return Site::Alipay;
  if (domain_matches(host, "weixin.qq.com") ||
      domain_matches(host, "tenpay.com")) return Site::Wechat;
  return Site::Unknown;
}

struct Origin {
  Site site = Site::Unknown;
  bool secure = false;
  char host[254] = {};
  size_t authority_end = 0;

  bool same_origin(const Origin &other) const {
    return secure == other.secure && !strcmp(host, other.host);
  }
};

// Parse the exact authority that will be passed to ESP-TLS. No userinfo, IP
// literals, backslashes, encoded host characters or non-default ports.
inline bool parse(const char *url, size_t n, Origin &out) {
  if (!safe_text(url, n, kUrlLimit) || strpbrk(url, " \\#")) return false;
  out.secure = !strncmp(url, "https://", 8);
  if (!out.secure && strncmp(url, "http://", 7)) return false;
  const char *start = url + (out.secure ? 8 : 7);
  size_t host_len = strcspn(start, ":/?");
  if (!host_len || host_len >= sizeof(out.host)) return false;
  size_t label = 0;
  for (size_t i = 0; i < host_len; ++i) {
    char c = start[i];
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if (c == '.') {
      if (!label || start[i - 1] == '-') return false;
      label = 0;
    } else {
      if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            (c == '-' && label))) return false;
      if (++label > 63) return false;
    }
    out.host[i] = c;
  }
  if (!label || start[host_len - 1] == '-') return false;
  out.host[host_len] = '\0';
  const char *end = start + host_len;
  if (*end == ':') {
    const char *port = out.secure ? ":443" : ":80";
    if (strncmp(end, port, strlen(port))) return false;
    end += strlen(port);
    if (*end && *end != '/' && *end != '?') return false;
  }
  out.authority_end = static_cast<size_t>(end - url);
  out.site = site_for(out.host);
  return out.site != Site::Unknown &&
         (out.secure || out.site == Site::School || out.site == Site::Gateway);
}

inline bool valid_hop(const Origin &from, const Origin &to) {
  if (from.secure && !to.secure) return false;
  if (from.site == Site::Gateway) {
    return to.site == Site::Gateway || to.site == Site::Alipay ||
           to.site == Site::Wechat;
  }
  return (from.site == Site::Wechat || from.site == Site::Alipay) &&
         from.site == to.site;
}

// A redirected POST can only become a GET. Never resend an order body.
inline bool redirect_to_get(int status, bool post, bool authorized) {
  if (authorized) return false;
  return status == 301 || status == 302 || status == 303 ||
         (!post && (status == 307 || status == 308));
}

inline bool path_matches(const char *path, const char *cookie_path) {
  const size_t n = strlen(cookie_path);
  return n && cookie_path[0] == '/' && !strncmp(path, cookie_path, n) &&
         (cookie_path[n - 1] == '/' || !path[n] || path[n] == '/');
}

inline bool cookie_applies(const Origin &target, const char *source,
                           const char *domain, const char *path,
                           const char *cookie_path, bool secure) {
  if (secure && !target.secure) return false;
  // An omitted Domain is host-only. An explicit Domain must cover the
  // setter and recipient and cannot span providers or a public suffix.
  const bool matching = *domain
      ? site_for(domain) == target.site && domain_matches(source, domain) &&
            domain_matches(target.host, domain)
      : !strcmp(source, target.host);
  return matching && path_matches(path, cookie_path);
}

}  // namespace payment_transport
