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
  if (fails) { printf("%d FAILED\n", fails); return 1; }
  printf("all passed\n");
  return 0;
}
