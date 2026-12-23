#include "WebUi.h"

#include <SD.h>
#include <esp_partition.h>
#include <new>

#include "Diagnostics.h"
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

static void sendResponse(const comm::Response &r) {
  for (auto &h : r.headers) server.sendHeader(h.first.c_str(), h.second.c_str());
  if (r.file.empty()) {
    server.send_P(r.status, r.type.empty() ? "text/html" : r.type.c_str(), r.body.data(), r.body.size());
    return;
  }
  SdLock lock;
  File file = SD.open(r.file.c_str());
  if (!file || file.isDirectory()) {
    server.send(404, "text/plain", "File Not Found");
    return;
  }
  server.streamFile(file, r.type.c_str());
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
  comm::Response res;
  try {
    for (int i = 0; i < server.args(); i++) {
      const String &name = server.argName(i);
      if (name == "plain") continue;
      req.args.emplace_back(name.c_str(), server.arg(i).c_str());
    }
    const String &plain = server.arg("plain");
    req.body.assign(plain.c_str(), plain.length());
    res = serveRequest(req);
  } catch (const std::bad_alloc &) {
    res = comm::Response();
    res.status = 503;
    res.body = "busy";
  }
  sendResponse(res);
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
