#include "WebUi.h"

#include <SD.h>
#include <lwip/sockets.h>
#include <esp_partition.h>

#include "Diagnostics.h"
#include "LogPage.h"
#include "Routes.h"
#include "Storage.h"
#include "WebLog.h"

WebServer server(80);

// WebServer::streamFile can hold loop() for 10 s per stalled write (the core retries a
// full socket ten times, 1 s each).
static const uint32_t FILE_SEND_BUDGET_MS = 3000;

static void streamFileWithin(File &file, const String &contentType) {
  server.setContentLength(file.size());
  server.send(200, contentType, "");
  WiFiClient client = server.client();
  int fd = client.fd();
  uint8_t buf[1436];
  uint32_t start = millis();
  size_t left = file.size();
  while (left && fd >= 0) {
    int n = file.read(buf, min(left, sizeof(buf)));
    if (n <= 0) break;
    int sent = 0;
    while (sent < n) {
      if (millis() - start > FILE_SEND_BUDGET_MS) {
        Log.printf("[http] %s: client too slow, dropped after %lu ms (%u bytes left)\n", server.uri().c_str(),
                   (unsigned long)(millis() - start), (unsigned)(left - sent));
        client.stop();
        return;
      }
      int r = ::send(fd, buf + sent, n - sent, MSG_DONTWAIT);
      if (r > 0) { sent += r; continue; }
      if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK) { client.stop(); return; }
      delay(2);
    }
    left -= n;
  }
  uint32_t took = millis() - start;
  if (took > 500) Log.printf("[http] %s: %u bytes took %lu ms\n", server.uri().c_str(), (unsigned)file.size(), (unsigned long)took);
}

static void handleUpload() {
  static File uploadFile;
  HTTPUpload& upload = server.upload();

  SdLock lock;
  if (upload.status == UPLOAD_FILE_START) {
    String filename = "/" + upload.filename;
    uploadFile = SD.open(filename, FILE_WRITE);
    if (!uploadFile) {
      Log.println("Failed to open file for writing");
    }
  } else if (upload.status == UPLOAD_FILE_WRITE) {
    if (uploadFile) {
      uploadFile.write(upload.buf, upload.currentSize);
    }
  } else if (upload.status == UPLOAD_FILE_END) {
    if (uploadFile) {
      uploadFile.close();
      Log.println("Upload finished");
    }
  }
}

static void sendResponse(const comm::Response &r) {
  for (auto &h : r.headers) server.sendHeader(h.first.c_str(), h.second.c_str());
  if (r.file.empty()) {
    server.send(r.status, r.type.empty() ? nullptr : r.type.c_str(), String(r.body.c_str(), r.body.size()));
    return;
  }
  crumb("http:sd open");
  SdLock lock;
  File file = SD.open(r.file.c_str());
  crumb("http:sd stream");
  if (!file || file.isDirectory()) {
    server.send(404, "text/plain", "File Not Found");
    return;
  }
  streamFileWithin(file, r.type.c_str());
  file.close();
}

static bool methodOf(HTTPMethod m, comm::Method &out) {
  switch (m) {
    case HTTP_GET: out = comm::GET; return true;
    case HTTP_POST: out = comm::POST; return true;
    case HTTP_OPTIONS: out = comm::OPTIONS; return true;
    default: return false;
  }
}

static void handleRequest() {
  comm::Request req;
  req.path = server.uri().c_str();
  if (!methodOf(server.method(), req.method) || !isRoute(req.path)) {
    crumbRequest(req.path.c_str());
    sendResponse(staticFile(req.path));
    return;
  }
  for (int i = 0; i < server.args(); i++) req.args.emplace_back(server.argName(i).c_str(), server.arg(i).c_str());
  const String &plain = server.arg("plain");
  req.body.assign(plain.c_str(), plain.length());
  sendResponse(route(req));
}

void setupServerRoutes() {

  server.on("/upload", HTTP_POST, []() {
    // This runs *after* handleUpload finishes
    server.sendHeader("Location", "/upload.html?success=1");
    server.send(303);
  }, handleUpload);

  server.on("/log", HTTP_GET, []() {
    server.send_P(200, "text/html", LOG_PAGE);
  });
  server.on("/coredump", HTTP_GET, [] {
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, NULL);
    if (!p) { server.send(404, "text/plain", "no coredump partition"); return; }
    server.setContentLength(p->size);
    server.send(200, "application/octet-stream", "");
    static uint8_t chunk[1024];
    for (size_t off = 0; off < p->size; off += sizeof(chunk)) {
      esp_partition_read(p, off, chunk, sizeof(chunk));
      server.client().write(chunk, sizeof(chunk));
    }
  });

  server.onNotFound(handleRequest);

}
