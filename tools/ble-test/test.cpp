#include "BleBonds.h"
#include "BlePolicy.h"
#include "BleProtocol.h"
#include "PhonePeers.h"
#include "Request.h"
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace bleproto;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static std::vector<uint8_t> frame(uint16_t id, uint16_t idx, bool last, const std::string &p) {
  uint8_t h[4];
  writeHeader(h, FrameHeader{id, idx, last});
  std::vector<uint8_t> v(h, h + 4);
  v.insert(v.end(), p.begin(), p.end());
  return v;
}
static Reassembler::Result add(Reassembler &r, const std::vector<uint8_t> &f, uint32_t t = 0) {
  return r.add(f.data(), f.size(), t);
}

struct Out { std::vector<std::vector<uint8_t>> frames; bool err = false; };
static void drain(Chunker &c, Out &o) {
  uint8_t buf[512];
  while (c.ready()) {
    size_t n = c.next(buf, sizeof buf);
    if (!n) break;
    o.frames.emplace_back(buf, buf + n);
  }
  if (c.error()) o.err = true;
}

static int16_t i16(const uint8_t *p) { return (int16_t)(p[0] | p[1] << 8); }
static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

int main() {
  {
    uint8_t h[4];
    writeHeader(h, FrameHeader{0xABCD, 0x1234, true});
    CHECK(h[0] == 0xCD && h[1] == 0xAB && h[2] == 0x34 && h[3] == (0x12 | 0x80));
    FrameHeader f{};
    CHECK(readHeader(h, 4, f));
    CHECK(f.id == 0xABCD && f.index == 0x1234 && f.last);
    writeHeader(h, FrameHeader{1, 0, false});
    CHECK(readHeader(h, 4, f) && !f.last && f.index == 0);
    CHECK(!readHeader(h, 3, f));
  }
  {
    Reassembler r;
    CHECK(add(r, frame(7, 0, true, "GET /status?a=b\n")) == Reassembler::DONE);
    CHECK(r.id() == 7);
    comm::Request q;
    CHECK(comm::parseRequest(r.text().data(), r.text().size(), q));
    CHECK(q.path == "/status" && q.arg("a") == "b");
  }
  {
    Reassembler r;
    CHECK(add(r, frame(9, 0, false, "POST /profile\n{\"na")) == Reassembler::MORE);
    CHECK(add(r, frame(9, 1, false, "me\":\"Pr\xc3")) == Reassembler::MORE);
    CHECK(add(r, frame(9, 2, true, "\xa9\"}")) == Reassembler::DONE);
    comm::Request q;
    CHECK(comm::parseRequest(r.text().data(), r.text().size(), q));
    CHECK(q.method == comm::POST && q.body == "{\"name\":\"Pr\xc3\xa9\"}");
    CHECK(add(r, frame(10, 0, true, "GET /x\n")) == Reassembler::DONE);
    CHECK(r.text() == "GET /x\n" && r.id() == 10 && !r.failed());
  }
  {
    Reassembler r;
    CHECK(add(r, frame(3, 0, false, "GET /a")) == Reassembler::MORE);
    CHECK(add(r, frame(3, 2, true, "x")) == Reassembler::ERROR);
    CHECK(r.failed() && r.failedId() == 3);
    CHECK(add(r, frame(3, 1, true, "x")) == Reassembler::ERROR);
    CHECK(add(r, frame(4, 1, false, "x")) == Reassembler::ERROR);
    CHECK(r.failed() && r.failedId() == 4);
    CHECK(add(r, frame(5, 0, true, "GET /ok\n")) == Reassembler::DONE);
    CHECK(!r.failed());
  }
  {
    Reassembler r;
    CHECK(add(r, frame(1, 0, false, "GET /old")) == Reassembler::MORE);
    CHECK(add(r, frame(2, 0, false, "GET /new")) == Reassembler::MORE);
    CHECK(r.failed() && r.failedId() == 1);
    CHECK(add(r, frame(2, 1, true, "\n")) == Reassembler::DONE);
    CHECK(r.text() == "GET /new\n" && !r.failed());
    CHECK(add(r, frame(8, 0, false, "GET /old")) == Reassembler::MORE);
    CHECK(add(r, frame(9, 1, true, "x")) == Reassembler::ERROR);
    CHECK(r.failedId() == 8);
    CHECK(add(r, frame(8, 1, true, "\n")) == Reassembler::ERROR);
  }
  {
    Reassembler r;
    int failures = 0;
    for (uint16_t i = 0; i < 50; i++) {
      if (i == 3) continue;
      add(r, frame(6, i, i == 49, "p"));
      if (r.failed()) { failures++; CHECK(r.failedId() == 6); }
    }
    CHECK(failures == 1);
    CHECK(add(r, frame(6, 0, false, "GET /a")) == Reassembler::MORE);
    CHECK(add(r, frame(6, 1, true, "\n")) == Reassembler::DONE && !r.failed());
    CHECK(add(r, frame(6, 5, true, "x")) == Reassembler::ERROR && r.failed() && r.failedId() == 6);
    CHECK(add(r, frame(7, 5, true, "x")) == Reassembler::ERROR && r.failed() && r.failedId() == 7);
  }
  {
    Reassembler r;
    CHECK(add(r, frame(4, 0, false, "POST /p\n")) == Reassembler::MORE);
    r.abandon(4);
    CHECK(add(r, frame(4, 1, false, "x")) == Reassembler::ERROR && !r.failed());
    CHECK(add(r, frame(4, 2, true, "x")) == Reassembler::ERROR && !r.failed());
    CHECK(add(r, frame(4, 0, true, "GET /b\n")) == Reassembler::DONE && !r.failed());
    std::string t = r.take();
    CHECK(t == "GET /b\n" && r.text().empty());
    CHECK(add(r, frame(5, 0, true, "GET /c\n")) == Reassembler::DONE && r.text() == "GET /c\n");
  }
  {
    Reassembler r;
    CHECK(add(r, frame(1, 0, false, "GET /a"), 1000) == Reassembler::MORE);
    CHECK(add(r, frame(1, 1, false, "b"), 5999) == Reassembler::MORE);
    CHECK(!r.poll(10998));
    CHECK(r.poll(10999) && r.failed() && r.failedId() == 1);
    CHECK(!r.poll(20000));
    CHECK(add(r, frame(1, 2, true, "c"), 11000) == Reassembler::ERROR);
    CHECK(add(r, frame(1, 0, false, "GET /a"), 20000) == Reassembler::MORE);
    CHECK(add(r, frame(1, 1, true, "b"), 25001) == Reassembler::ERROR);
    CHECK(r.failedId() == 1);
    CHECK(add(r, frame(2, 0, false, "x"), 0xFFFFFFF0u) == Reassembler::MORE);
    CHECK(add(r, frame(2, 1, true, "y"), 0x10u) == Reassembler::DONE);
  }
  {
    Reassembler r;
    std::string big(240, 'a');
    Reassembler::Result res = Reassembler::MORE;
    unsigned i = 0;
    for (; i < 204; i++) res = add(r, frame(1, (uint16_t)i, false, big));
    CHECK(res == Reassembler::MORE);
    CHECK(r.text().size() == 204 * 240);
    CHECK(add(r, frame(1, 204, false, std::string(49152 - 204 * 240, 'b'))) == Reassembler::MORE);
    CHECK(r.text().size() == 49152);
    CHECK(add(r, frame(1, 205, true, "c")) == Reassembler::ERROR);
    CHECK(r.failed() && r.failedId() == 1 && r.text().empty());
    CHECK(add(r, frame(1, 206, true, "d")) == Reassembler::ERROR && !r.failed());
    Reassembler one;
    CHECK(add(one, frame(2, 0, true, std::string(kMaxRequest + 1, 'z'))) == Reassembler::ERROR);
    CHECK(one.failed() && one.failedId() == 2 && one.text().empty());
    Reassembler exact;
    CHECK(add(exact, frame(3, 0, true, std::string(kMaxRequest, 'z'))) == Reassembler::DONE);
    CHECK(exact.text().size() == kMaxRequest);
  }
  {
    Reassembler r;
    const uint8_t shortFrame[3] = {1, 0, 0};
    CHECK(add(r, frame(7, 0, false, "GET /a"), 100) == Reassembler::MORE);
    CHECK(r.add(shortFrame, sizeof shortFrame, 101) == Reassembler::ERROR);
    CHECK(r.failed() && r.failedId() == 7 && r.text().empty());
    CHECK(add(r, frame(7, 1, true, "b"), 102) == Reassembler::ERROR && !r.failed());
    CHECK(r.add(nullptr, 0, 103) == Reassembler::ERROR && !r.failed());
    CHECK(add(r, frame(8, 0, true, "GET /b"), 104) == Reassembler::DONE);
  }
  {
    std::string body(1000, 'x');
    std::string head = responseHead(200, "application/json");
    CHECK(head == "200 application/json\n\n");
    CHECK(responseHead(404, "text/plain", {}) == "404 text/plain\n\n");
    CHECK(responseHead(200, "text/plain", {{"X-Log-Next", "42"}}) == "200 text/plain\nX-Log-Next: 42\n\n");
    CHECK(responseHead(200, "application/json",
                       {{"Access-Control-Allow-Origin", "*"}, {"access-control-allow-methods", "GET"},
                        {"Cache-Control", "no-store"}, {"X-Log-Boot", "7"}}) ==
          "200 application/json\nCache-Control: no-store\nX-Log-Boot: 7\n\n");
    CHECK(responseHead(200, "text/plain", {{"X-A\n", "1\r\n2"}, {"", "x"}}) == "200 text/plain\nX-A: 12\n\n");
    std::string all = head + body;
    Chunker c(5, 240);
    Out o;
    c.feed(all.data(), all.size());
    drain(c, o);
    c.feed("", 0, true);
    drain(c, o);
    CHECK(!o.err);
    CHECK(o.frames.size() == 5);
    size_t total = 0;
    for (size_t i = 0; i < o.frames.size(); i++) {
      FrameHeader h{};
      CHECK(readHeader(o.frames[i].data(), o.frames[i].size(), h));
      CHECK(h.id == 5 && h.index == i && h.last == (i + 1 == o.frames.size()));
      if (i + 1 < o.frames.size()) CHECK(o.frames[i].size() == 244);
      total += o.frames[i].size() - 4;
    }
    CHECK(total == all.size());
    Reassembler r;
    Reassembler::Result res = Reassembler::MORE;
    for (auto &f : o.frames) res = add(r, f);
    CHECK(res == Reassembler::DONE && r.text() == all);
  }
  {
    Chunker c(6, 4);
    Out o;
    c.feed("abcdefgh", 8);
    drain(c, o);
    CHECK(o.frames.size() == 1);
    c.feed("ij", 2);
    drain(c, o);
    CHECK(o.frames.size() == 2);
    c.feed("", 0, true);
    drain(c, o);
    CHECK(o.frames.size() == 3);
    FrameHeader h{};
    readHeader(o.frames[1].data(), 4, h);
    CHECK(!h.last);
    readHeader(o.frames[2].data(), 4, h);
    CHECK(h.last && h.index == 2 && o.frames[2].size() == 6);
  }
  {
    Chunker c(6, 4);
    Out o;
    c.feed("abcdefgh", 8);
    c.feed("", 0, true);
    drain(c, o);
    CHECK(o.frames.size() == 2);
    FrameHeader h{};
    readHeader(o.frames[1].data(), 8, h);
    CHECK(h.last && o.frames[1].size() == 8);
  }
  {
    Chunker c(6, 4);
    Out o;
    c.feed("", 0, true);
    drain(c, o);
    CHECK(o.frames.size() == 1 && o.frames[0].size() == 4);
    FrameHeader h{};
    readHeader(o.frames[0].data(), 4, h);
    CHECK(h.last && h.index == 0);
  }
  {
    Chunker c(1, 1);
    Out o;
    std::string s(32768, 'z');
    c.feed(s.data(), s.size());
    c.feed("", 0, true);
    drain(c, o);
    CHECK(!o.err && o.frames.size() == 32768);
    FrameHeader h{};
    readHeader(o.frames.back().data(), 5, h);
    CHECK(h.index == 0x7FFF && h.last);
  }
  {
    Chunker c(1, 1);
    Out o;
    std::string s(32769, 'z');
    c.feed(s.data(), s.size());
    c.feed("", 0, true);
    drain(c, o);
    CHECK(o.err && o.frames.size() <= 32768);
    uint8_t b[16];
    CHECK(!c.ready() && c.next(b, sizeof b) == 0);
  }
  {
    Chunker c(9, 4);
    uint8_t b[16];
    CHECK(!c.ready() && c.next(b, sizeof b) == 0 && !c.error() && !c.done());
    c.feed("abcd", 4);
    CHECK(!c.ready() && c.next(b, sizeof b) == 0 && !c.error());
    c.feed("e", 1, true);
    CHECK(c.ready() && c.next(b, sizeof b) == 8 && !c.done());
    CHECK(c.ready() && c.next(b, sizeof b) == 5 && c.done());
    CHECK(!c.ready() && c.next(b, sizeof b) == 0 && !c.error());
    FrameHeader h{};
    CHECK(readHeader(b, 5, h) && h.index == 1 && h.last);
  }
  {
    Chunker c(1, 10);
    uint8_t b[8];
    c.feed("0123456789a", 11);
    CHECK(c.ready() && c.next(b, sizeof b) == 0 && c.error() && !c.ready());
  }

  {
    Live l;
    uint8_t o[24];
    CHECK(encodeLive(l, o) == 24);
    CHECK(o[0] == 1 && o[1] == 0);
    CHECK(i16(o + 4) == 0 && u16(o + 8) == 0 && u16(o + 10) == 0xFFFF);
    CHECK((int8_t)o[18] == -1 && o[21] == 255 && u16(o + 22) == 0xFFFF);
  }
  {
    Live l;
    uint8_t o[24];
    l.tempC = 0.25f; l.targetTempC = -0.25f; l.weightG = 0.75f;
    l.pressureBar = 0.125f; l.targetPressureBar = 0.375f; l.manualBar = 0.25f;
    encodeLive(l, o);
    CHECK(i16(o + 4) == 3 && i16(o + 6) == -3 && i16(o + 12) == 8);
    CHECK(u16(o + 8) == 13 && u16(o + 10) == 38 && o[20] == 3);
    l.tempC = 1.25f; l.targetTempC = -1.25f; l.weightG = -0.25f;
    encodeLive(l, o);
    CHECK(i16(o + 4) == 13 && i16(o + 6) == -13 && i16(o + 12) == -3);
    l.tempC = 3276.7f; l.targetTempC = -3276.7f;
    encodeLive(l, o);
    CHECK(i16(o + 4) == 32767 && i16(o + 6) == -32767);
  }
  {
    Live l;
    l.extracting = true; l.pumpRunning = false; l.steam = true; l.manual = false;
    l.scaleWeightValid = true; l.profileActive = false; l.replayArmed = true; l.wifiConnected = true;
    l.changeCounter = 0x1234;
    l.tempC = 93.46f;
    l.targetTempC = -5.0f;
    l.pressureBar = 8.994f;
    l.targetPressureBar = 9.0f;
    l.weightG = -12.34f;
    l.extractionMs = 0x01020304u;
    l.phase = 3;
    l.pumpPower = 55;
    l.manualBar = 6.5f;
    l.scaleBattery = 87;
    l.wifiSecondsLeft = 599;
    uint8_t o[24];
    encodeLive(l, o);
    CHECK(o[0] == 1);
    CHECK(o[1] == (0x01 | 0x04 | 0x10 | 0x40 | 0x80));
    CHECK(o[2] == 0x34 && o[3] == 0x12);
    CHECK(i16(o + 4) == 935);
    CHECK(i16(o + 6) == -50);
    CHECK(u16(o + 8) == 899);
    CHECK(u16(o + 10) == 900);
    CHECK(i16(o + 12) == -123);
    CHECK(o[14] == 4 && o[15] == 3 && o[16] == 2 && o[17] == 1);
    CHECK(o[18] == 3 && o[19] == 55 && o[20] == 65 && o[21] == 87);
    CHECK(u16(o + 22) == 599);
  }
  {
    Live l;
    l.pressureBar = -1.0f;
    l.weightG = 5000.0f;
    l.tempC = 9999.0f;
    l.targetTempC = -9999.0f;
    l.targetPressureBar = 9999.0f;
    l.pumpPower = 250;
    l.manualBar = 99.0f;
    l.scaleBattery = 300;
    l.wifiSecondsLeft = 1000000;
    l.phase = 500;
    uint8_t o[24];
    encodeLive(l, o);
    CHECK(u16(o + 8) == 0);
    CHECK(i16(o + 12) == 32767);
    CHECK(i16(o + 4) == 32767 && i16(o + 6) == -32767);
    CHECK(u16(o + 10) == 0xFFFE);
    CHECK(o[19] == 100 && o[20] == 255);
    CHECK(o[21] == 254);
    CHECK(u16(o + 22) == 0xFFFE);
    CHECK((int8_t)o[18] == 127);
    l.weightG = -5000.0f;
    l.phase = -9;
    encodeLive(l, o);
    CHECK(i16(o + 12) == -32768 && (int8_t)o[18] == -1);
  }
  {
    Live l;
    float nan = std::nanf("");
    l.tempC = nan; l.targetTempC = nan; l.pressureBar = nan; l.weightG = nan; l.manualBar = nan;
    l.targetPressureBar = nan;
    uint8_t o[24];
    encodeLive(l, o);
    CHECK(u16(o + 4) == 0x8000 && u16(o + 6) == 0x8000 && kTempInvalid == 0x8000);
    CHECK(u16(o + 8) == 0 && i16(o + 12) == 0 && o[20] == 0);
    CHECK(u16(o + 10) == 0xFFFF);
    l.targetPressureBar = -1.0f;
    encodeLive(l, o);
    CHECK(u16(o + 10) == 0xFFFF);
    l.targetPressureBar = 0.0f;
    encodeLive(l, o);
    CHECK(u16(o + 10) == 0);
  }

  CHECK(pairingAllowed(0, 600000));
  CHECK(pairingAllowed(599999, 600000));
  CHECK(!pairingAllowed(600000, 600000));
  CHECK(!pairingAllowed(0, 0));
  CHECK(keepLink(true, false, false));
  CHECK(keepLink(true, true, true));
  CHECK(!keepLink(false, false, false));
  CHECK(!keepLink(false, true, false));
  CHECK(!keepLink(false, false, true));
  CHECK(keepLink(false, true, true));

  {
    using blebonds::bondToDelete;
    const uint8_t peers[3][6] = {{1, 1, 1, 1, 1, 1}, {2, 2, 2, 2, 2, 2}, {3, 3, 3, 3, 3, 3}};
    const uint8_t other[6] = {9, 9, 9, 9, 9, 9};
    CHECK(bondToDelete(peers, 3, nullptr, nullptr) == 0);
    CHECK(bondToDelete(peers, 3, other, other) == 0);
    CHECK(bondToDelete(peers, 3, peers[0], nullptr) == 1);
    CHECK(bondToDelete(peers, 3, peers[0], peers[1]) == 2);
    CHECK(bondToDelete(peers, 3, peers[1], peers[0]) == 2);
    CHECK(bondToDelete(peers, 2, peers[0], peers[1]) == -1);
    CHECK(bondToDelete(peers, 1, peers[0], nullptr) == -1);
    CHECK(bondToDelete(peers, 0, nullptr, nullptr) == -1);
  }

  {
    using namespace blepolicy;
    PairingWindow w(600000);
    CHECK(!w.open(0));
    CHECK(!w.open(700000));
    w.start(60000);
    CHECK(!w.open(0));
    CHECK(!w.open(59999));
    CHECK(w.open(60000));
    CHECK(w.open(659999));
    CHECK(!w.open(660000));
    CHECK(!w.open(60000));
    CHECK(!w.open(60000u + 0x80000000u));
    CHECK(!w.open(5));
    CHECK(!w.open(59999));
    w.start(700000);
    CHECK(!w.open(700000));
    PairingWindow retried(600000);
    retried.start(60000);
    retried.start(500000);
    CHECK(!retried.open(499999) && retried.open(1099999) && !retried.open(1100000));
    PairingWindow late(600000);
    late.start(0xFFFFF000u);
    CHECK(late.open(0xFFFFF000u));
    CHECK(late.open(1000));
    CHECK(!late.open(0xFFFFF000u + 600000u));
    CHECK(!late.open(0xFFFFF000u));
    PairingWindow none(0);
    none.start(0);
    CHECK(!none.open(0));
    PairingWindow expiredUnseen(600000);
    expiredUnseen.start(1000);
    expiredUnseen.start(700000);
    CHECK(!expiredUnseen.open(700001));

    CHECK(clampBluetoothOnlyAfterS(0) == 0);
    CHECK(clampBluetoothOnlyAfterS(-5) == 0);
    CHECK(clampBluetoothOnlyAfterS(1) == 60);
    CHECK(clampBluetoothOnlyAfterS(59) == 60);
    CHECK(clampBluetoothOnlyAfterS(60) == 60);
    CHECK(clampBluetoothOnlyAfterS(900) == 900);
    CHECK(clampBluetoothOnlyAfterS(kMaxSwitchSecondsBeforeMillisWrap + 1) == kMaxSwitchSecondsBeforeMillisWrap);
    CHECK((uint64_t)kMaxSwitchSecondsBeforeMillisWrap * 1000 < 0x80000000u);
    CHECK(scaleSearchStartMs(0, 600000) == 600000);
    CHECK(scaleSearchStartMs(60, 600000) == 60000);
    CHECK(scaleSearchStartMs(600, 600000) == 600000);
    CHECK(scaleSearchStartMs(900, 600000) == 600000);
    CHECK(scaleSearchStartMs(kMaxSwitchSecondsBeforeMillisWrap, 600000) == 600000);

    CHECK(linkVerdict(true, false, false, 29999) == Link::KEEP);
    CHECK(linkVerdict(true, false, false, 30000) == Link::DROP_UNENCRYPTED);
    CHECK(linkVerdict(true, true, false, 0) == Link::KEEP);
    CHECK(linkVerdict(false, true, true, 0) == Link::KEEP);
    CHECK(linkVerdict(false, false, false, 0) == Link::KEEP);
    CHECK(linkVerdict(false, false, false, 29999) == Link::KEEP);
    CHECK(linkVerdict(false, false, false, 30000) == Link::DROP_UNENCRYPTED);
    CHECK(linkVerdict(false, false, true, 30000) == Link::DROP_UNENCRYPTED);
    CHECK(linkVerdict(false, true, false, 0) == Link::DROP_UNBONDED);

    CHECK(!acceptsRequests(true, false, false));
    CHECK(acceptsRequests(true, true, false));
    CHECK(!acceptsRequests(false, true, false));
    CHECK(acceptsRequests(false, true, true));
    CHECK(!acceptsRequests(false, false, true));

    CHECK(livePeriodMs(false) == 200);
    CHECK(livePeriodMs(true) == 50);
    CHECK(!liveDue(199, 0, false));
    CHECK(liveDue(200, 0, false));
    CHECK(!liveDue(49, 0, true));
    CHECK(liveDue(50, 0, true));
    CHECK(liveDue(10, 0xFFFFFFD0u, true));
    CHECK(!liveDue(10, 0xFFFFFFD0u, false));

    auto refuseOne = [](bool phone, bool refused, bool windowOpen, bool key) {
      StoreLink l{phone, refused};
      return refuseStore(&l, 1, windowOpen, key);
    };
    CHECK(!refuseOne(false, true, false, true));
    CHECK(!refuseOne(true, false, true, true));
    CHECK(refuseOne(true, false, false, true));
    CHECK(!refuseOne(true, false, false, false));
    CHECK(refuseOne(true, true, true, false));
    CHECK(refuseOne(true, true, false, false));
    CHECK(!refuseStore(nullptr, 0, false, true));
    const StoreLink refusedBehindProvisional[] = {{true, false}, {true, true}};
    CHECK(refuseStore(refusedBehindProvisional, 2, false, false));
    const StoreLink scaleThenPhone[] = {{false, false}, {true, false}};
    CHECK(refuseStore(scaleThenPhone, 2, false, true));

    const uint8_t s[6] = {1, 2, 3, 4, 5, 6}, other[6] = {6, 5, 4, 3, 2, 1};
    RefusedPairing rp;
    CHECK(!rp.takeIfFrom(s, s));
    rp.keysRefused(s);
    CHECK(rp.takeIfFrom(s, other) && !rp.takeIfFrom(s, other));
    rp.keysRefused(s);
    CHECK(rp.takeIfFrom(other, s));
    rp.keysRefused(s);
    CHECK(!rp.takeIfFrom(other, other) && !rp.takeIfFrom(s, s));

    CHECK(elapsedSince(1000, 400) == 600);
    CHECK(elapsedSince(400, 1000) == 0);
    CHECK(elapsedSince(10, 0xFFFFFFF0u) == 26);
    CHECK(elapsedSince(5, 5) == 0);

    CHECK(kLiveReserveBlocks < kResponseReserveBlocks);
    CHECK(!canSendLive(kLiveReserveBlocks - 1));
    CHECK(canSendLive(kLiveReserveBlocks));
    CHECK(!canSendResponse(kResponseReserveBlocks - 1));
    CHECK(canSendResponse(kResponseReserveBlocks));
    CHECK(canSendLive(kResponseReserveBlocks - 1));
  }

  {
    uint8_t o[24];
    Live l;
    l.tempC = liveTempC(true, 93.4f);
    encodeLive(l, o);
    CHECK(u16(o + 4) == kTempInvalid);
    l.tempC = liveTempC(true, 2000.0f);
    encodeLive(l, o);
    CHECK(u16(o + 4) == kTempInvalid);
    l.tempC = liveTempC(false, 93.4f);
    encodeLive(l, o);
    CHECK(i16(o + 4) == 934);
  }

  {
    CHECK(grownCapacity(0, 1) == 512);
    CHECK(grownCapacity(0, 600) == 1024);
    CHECK(grownCapacity(512, 513) == 1024);
    CHECK(grownCapacity(1024, 4000) == 4096);
    CHECK(grownCapacity(32768, 32769) == kMaxRequest);
    CHECK(grownCapacity(32768, kMaxRequest) == kMaxRequest);
    CHECK(grownCapacity(700, 701) == 1400);
    Reassembler r;
    std::string chunk(240, 'x');
    size_t reallocs = 0, cap = 0;
    uint16_t i = 0;
    for (; (i + 1) * chunk.size() < 40000; i++) {
      CHECK(add(r, frame(3, i, false, chunk)) == Reassembler::MORE);
      if (r.text().capacity() != cap) { reallocs++; cap = r.text().capacity(); }
    }
    CHECK(reallocs <= 8);
    CHECK(cap <= kMaxRequest);
    CHECK(add(r, frame(3, i, true, "end")) == Reassembler::DONE);
    CHECK(r.text().size() == i * chunk.size() + 3);
    Reassembler full;
    std::string big(kMaxRequest - 240 * 204, 'y');
    for (uint16_t k = 0; k < 204; k++) CHECK(add(full, frame(4, k, false, chunk)) == Reassembler::MORE);
    CHECK(add(full, frame(4, 204, true, big)) == Reassembler::DONE);
    CHECK(full.text().size() == kMaxRequest);
  }

  {
    using namespace blepolicy;
    CHECK(admitPhone(0, false, false, false) == Admit::ACCEPT);
    CHECK(admitPhone(1, false, false, false) == Admit::REFUSE_BUSY);
    CHECK(admitPhone(1, true, false, false) == Admit::PROVISIONAL);
    CHECK(admitPhone(2, true, false, false) == Admit::REFUSE_BUSY);
    CHECK(admitPhone(2, false, false, false) == Admit::REFUSE_BUSY);
    CHECK(admitPhone(0, false, true, false) == Admit::DROP_REFUSED);
    CHECK(admitPhone(1, true, true, false) == Admit::DROP_REFUSED);
    CHECK(admitPhone(1, false, true, true) == Admit::DROP_REFUSED);
    CHECK(admitPhone(0, false, false, true) == Admit::DROP_BUSY_REDIAL);
    CHECK(admitPhone(1, false, false, true) == Admit::DROP_BUSY_REDIAL);
    CHECK(admitPhone(1, true, false, true) == Admit::PROVISIONAL);
    CHECK(admitPhone(2, true, false, true) == Admit::DROP_BUSY_REDIAL);
    CHECK(shouldBackoffBusyPhone(Admit::REFUSE_BUSY, false));
    CHECK(!shouldBackoffBusyPhone(Admit::REFUSE_BUSY, true));
    CHECK(!shouldBackoffBusyPhone(Admit::DROP_BUSY_REDIAL, false));
    CHECK(!shouldBackoffBusyPhone(Admit::ACCEPT, false));
    CHECK(!inBackoff(false, 100, 100));
    CHECK(inBackoff(true, 100, 100));
    CHECK(inBackoff(true, 100 + kRedialBackoffMs - 1, 100));
    CHECK(!inBackoff(true, 100 + kRedialBackoffMs, 100));
    CHECK(inBackoff(true, 10, 0xFFFFFF00u));
    CHECK(replaceHeldOnlyOnceEncryptedAndBonded(false, false, 0) == Provisional::WAIT);
    CHECK(replaceHeldOnlyOnceEncryptedAndBonded(false, true, kEncryptGraceMs - 1) == Provisional::WAIT);
    CHECK(replaceHeldOnlyOnceEncryptedAndBonded(false, false, kEncryptGraceMs) == Provisional::DROP);
    CHECK(replaceHeldOnlyOnceEncryptedAndBonded(true, true, 0) == Provisional::REPLACE_HELD_NOW);
    CHECK(replaceHeldOnlyOnceEncryptedAndBonded(true, false, 0) == Provisional::DROP);
    CHECK(busyBackoffStays(true, false, 1) && !busyBackoffStays(true, false, 0));
    CHECK(!busyBackoffStays(true, true, 1) && !busyBackoffStays(false, false, 1));
    CHECK(shouldAdvertise(0) && shouldAdvertise(1) && !shouldAdvertise(2) && !shouldAdvertise(3));
    CHECK(kRedialBackoffMs == 60000);
  }

  {
    using namespace blepolicy;
    using blepeers::PeerState;
    using blepeers::Stamp;
    struct NoLock { void enter() {} void exit() {} };
    using Table = blepeers::PhonePeerTable<NoLock, 3>;
    const uint8_t S[6] = {1, 2, 3, 4, 5, 6}, B[6] = {9, 9, 9, 9, 9, 9};
    Admit a;
    bool flag;
    PeerState p;

    {
      Table t;
      RefusedPairing refused;
      Stamp held = t.connectedFromHostTask(10, S, 23, 1000, a);
      CHECK(a == Admit::ACCEPT);
      Stamp prov = t.connectedFromHostTask(11, S, 23, 2000, a);
      CHECK(a == Admit::PROVISIONAL);
      const StoreLink both[] = {{true, t.refusedFromHostTask(11)}, {true, t.refusedFromHostTask(10)}};
      CHECK(refuseStore(both, 2, false, true));
      refused.keysRefused(S);
      CHECK(refused.takeIfFrom(S, S));
      t.refuseFromHostTask(10, 3000, flag);
      t.securityFromHostTask(10, true, true, flag);
      CHECK(flag);
      CHECK(t.currentForBleTask(held, p) && p.refused && p.encrypted && p.bonded);
      CHECK(t.currentForBleTask(prov, p) && !p.refused);
    }
    {
      Table t;
      Stamp held = t.connectedFromHostTask(10, S, 23, 1000, a);
      t.securityFromHostTask(10, true, true, flag);
      Stamp prov = t.connectedFromHostTask(11, S, 23, 2000, a);
      CHECK(t.refuseFromHostTask(11, 3000, flag).valid() && !flag);
      t.securityFromHostTask(11, true, true, flag);
      CHECK(flag);
      CHECK(t.currentForBleTask(prov, p) && p.refused);
      CHECK(t.currentForBleTask(held, p) && !p.refused && !p.replaced);
      t.disconnectedFromHostTask(11);
      t.disconnectedFromHostTask(10);
      t.connectedFromHostTask(12, S, 23, 4000, a);
      CHECK(a == Admit::ACCEPT);
    }
    {
      Table t;
      t.connectedFromHostTask(10, S, 23, 1000, a);
      t.refuseFromHostTask(10, 2000, flag);
      t.disconnectedFromHostTask(10);
      t.connectedFromHostTask(11, S, 23, 3000, a);
      CHECK(a == Admit::DROP_REFUSED);
      CHECK(!t.refuseFromHostTask(99, 3000, flag).valid());
    }
    {
      Table t;
      t.connectedFromHostTask(10, S, 23, 1000, a);
      Stamp newer = t.connectedFromHostTask(11, S, 23, 2000, a);
      t.connectedFromHostTask(12, B, 23, 2500, a);
      CHECK(a == Admit::REFUSE_BUSY);
      t.disconnectedFromHostTask(10);
      CHECK(t.currentForBleTask(newer, p) && !p.provisional && p.connectedMs == 2000);
      t.connectedFromHostTask(13, S, 23, 3000, a);
      CHECK(a == Admit::PROVISIONAL);
      t.disconnectedFromHostTask(13);
      CHECK(t.currentForBleTask(newer, p) && !p.provisional);
      t.connectedFromHostTask(14, B, 23, 3500, a);
      CHECK(a == Admit::REFUSE_BUSY);
      t.disconnectedFromHostTask(11);
      t.connectedFromHostTask(15, B, 23, 4000, a);
      CHECK(a == Admit::ACCEPT);
    }
    {
      Table t;
      Stamp old = t.connectedFromHostTask(10, S, 23, 1000, a);
      Stamp newer = t.connectedFromHostTask(11, S, 23, 2000, a);
      CHECK(t.promoteForBleTask(newer) && !t.promoteForBleTask(newer));
      CHECK(t.currentForBleTask(old, p) && p.replaced);
      t.disconnectedFromHostTask(10);
      CHECK(t.currentForBleTask(newer, p) && !p.replaced && !p.provisional);
    }
  }

  {
    using namespace bleproto;
    Reassembler r;
    std::string part(240, 'x');
    CHECK(add(r, frame(1, 0, false, "POST /x\n"), 0) == Reassembler::MORE);
    for (uint16_t i = 1; i <= 170; i++) add(r, frame(1, i, false, part), 0);
    CHECK(r.text().capacity() > 40000);
    CHECK(r.poll(kChunkTimeoutMs + 1000));
    CHECK(r.text().capacity() < 64);
  }

  {
    using namespace blebonds;
    uint8_t a[6] = {0};
    CHECK(parseAddrText("aa:bb:cc:dd:ee:0f", a));
    const uint8_t want[6] = {0x0f, 0xee, 0xdd, 0xcc, 0xbb, 0xaa};
    CHECK(sameAddr(a, want));
    CHECK(parseAddrText("AA:BB:CC:DD:EE:0F", a) && sameAddr(a, want));
    uint8_t keep[6] = {1, 2, 3, 4, 5, 6}, b[6] = {1, 2, 3, 4, 5, 6};
    CHECK(!parseAddrText("", b));
    CHECK(!parseAddrText(nullptr, b));
    CHECK(!parseAddrText("aa:bb:cc:dd:ee", b));
    CHECK(!parseAddrText("aa:bb:cc:dd:ee:0f:", b));
    CHECK(!parseAddrText("aa:bb:cc:dd:ee:0g", b));
    CHECK(!parseAddrText("aa-bb-cc-dd-ee-0f", b));
    CHECK(!parseAddrText("a:bb:cc:dd:ee:0f0", b));
    CHECK(sameAddr(b, keep));

    Ring<int, 4> ring;
    int v;
    CHECK(!ring.pop(v));
    for (int k = 1; k <= 3; k++) ring.push(k);
    CHECK(ring.pop(v) && v == 1);
    for (int k = 4; k <= 7; k++) ring.push(k);
    CHECK(ring.takeLost() == 2);
    CHECK(ring.takeLost() == 0);
    CHECK(ring.pop(v) && v == 4);
    CHECK(ring.pop(v) && v == 5);
    CHECK(ring.pop(v) && v == 6);
    CHECK(ring.pop(v) && v == 7);
    CHECK(!ring.pop(v));
  }

  if (fails) { printf("%d failed\n", fails); return 1; }
  printf("all passed\n");
  return 0;
}
