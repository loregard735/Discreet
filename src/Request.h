#pragma once
#include <cstddef>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace comm {

enum Method { GET, POST, OPTIONS };

struct Request {
  Method method = GET;
  std::string path;
  std::vector<std::pair<std::string, std::string>> args;
  std::string body;
  bool viaBle = false;

  bool hasArg(const char *name) const {
    for (auto &a : args) if (a.first == name) return true;
    return false;
  }
  std::string arg(const char *name) const {
    for (auto &a : args) if (a.first == name) return a.second;
    return "";
  }
};

struct Response {
  int status = 200;
  std::string type = "text/plain";
  std::string body;
  std::string file;
  std::vector<std::pair<std::string, std::string>> headers;
};

inline int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

inline std::string urlDecode(const char *s, size_t n) {
  std::string out;
  for (size_t i = 0; i < n; i++) {
    if (s[i] == '+') out += ' ';
    else if (s[i] == '%' && i + 2 < n && hexVal(s[i + 1]) >= 0 && hexVal(s[i + 2]) >= 0) {
      out += (char)(hexVal(s[i + 1]) * 16 + hexVal(s[i + 2]));
      i += 2;
    } else out += s[i];
  }
  return out;
}

inline bool parseRequest(const char *text, size_t n, Request &out) {
  if (!text) return false;
  const char *nl = (const char *)memchr(text, '\n', n);
  size_t lineLen = nl ? (size_t)(nl - text) : n;
  if (lineLen && text[lineLen - 1] == '\r') lineLen--;
  const char *sp = (const char *)memchr(text, ' ', lineLen);
  if (!sp) return false;
  size_t mLen = (size_t)(sp - text);
  Method m;
  if (mLen == 3 && !memcmp(text, "GET", 3)) m = GET;
  else if (mLen == 4 && !memcmp(text, "POST", 4)) m = POST;
  else if (mLen == 7 && !memcmp(text, "OPTIONS", 7)) m = OPTIONS;
  else return false;

  const char *target = sp + 1;
  size_t tLen = lineLen - mLen - 1;
  if (tLen == 0 || target[0] != '/') return false;
  const char *q = (const char *)memchr(target, '?', tLen);
  size_t pathLen = q ? (size_t)(q - target) : tLen;

  Request r;
  r.method = m;
  r.path.assign(target, pathLen);
  if (q) {
    const char *p = q + 1, *end = target + tLen;
    while (p < end) {
      const char *amp = (const char *)memchr(p, '&', (size_t)(end - p));
      const char *segEnd = amp ? amp : end;
      if (segEnd > p) {
        const char *eq = (const char *)memchr(p, '=', (size_t)(segEnd - p));
        if (eq) r.args.emplace_back(urlDecode(p, (size_t)(eq - p)), urlDecode(eq + 1, (size_t)(segEnd - eq - 1)));
        else r.args.emplace_back(urlDecode(p, (size_t)(segEnd - p)), "");
      }
      p = segEnd + 1;
    }
  }
  if (nl) r.body.assign(nl + 1, n - (size_t)(nl - text) - 1);
  out = std::move(r);
  return true;
}

// Moves the body out of text instead of copying it: a large request is never held twice.
inline bool parseRequest(std::string &&text, Request &out) {
  size_t nl = text.find('\n');
  if (!parseRequest(text.data(), nl == std::string::npos ? text.size() : nl + 1, out)) return false;
  if (nl == std::string::npos) return true;
  text.erase(0, nl + 1);
  out.body = std::move(text);
  return true;
}

}  // namespace comm
