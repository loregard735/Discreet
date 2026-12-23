#include "LoopBridge.h"

#include <atomic>
#include <new>

#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>

extern TaskHandle_t loopTaskHandle;

namespace {

enum JobState : uint8_t { JOB_PENDING, JOB_RUNNING, JOB_CANCELLED };

struct Job {
  std::function<void()> fn;
  SemaphoreHandle_t done;
  std::atomic<uint8_t> state{JOB_PENDING};
  bool completed = false;
};

const UBaseType_t QUEUE_LEN = 8;
const int MAX_PER_PASS = 4;
const uint32_t PASS_BUDGET_US = 5000;

const QueueHandle_t queue = xQueueCreate(QUEUE_LEN, sizeof(Job *));

void destroy(Job *job) {
  vSemaphoreDelete(job->done);
  delete job;
}

bool completes(const std::function<void()> &fn) {
  try {
    fn();
    return true;
  } catch (const std::bad_alloc &) {
    return false;
  }
}

bool collect(Job *job) {
  bool completed = job->completed;
  destroy(job);
  return completed;
}

}

bool runInLoop(std::function<void()> fn, uint32_t timeoutMs) {
  if (xTaskGetCurrentTaskHandle() == loopTaskHandle) return completes(fn);
  Job *job = new Job;
  job->fn = std::move(fn);
  job->done = xSemaphoreCreateBinary();
  if (!job->done) {
    delete job;
    return false;
  }
  if (xQueueSend(queue, &job, 0) != pdTRUE) {
    destroy(job);
    return false;
  }
  if (xSemaphoreTake(job->done, pdMS_TO_TICKS(timeoutMs)) == pdTRUE) return collect(job);
  uint8_t expected = JOB_PENDING;
  if (job->state.compare_exchange_strong(expected, JOB_CANCELLED)) return false;
  // loop() already started it: fn holds references into this frame, wait it out.
  xSemaphoreTake(job->done, portMAX_DELAY);
  return collect(job);
}

void loopRunQueued() {
  uint32_t start = micros();
  Job *job;
  int ran = 0;
  while (ran < MAX_PER_PASS && micros() - start < PASS_BUDGET_US) {
    if (xQueueReceive(queue, &job, 0) != pdTRUE) return;
    uint8_t expected = JOB_PENDING;
    if (!job->state.compare_exchange_strong(expected, JOB_RUNNING)) {
      destroy(job);
      continue;
    }
    job->completed = completes(job->fn);
    ran++;
    xSemaphoreGive(job->done);
  }
}
