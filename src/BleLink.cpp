#include "BleLink.h"

#include <memory>
#include <new>

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <SD.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include "nimble/nimble/host/include/host/ble_hs.h"

#include "BleCore.h"
#include "BleProtocol.h"
#include "Request.h"
#include "Routes.h"
#include "Storage.h"
#include "WebLog.h"

namespace {

const char *const SERVICE_UUID = "d15c0001-7e57-4b1d-9a3c-5e2f8a6b4c01";
const char *const REQUEST_UUID = "d15c0002-7e57-4b1d-9a3c-5e2f8a6b4c01";
const char *const RESPONSE_UUID = "d15c0003-7e57-4b1d-9a3c-5e2f8a6b4c01";
const char *const LIVE_UUID = "d15c0004-7e57-4b1d-9a3c-5e2f8a6b4c01";

const UBaseType_t QUEUE_LEN = 32;
const uint32_t STACK_BYTES = 8192;
const UBaseType_t PRIORITY = 1;
const BaseType_t CORE = 0;
const uint16_t MAX_WRITE = 512;
const uint16_t DEFAULT_MTU = 23;
const uint16_t MAX_MTU = 247;
const size_t MAX_FRAME = MAX_MTU - 3;
const size_t SLICE = 2048;
const uint32_t RETRY_MS = 5;
const uint32_t GIVE_UP_MS = 2000;
const int MBUF_RESERVE = 4;
const uint32_t IDLE_WAIT_MS = 500;
const uint32_t LOG_EVERY_MS = 5000;
const int MAX_PEERS = CONFIG_BT_NIMBLE_MAX_CONNECTIONS;

// A connection as seen when an event was queued. Any connect or disconnect on the slot bumps
// its generation, so work stamped for an earlier connection no longer matches.
struct Stamp {
  Stamp() = default;
  Stamp(int slot, uint32_t gen) : slot((int8_t)slot), gen(gen) {}
  int8_t slot = -1;
  uint32_t gen = 0;
  bool valid() const { return slot >= 0; }
};

class PeerTable {
 public:
  PeerTable() {
    for (Peer &p : peers_) p = {BLE_HS_CONN_HANDLE_NONE, DEFAULT_MTU, 0};
  }

  Stamp connectedFromHostTask(uint16_t handle, uint16_t mtu) {
    Stamp s;
    portENTER_CRITICAL(&mux_);
    for (int i = 0; i < MAX_PEERS && !s.valid(); i++) {
      if (peers_[i].handle != BLE_HS_CONN_HANDLE_NONE) continue;
      peers_[i] = {handle, clampMtu(mtu), peers_[i].gen + 1};
      s = Stamp(i, peers_[i].gen);
    }
    portEXIT_CRITICAL(&mux_);
    return s;
  }

  Stamp disconnectedFromHostTask(uint16_t handle) {
    Stamp s;
    portENTER_CRITICAL(&mux_);
    int i = find(handle);
    if (i >= 0) {
      peers_[i] = {BLE_HS_CONN_HANDLE_NONE, DEFAULT_MTU, peers_[i].gen + 1};
      s = Stamp(i, peers_[i].gen);
    }
    portEXIT_CRITICAL(&mux_);
    return s;
  }

  Stamp mtuFromHostTask(uint16_t handle, uint16_t mtu) {
    Stamp s;
    portENTER_CRITICAL(&mux_);
    int i = find(handle);
    if (i >= 0) {
      peers_[i].mtu = clampMtu(mtu);
      s = Stamp(i, peers_[i].gen);
    }
    portEXIT_CRITICAL(&mux_);
    return s;
  }

  Stamp stampFromHostTask(uint16_t handle) {
    Stamp s;
    portENTER_CRITICAL(&mux_);
    int i = find(handle);
    if (i >= 0) s = Stamp(i, peers_[i].gen);
    portEXIT_CRITICAL(&mux_);
    return s;
  }

  bool currentForBleTask(Stamp s, uint16_t &handle, uint16_t &mtu) {
    portENTER_CRITICAL(&mux_);
    const Peer &p = peers_[s.slot];
    bool same = p.gen == s.gen && p.handle != BLE_HS_CONN_HANDLE_NONE;
    handle = p.handle;
    mtu = p.mtu;
    portEXIT_CRITICAL(&mux_);
    return same;
  }

  Stamp latestForBleTask(int slot) {
    portENTER_CRITICAL(&mux_);
    Stamp s(slot, peers_[slot].gen);
    portEXIT_CRITICAL(&mux_);
    return s;
  }

 private:
  struct Peer {
    uint16_t handle;
    uint16_t mtu;
    uint32_t gen;
  };

  static uint16_t clampMtu(uint16_t mtu) { return mtu >= DEFAULT_MTU ? mtu : DEFAULT_MTU; }

  int find(uint16_t handle) const {
    for (int i = 0; i < MAX_PEERS; i++)
      if (peers_[i].handle == handle) return i;
    return -1;
  }

  Peer peers_[MAX_PEERS];
  portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
};

PeerTable peers;

enum Kind : uint8_t { FRAME, CONNECTED, DISCONNECTED, MTU_CHANGED };

struct Event {
  Kind kind;
  Stamp who;
  union {
    struct {
      uint8_t *data;
      uint16_t len;
    } frame;
    struct {
      uint16_t mtu;
      uint8_t addr[6];
    } connected;
    struct {
      uint16_t reason;
      uint8_t addr[6];
    } disconnected;
    struct {
      uint16_t mtu;
    } mtuChanged;
  };
};

QueueHandle_t events = nullptr;
NimBLECharacteristic *responseChr = nullptr;
NimBLECharacteristic *liveChr = nullptr;
volatile uint32_t droppedFrames = 0;
volatile uint32_t droppedEvents = 0;

void postFromHostTask(Event &e) {
  if (xQueueSend(events, &e, 0) == pdTRUE) return;
  if (e.kind == FRAME) {
    free(e.frame.data);
    droppedFrames = droppedFrames + 1;
  } else {
    droppedEvents = droppedEvents + 1;
  }
}

class ServerCallbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer *, NimBLEConnInfo &info) override {
    Event e{};
    e.kind = CONNECTED;
    e.connected.mtu = info.getMTU();
    memcpy(e.connected.addr, info.getAddress().getVal(), 6);
    e.who = peers.connectedFromHostTask(info.getConnHandle(), e.connected.mtu);
    if (e.who.valid()) postFromHostTask(e);
  }

  void onDisconnect(NimBLEServer *, NimBLEConnInfo &info, int reason) override {
    Event e{};
    e.kind = DISCONNECTED;
    e.disconnected.reason = (uint16_t)reason;
    memcpy(e.disconnected.addr, info.getAddress().getVal(), 6);
    e.who = peers.disconnectedFromHostTask(info.getConnHandle());
    if (e.who.valid()) postFromHostTask(e);
  }

  void onMTUChange(uint16_t mtu, NimBLEConnInfo &info) override {
    Event e{};
    e.kind = MTU_CHANGED;
    e.mtuChanged.mtu = mtu;
    e.who = peers.mtuFromHostTask(info.getConnHandle(), mtu);
    if (e.who.valid()) postFromHostTask(e);
  }
};

class RequestCallbacks : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic *chr, NimBLEConnInfo &info) override {
    Event e{};
    e.kind = FRAME;
    e.who = peers.stampFromHostTask(info.getConnHandle());
    if (!e.who.valid()) return;
    NimBLEAttValue v = chr->getValue();
    if (v.size() == 0) return;
    e.frame.len = v.size();
    e.frame.data = (uint8_t *)malloc(v.size());
    if (!e.frame.data) {
      droppedFrames = droppedFrames + 1;
      return;
    }
    memcpy(e.frame.data, v.data(), v.size());
    postFromHostTask(e);
  }
};

ServerCallbacks serverCallbacks;
RequestCallbacks requestCallbacks;

class Link {
 public:
  void run() {
    for (;;) {
      Event e;
      if (xQueueReceive(events, &e, pdMS_TO_TICKS(IDLE_WAIT_MS)) == pdTRUE) handle(e);
      uint32_t now = millis();
      for (int s = 0; s < MAX_PEERS; s++) {
        Conn &c = conns_[s];
        Stamp latest = peers.latestForBleTask(s);
        if (c.who.gen != latest.gen) {
          c.r.reset();
          c.who = latest;
        } else if (c.r.poll(now)) reply(c.who, c.r.failedId(), 400, "bad request");
      }
      reportDrops(now);
    }
  }

 private:
  struct Conn {
    bleproto::Reassembler r;
    Stamp who;
  };

  void handle(Event &e) {
    char addr[18];
    switch (e.kind) {
      case CONNECTED:
        Log.printf("[ble] phone connected %s, MTU %u\n", addrText(e.connected.addr, addr), e.connected.mtu);
        return;
      case DISCONNECTED:
        conns_[e.who.slot].r.reset();
        Log.printf("[ble] phone disconnected %s (reason 0x%x)\n", addrText(e.disconnected.addr, addr),
                   e.disconnected.reason);
        return;
      case MTU_CHANGED:
        Log.printf("[ble] MTU %u\n", e.mtuChanged.mtu);
        return;
      case FRAME:
        frame(e.who, e.frame.data, e.frame.len);
        free(e.frame.data);
        return;
    }
  }

  static const char *addrText(const uint8_t a[6], char out[18]) {
    snprintf(out, 18, "%02x:%02x:%02x:%02x:%02x:%02x", a[5], a[4], a[3], a[2], a[1], a[0]);
    return out;
  }

  void frame(Stamp who, const uint8_t *data, uint16_t len) {
    uint16_t handle, mtu;
    if (!peers.currentForBleTask(who, handle, mtu)) return;
    Conn &c = conns_[who.slot];
    if (c.who.gen != who.gen) {
      c.r.reset();
      c.who = who;
    }
    bleproto::Reassembler::Result res;
    try {
      res = c.r.add(data, len, millis());
    } catch (const std::bad_alloc &) {
      bleproto::FrameHeader h;
      c.r.reset();
      if (!bleproto::readHeader(data, len, h)) return;
      c.r.abandon(h.id);
      reply(who, h.id, 503, "busy");
      return;
    }
    if (c.r.failed()) reply(who, c.r.failedId(), 400, "bad request");
    if (res == bleproto::Reassembler::DONE) respond(who, c);
  }

  void respond(Stamp who, Conn &c) {
    uint16_t id = c.r.id();
    comm::Response res;
    try {
      comm::Request req;
      bool ok = comm::parseRequest(c.r.take(), req);
      if (!ok) {
        res.status = 400;
        res.body = "bad request";
      } else {
        req.viaBle = true;
        res = serveRequest(req);
      }
    } catch (const std::bad_alloc &) {
      c.r.reset();
      res = comm::Response();
      res.status = 503;
      res.body = "busy";
    }
    send(who, id, res);
  }

  void reply(Stamp who, uint16_t id, int status, const char *body) {
    comm::Response res;
    res.status = status;
    res.body = body;
    send(who, id, res);
  }

  void send(Stamp who, uint16_t id, comm::Response &res) {
    uint16_t handle, mtu;
    if (!peers.currentForBleTask(who, handle, mtu)) return;
    size_t payload = (mtu > MAX_MTU ? MAX_MTU : mtu) - 3 - bleproto::kHeaderLen;
    bool done;
    try {
      bleproto::Chunker ch(id, payload);
      done = res.file.empty() ? sendBody(who, ch, res) : sendFile(who, ch, res);
    } catch (const std::bad_alloc &) {
      done = false;
    }
    if (!done) abandoned(id);
  }

  bool sendBody(Stamp who, bleproto::Chunker &ch, comm::Response &res) {
    std::string head = bleproto::responseHead(res.status, res.type.empty() ? "text/html" : res.type, res.headers);
    ch.feed(head.data(), head.size(), res.body.empty());
    for (size_t off = 0; off < res.body.size();) {
      if (!drain(who, ch)) return false;
      size_t n = res.body.size() - off < SLICE ? res.body.size() - off : SLICE;
      ch.feed(res.body.data() + off, n, off + n == res.body.size());
      off += n;
    }
    return drain(who, ch);
  }

  bool sendFile(Stamp who, bleproto::Chunker &ch, comm::Response &res) {
    size_t size = 0;
    bool found;
    {
      SdLock lock;
      File f = SD.open(res.file.c_str());
      found = f && !f.isDirectory();
      if (found) size = f.size();
      if (f) f.close();
    }
    if (!found) {
      comm::Response nf;
      nf.status = 404;
      nf.body = "File Not Found";
      return sendBody(who, ch, nf);
    }
    std::unique_ptr<uint8_t[]> block(new (std::nothrow) uint8_t[SLICE]);
    if (!block) {
      comm::Response busy;
      busy.status = 503;
      busy.body = "busy";
      return sendBody(who, ch, busy);
    }
    std::string head = bleproto::responseHead(res.status, res.type, res.headers);
    ch.feed(head.data(), head.size(), size == 0);
    for (size_t off = 0; off < size;) {
      if (!drain(who, ch)) return false;
      size_t want = size - off < SLICE ? size - off : SLICE, got = 0;
      {
        SdLock lock;
        File f = SD.open(res.file.c_str());
        if (f) {
          if (f.seek(off)) got = f.read(block.get(), want);
          f.close();
        }
      }
      if (got == 0) return false;
      off += got;
      ch.feed((const char *)block.get(), got, off >= size);
    }
    return drain(who, ch);
  }

  bool drain(Stamp who, bleproto::Chunker &ch) {
    while (ch.ready()) {
      size_t n = ch.next(buf_, sizeof(buf_));
      if (n == 0 || !notify(who, n)) return false;
    }
    return !ch.error();
  }

  // The mbuf pool is shared with the scale client, ATT write responses and the live packet:
  // a response stream never takes the last few blocks.
  bool notify(Stamp who, size_t n) {
    uint32_t start = millis();
    for (;;) {
      uint16_t handle, mtu;
      if (!peers.currentForBleTask(who, handle, mtu)) return false;
      if (os_msys_num_free() >= MBUF_RESERVE && responseChr->notify(buf_, n, handle)) return true;
      if (millis() - start >= GIVE_UP_MS) return false;
      vTaskDelay(pdMS_TO_TICKS(RETRY_MS));
    }
  }

  void abandoned(uint16_t id) {
    uint32_t now = millis();
    abandonedCount_++;
    if (abandonLogMs_ && now - abandonLogMs_ < LOG_EVERY_MS) return;
    abandonLogMs_ = now ? now : 1;
    Log.printf("[ble] response %u abandoned (%u since last report)\n", id, (unsigned)abandonedCount_);
    abandonedCount_ = 0;
  }

  void reportDrops(uint32_t now) {
    uint32_t f = droppedFrames, e = droppedEvents;
    if ((f == reportedFrames_ && e == reportedEvents_) || now - dropLogMs_ < LOG_EVERY_MS) return;
    Log.printf("[ble] dropped %u request frame(s), %u connection event(s)\n", (unsigned)(f - reportedFrames_),
               (unsigned)(e - reportedEvents_));
    reportedFrames_ = f;
    reportedEvents_ = e;
    dropLogMs_ = now;
  }

  Conn conns_[MAX_PEERS];
  uint8_t buf_[bleproto::kHeaderLen + MAX_FRAME];
  uint32_t abandonedCount_ = 0, abandonLogMs_ = 0, reportedFrames_ = 0, reportedEvents_ = 0, dropLogMs_ = 0;
};

void bleTask(void *) {
  Link link;
  link.run();
}

}

static TaskHandle_t bleTaskH = nullptr;

TaskHandle_t bleLinkTaskHandle() { return bleTaskH; }

void bleLinkBegin() {
  if (!bleStarted() || events) return;
  events = xQueueCreate(QUEUE_LEN, sizeof(Event));
  if (!events) {
    Log.println("[ble] no memory for the frame queue");
    return;
  }
  NimBLEServer *server = NimBLEDevice::createServer();
  server->setCallbacks(&serverCallbacks, false);
  server->advertiseOnDisconnect(true);
  NimBLEService *svc = server->createService(SERVICE_UUID);
  NimBLECharacteristic *req = svc->createCharacteristic(
      REQUEST_UUID, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR | NIMBLE_PROPERTY::WRITE_ENC, MAX_WRITE);
  req->setCallbacks(&requestCallbacks);
  responseChr = svc->createCharacteristic(
      RESPONSE_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::READ_ENC | NIMBLE_PROPERTY::NOTIFY, MAX_FRAME);
  liveChr = svc->createCharacteristic(
      LIVE_UUID, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::READ_ENC | NIMBLE_PROPERTY::NOTIFY, 24);
  bool ok = server->start();
  xTaskCreatePinnedToCore(bleTask, "ble", STACK_BYTES, nullptr, PRIORITY, &bleTaskH, CORE);
  NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
  adv->setName("Discreet");
  adv->addServiceUUID(SERVICE_UUID);
  ok = adv->start() && ok;
  Log.printf("[ble] phone link %s\n", ok ? "advertising" : "failed to start");
}
