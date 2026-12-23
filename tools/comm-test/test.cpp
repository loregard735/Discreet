#include "ConfigRecovery.h"
#include "FileSlices.h"
#include "Request.h"
#include "WifiReply.h"
#include <cstdio>
#include <cstring>
#include <string>

using namespace comm;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static bool parse(const std::string &s, Request &r) { return parseRequest(s.c_str(), s.size(), r); }

int main() {
  {
    Request r;
    CHECK(parse("GET /adjust?var=setpoint&val=1\n", r));
    CHECK(r.method == GET);
    CHECK(r.path == "/adjust");
    CHECK(r.arg("var") == "setpoint");
    CHECK(r.arg("val") == "1");
    CHECK(r.body == "");
    CHECK(!r.hasArg("abs"));
    CHECK(r.arg("abs") == "");
  }
  {
    Request r;
    CHECK(parse("POST /profile\n{\"name\":\"Pr\xc3\xa9\"}", r));
    CHECK(r.method == POST);
    CHECK(r.path == "/profile");
    CHECK(r.body == "{\"name\":\"Pr\xc3\xa9\"}");
    CHECK(r.args.empty());
  }
  {
    Request r;
    CHECK(parse("GET /x?n=a%20b+c&e=\n", r));
    CHECK(r.arg("n") == "a b c");
    CHECK(r.hasArg("e") && r.arg("e") == "");
  }
  {
    Request r;
    CHECK(!parse("PUT /x\n", r));
    CHECK(!parse("GET x\n", r));
    CHECK(!parse("", r));
    CHECK(!parse("GET\n", r));
  }
  {
    Request r;
    CHECK(parse("GET /getValues", r));
    CHECK(r.method == GET && r.path == "/getValues" && r.body == "");
  }
  {
    Request r;
    CHECK(parse("OPTIONS /x\n", r));
    CHECK(r.method == OPTIONS);
  }
  {
    Request r;
    CHECK(parse("GET /x?flag&a%26b=1%2&z=%41\r\nline1\nline2", r));
    CHECK(r.path == "/x");
    CHECK(r.hasArg("flag") && r.arg("flag") == "");
    CHECK(r.arg("a&b") == "1%2");
    CHECK(r.arg("z") == "A");
    CHECK(r.body == "line1\nline2");
  }
  {
    Request r;
    const char t[] = "POST /b\nab\0cd";
    CHECK(parseRequest(t, sizeof(t) - 1, r));
    CHECK(r.body.size() == 5);
  }
  {
    Response p;
    CHECK(p.status == 200 && p.type == "text/plain" && p.body.empty() && p.file.empty() && p.headers.empty());
  }
  {
    Request r;
    CHECK(parse("GET /wifi?on=1\n", r));
    CHECK(!r.viaBle);
    CHECK(wifiReply(r.viaBle, r.arg("on") == "1", true, 600).status == 403);
    CHECK(wifiReply(false, true, false, 600).status == 403);
    CHECK(wifiReply(false, false, true, 600).status == 403);
  }
  {
    CHECK(wifiReply(true, false, true, 600).status == 400);
    WifiReply w = wifiReply(true, true, false, 600);
    CHECK(w.status == 200 && w.offInS == -1);
    w = wifiReply(true, true, true, 600);
    CHECK(w.status == 200 && w.offInS == 600);
  }
  {
    Request r;
    std::string t = "POST /profile?x=1\n{\"a\":1}\nline2";
    CHECK(parseRequest(std::move(t), r));
    CHECK(r.method == POST && r.path == "/profile" && r.arg("x") == "1" && r.body == "{\"a\":1}\nline2");
    std::string g = "GET /getValues";
    CHECK(parseRequest(std::move(g), r) && r.path == "/getValues" && r.body.empty());
    std::string bad = "PUT /x\nbody";
    CHECK(!parseRequest(std::move(bad), r));
    std::string crlf = "GET /a?b=c\r\n";
    CHECK(parseRequest(std::move(crlf), r) && r.arg("b") == "c" && r.body.empty());
  }
  for (size_t size : {0, 1, 7, 8, 9, 16, 23}) {
    std::string file, sent;
    for (size_t i = 0; i < size; i++) file += (char)('a' + i % 26);
    uint8_t buf[8];
    size_t reads = 0, biggest = 0;
    bool ok = copySlices(
        size, buf, sizeof(buf),
        [&](size_t off, uint8_t *b, size_t want) {
          reads++;
          if (want > biggest) biggest = want;
          memcpy(b, file.data() + off, want);
          return want;
        },
        [&](const uint8_t *b, size_t n) { sent.append((const char *)b, n); return true; });
    CHECK(ok);
    CHECK(sent == file);
    CHECK(biggest <= sizeof(buf));
    CHECK(reads == (size + sizeof(buf) - 1) / sizeof(buf));
  }
  {
    uint8_t buf[8];
    size_t writes = 0;
    auto count = [&](const uint8_t *, size_t) { writes++; return true; };
    CHECK(!copySlices(20, buf, sizeof(buf), [](size_t, uint8_t *, size_t) { return (size_t)0; }, count));
    CHECK(writes == 0);
    CHECK(!copySlices(20, buf, sizeof(buf), [](size_t, uint8_t *, size_t want) { return want + 1; }, count));
    size_t calls = 0;
    CHECK(!copySlices(20, buf, sizeof(buf), [](size_t, uint8_t *, size_t want) { return want; },
                      [&](const uint8_t *, size_t) { return ++calls < 2; }));
    CHECK(calls == 2);
    std::string got;
    CHECK(copySlices(10, buf, sizeof(buf), [](size_t off, uint8_t *b, size_t want) {
            size_t n = want > 3 ? 3 : want;
            for (size_t i = 0; i < n; i++) b[i] = (uint8_t)('0' + off + i);
            return n;
          }, [&](const uint8_t *b, size_t n) { got.append((const char *)b, n); return true; }));
    CHECK(got == "0123456789");
  }
  {
    using namespace cfgfile;
    CHECK(readFrom(true, true) == MAIN && readFrom(true, false) == MAIN);
    CHECK(readFrom(false, true) == TMP && readFrom(false, false) == NONE);
    BootPlan p = bootPlan(MAIN_PARSES, true, false);
    CHECK(p.read == MAIN && p.removeTmp && !p.restoreTmp);
    p = bootPlan(MAIN_PARSES, false, false);
    CHECK(p.read == MAIN && !p.removeTmp && !p.restoreTmp);
    p = bootPlan(MAIN_MISSING, true, true);
    CHECK(p.read == TMP && p.restoreTmp && !p.removeTmp);
    p = bootPlan(MAIN_MISSING, true, false);
    CHECK(p.read == TMP && !p.restoreTmp && !p.removeTmp);
    p = bootPlan(MAIN_MISSING, false, false);
    CHECK(p.read == NONE && !p.restoreTmp && !p.removeTmp);
    p = bootPlan(MAIN_DAMAGED, true, true);
    CHECK(p.read == TMP && p.restoreTmp && p.keepBadMain && !p.removeTmp);
    p = bootPlan(MAIN_DAMAGED, true, false);
    CHECK(p.read == MAIN && !p.restoreTmp && !p.keepBadMain && !p.removeTmp);
    p = bootPlan(MAIN_TOO_BIG, true, true);
    CHECK(p.read == TMP && !p.restoreTmp && !p.keepBadMain && !p.removeTmp);
    p = bootPlan(MAIN_TOO_BIG, true, false);
    CHECK(p.read == NONE && !p.restoreTmp && !p.keepBadMain && !p.removeTmp);
    p = bootPlan(MAIN_DAMAGED, false, false);
    CHECK(p.read == MAIN && !p.keepBadMain);
    p = bootPlan(MAIN_PARSES, true, true);
    CHECK(p.read == MAIN && p.removeTmp && !p.keepBadMain);
    CHECK(!bootPlan(MAIN_MISSING, true, true).keepBadMain);
  }
  {
    using namespace cfgfile;
    CHECK(fileState(true, false, false) == PRESENT);
    CHECK(fileState(false, true, true) == MISSING);
    CHECK(fileState(false, true, false) == SD_UNSURE);
    CHECK(fileState(false, false, true) == SD_UNSURE);
    CHECK(fileState(false, false, false) == SD_UNSURE);

    CHECK(checkSsid(PRESENT, true, true, true, false) == SSID_OK);
    CHECK(checkSsid(PRESENT, true, true, false, true) == SSID_OK);
    CHECK(checkSsid(PRESENT, true, true, true, true) == SSID_EMPTY);
    CHECK(checkSsid(PRESENT, false, false, true, true) == SSID_OK);
    CHECK(checkSsid(MISSING, false, false, true, false) == SSID_OK);
    CHECK(checkSsid(MISSING, false, false, false, true) == SSID_OK);
    CHECK(checkSsid(MISSING, false, true, true, false) == SSID_OK);
    CHECK(checkSsid(MISSING, false, true, false, true) == SSID_WOULD_BE_LOST);
    CHECK(checkSsid(MISSING, false, true, true, true) == SSID_WOULD_BE_LOST);
  }
  if (fails) { printf("%d FAILED\n", fails); return 1; }
  printf("all passed\n");
  return 0;
}
