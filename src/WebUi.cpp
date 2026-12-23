#include "WebUi.h"

#include <SD.h>
#include <esp_partition.h>
#include <memory>
#include <new>

#include "Diagnostics.h"
#include "FileSlices.h"
#include "LogPage.h"
#include "Routes.h"
#include "Storage.h"
#include "WebLog.h"

WebServer server(80);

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

static const size_t SLICE = 2048;

static bool endsWith(const std::string &s, const char *suffix) {
  size_t n = strlen(suffix);
  return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

static void sendFileLockingPerSlice(const comm::Response &r) {
  std::unique_ptr<uint8_t[]> block(new (std::nothrow) uint8_t[SLICE]);
  if (!block) {
    server.send(503, "text/plain", "busy");
    return;
  }
  const FileSlice first = readFileSlice(r.file.c_str(), 0, block.get(), SLICE);
  if (!first.found) {
    server.send(404, "text/plain", "File Not Found");
    return;
  }
  if (first.fileSize && !first.got) {
    server.send(503, "text/plain", "SD error");
    return;
  }
  if (endsWith(r.file, ".gz") && r.type != "application/x-gzip" && r.type != "application/octet-stream")
    server.sendHeader("Content-Encoding", "gzip");
  server.setContentLength(first.fileSize);
  server.send(r.status, r.type.c_str(), "");
  WiFiClient client = server.client();
  comm::copySlices(
      first.fileSize, block.get(), SLICE,
      [&](size_t off, uint8_t *buf, size_t want) -> size_t {
        if (off == 0) return first.got;
        FileSlice next = readFileSlice(r.file.c_str(), off, buf, want);
        return next.fileSize == first.fileSize ? next.got : 0;
      },
      [&](const uint8_t *buf, size_t n) { return client.write(buf, n) == n; });
}

static void sendResponse(const comm::Response &r) {
  for (auto &h : r.headers) server.sendHeader(h.first.c_str(), h.second.c_str());
  if (r.file.empty()) server.send_P(r.status, r.type.empty() ? "text/html" : r.type.c_str(), r.body.data(), r.body.size());
  else sendFileLockingPerSlice(r);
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
  try {
    comm::Request req;
    if (!methodOf(server.method(), req.method)) {
      server.sendHeader("Allow", "GET, POST, OPTIONS");
      server.send(405, "text/plain", "Method Not Allowed");
      return;
    }
    req.path = server.uri().c_str();
    if (!isRoute(req.path)) {
      crumbRequest(req.path.c_str());
      sendResponse(staticFile(req.path));
      return;
    }
    for (int i = 0; i < server.args(); i++) {
      const String &name = server.argName(i);
      if (name == "plain") continue;
      req.args.emplace_back(name.c_str(), server.arg(i).c_str());
    }
    const String &plain = server.arg("plain");
    req.body.assign(plain.c_str(), plain.length());
    sendResponse(serveRequest(req));
  } catch (const std::bad_alloc &) {
    server.send(503, "text/plain", "busy");
  }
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
