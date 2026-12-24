#include "web.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "scanner.h"
#include "text.h"

namespace sniper {

static const char* UA =
    "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/130.0 Safari/537.36";

static bool redirect(int status) {
  return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

Reply Web::request(std::string method, std::string url, std::string body, const std::vector<Header>& headers,
                   int timeout, bool follow, const std::function<bool(const Reply&)>& want_body,
                   const DataFn& sink) {
  Reply reply;
  for (int hop = 0; hop < 6; hop++) {
    HttpRequest req;
    req.method = method;
    req.url = url;
    req.body = body;
    req.timeout_s = timeout;
    req.headers.push_back({"User-Agent", UA});
    for (const auto& h : headers) req.headers.push_back(h);
    std::string cookie = cookies_ ? cookie_header() : "";
    if (!cookie.empty()) req.headers.push_back({"Cookie", cookie});

    reply = Reply();
    reply.url = url;
    bool hopping = false;
    auto on_head = [&](const HttpHead& head) {
      reply.status = head.status;
      for (const auto& h : head.headers) {
        std::string name = lower(h.name);
        if (name == "location") reply.location = trim(h.value);
        if (name == "set-cookie" && cookies_) store_cookie(h.value);
      }
      hopping = follow && redirect(head.status) && !reply.location.empty();
      return hopping || !want_body || want_body(reply);
    };
    auto on_data = [&](const char* d, size_t n) { return hopping || !sink || sink(d, n); };
    std::string error;
    if (!p_.http(req, on_head, on_data, error)) {
      reply.error = error.empty() ? "connection failed" : error;
      return reply;
    }
    reply.ok = true;
    if (!hopping) return reply;
    url = url_join(url, reply.location);
    if (reply.status == 303 || ((reply.status == 301 || reply.status == 302) && method == "POST")) {
      method = "GET";
      body.clear();
    }
  }
  reply.ok = false;
  reply.error = "too many redirects";
  return reply;
}

Reply Web::scan(const std::string& url, Scanner& page, int timeout) {
  return request("GET", url, "", {}, timeout, true, nullptr, [&](const char* d, size_t n) {
    page.feed(d, n);
    return !page.done();
  });
}

Reply Web::text(const std::string& method, const std::string& url, const std::string& body,
                const std::vector<Header>& headers, std::string& out, size_t limit, int timeout) {
  out.clear();
  return request(method, url, body, headers, timeout, true, nullptr, [&](const char* d, size_t n) {
    size_t room = limit > out.size() ? limit - out.size() : 0;
    out.append(d, n < room ? n : room);
    return out.size() < limit;
  });
}

static double http_date(const std::string& s) {
  static const char* months = "janfebmaraprmayjunjulaugsepoctnovdec";
  int day = 0, month = -1, year = 0, hh = 0, mm = 0, ss = 0;
  std::string tok;
  auto take = [&] {
    if (tok.empty()) return;
    if (tok.find(':') != std::string::npos) {
      std::sscanf(tok.c_str(), "%d:%d:%d", &hh, &mm, &ss);
    } else if (std::isdigit((unsigned char)tok[0])) {
      int v = std::atoi(tok.c_str());
      if (tok.size() == 4) {
        year = v;
      } else {
        day = v;
      }
    } else if (tok.size() >= 3 && month < 0) {
      const char* m = std::strstr(months, lower(tok.substr(0, 3)).c_str());
      if (m && (m - months) % 3 == 0) month = (int)(m - months) / 3;
    }
    tok.clear();
  };
  for (char c : s) {
    if (std::isalnum((unsigned char)c) || c == ':') {
      tok += c;
    } else {
      take();
    }
  }
  take();
  if (!day || month < 0 || !year) return 0;
  int y = month < 2 ? year - 1 : year;
  int era = y / 400, yoe = y - era * 400, mp = (month + 10) % 12;
  int doy = (153 * mp + 2) / 5 + day - 1;
  long days = era * 146097L + yoe * 365L + yoe / 4 - yoe / 100 + doy - 719468;
  return days * 86400.0 + hh * 3600 + mm * 60 + ss;
}

void Web::store_cookie(const std::string& header) {
  size_t semi = header.find(';');
  std::string pair = header.substr(0, semi);
  size_t eq = pair.find('=');
  if (eq == std::string::npos) return;
  std::string name = trim(pair.substr(0, eq)), value = trim(pair.substr(eq + 1));
  if (name.empty()) return;
  bool expired = value.empty();
  std::string attrs = lower(semi == std::string::npos ? "" : header.substr(semi));
  size_t age = attrs.find("max-age=");
  if (age != std::string::npos && std::atol(attrs.c_str() + age + 8) <= 0) expired = true;
  size_t exp = attrs.find("expires=");
  if (exp != std::string::npos) {
    time_t now = (time_t)p_.now();
    struct tm tm {};
    gmtime_r(&now, &tm);
    for (size_t i = exp + 8; i + 4 <= attrs.size() && attrs[i] != ';'; i++) {
      if (isdigit((unsigned char)attrs[i]) && i + 4 <= attrs.size() && isdigit((unsigned char)attrs[i + 1]) &&
          isdigit((unsigned char)attrs[i + 2]) && isdigit((unsigned char)attrs[i + 3])) {
        if (std::atoi(attrs.substr(i, 4).c_str()) < tm.tm_year + 1900) expired = true;
        break;
      }
    }
  }
  if (expired) {
    jar_.erase(name);
    expires_.erase(name);
  } else {
    jar_[name] = value;
    if (exp != std::string::npos) {
      size_t end = attrs.find(';', exp);
      double t = http_date(attrs.substr(exp + 8, end == std::string::npos ? std::string::npos : end - exp - 8));
      if (t > 0) expires_[name] = t;
    }
  }
}

void Web::set_cookies(const std::string& header) {
  size_t start = 0;
  while (start < header.size()) {
    size_t semi = header.find(';', start);
    std::string pair = header.substr(start, semi == std::string::npos ? std::string::npos : semi - start);
    size_t eq = pair.find('=');
    if (eq != std::string::npos) {
      std::string name = trim(pair.substr(0, eq)), value = trim(pair.substr(eq + 1));
      if (!name.empty() && !value.empty()) jar_[name] = value;
    }
    if (semi == std::string::npos) break;
    start = semi + 1;
  }
}

std::string Web::cookie(const std::string& name) const {
  auto it = jar_.find(name);
  return it == jar_.end() ? "" : it->second;
}

double Web::expires(const std::string& name) const {
  auto it = expires_.find(name);
  return it == expires_.end() ? 0 : it->second;
}

std::string Web::cookie_header() const {
  std::string out;
  for (const auto& c : jar_) {
    if (!out.empty()) out += "; ";
    out += c.first + "=" + c.second;
  }
  return out;
}

}
