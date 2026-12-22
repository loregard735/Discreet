#pragma once

#include <functional>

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

// Queues job for the storage task, which runs one job at a time inside an SdLock.
// False if the queue is full or the task is not running.
bool storageSubmit(std::function<void()> job);

TaskHandle_t storageTaskHandle();
