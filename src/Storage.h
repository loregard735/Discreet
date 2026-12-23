#pragma once

#include <functional>
#include <new>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

// Every SD card access (open, read, write, remove, list, stream) runs inside an SdLock.
// Recursive: code that already holds it can take it again.
struct SdLock {
  SdLock();
  ~SdLock();
  SdLock(const SdLock &) = delete;
  SdLock &operator=(const SdLock &) = delete;
};

// Starts the "storage" task. Call once from setup(), after the SD card is up.
void storageBegin();

bool storageEnqueue(std::function<void()> *job);
void storageOutOfMemory();

// Queues job for the storage task, which runs one job at a time inside an SdLock.
// False if the queue is full, memory is short or the task is not running.
template <typename F>
std::function<void()> *allocJobOrNull(F &&job) {
  try {
    return new std::function<void()>(std::forward<F>(job));
  } catch (const std::bad_alloc &) {
    return nullptr;
  }
}

template <typename F>
bool storageSubmit(F &&job) {
  std::function<void()> *p = allocJobOrNull(std::forward<F>(job));
  if (!p) {
    storageOutOfMemory();
    return false;
  }
  return storageEnqueue(p);
}

TaskHandle_t storageTaskHandle();
