#include "Storage.h"

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <Arduino.h>
#include <SD.h>
#include <atomic>

#include "WebLog.h"

namespace {

const UBaseType_t QUEUE_LEN = 8;
const uint32_t STACK_BYTES = 4096;
const UBaseType_t PRIORITY = 1;
const BaseType_t CORE = 0;
const UBaseType_t LOW_STACK_BYTES = 512;

const SemaphoreHandle_t sdMutex = xSemaphoreCreateRecursiveMutex();
const QueueHandle_t jobs = xQueueCreate(QUEUE_LEN, sizeof(std::function<void()> *));
TaskHandle_t storageTask = nullptr;

void runJobs(void *) {
  std::function<void()> *job;
  for (;;) {
    if (xQueueReceive(jobs, &job, portMAX_DELAY) != pdTRUE) continue;
    try {
      SdLock lock;
      (*job)();
    } catch (const std::bad_alloc &) {
      Log.println("[storage] out of memory, SD job dropped");
    }
    delete job;
    UBaseType_t left = uxTaskGetStackHighWaterMark(nullptr);
    if (left < LOW_STACK_BYTES) Log.printf("[storage] stack low: %u bytes never used\n", (unsigned)left);
  }
}

}

SdLock::SdLock() { xSemaphoreTakeRecursive(sdMutex, portMAX_DELAY); }
SdLock::~SdLock() { xSemaphoreGiveRecursive(sdMutex); }

FileSlice readFileSlice(const char *path, size_t off, uint8_t *buf, size_t cap) {
  FileSlice s;
  SdLock lock;
  File f = SD.open(path);
  if (!f) return s;
  if (!f.isDirectory()) {
    s.found = true;
    s.fileSize = f.size();
    size_t left = s.fileSize > off ? s.fileSize - off : 0;
    if (left && (off == 0 || f.seek(off))) s.got = f.read(buf, left < cap ? left : cap);
  }
  f.close();
  return s;
}

void storageBegin() {
  if (storageTask) return;
  xTaskCreatePinnedToCore(runJobs, "storage", STACK_BYTES, nullptr, PRIORITY, &storageTask, CORE);
}

TaskHandle_t storageTaskHandle() { return storageTask; }

bool storageEnqueue(std::function<void()> *job) {
  if (storageTask && xQueueSend(jobs, &job, 0) == pdTRUE) return true;
  delete job;
  return false;
}

void storageOutOfMemory() {
  static std::atomic<uint32_t> lastLog{0};
  uint32_t now = millis(), last = lastLog;
  if (last && now - last < 5000) return;
  if (!lastLog.compare_exchange_strong(last, now ? now : 1)) return;
  Log.println("[storage] out of memory, SD job not queued");
}
