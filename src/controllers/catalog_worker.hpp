#pragma once

#ifndef RIBBIT_CATALOG_TEST
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#endif
#include <atomic>
#include <functional>
#include <mutex>

namespace Catalog {
// A live native session owns one internal stack. Recreating the task between
// feeds can fail after Wi-Fi and WireGuard fragment the internal heap.
class NativeCatalogWorker {
public:
  struct Job {
    std::function<void()> execute;
    std::atomic<bool> done{};
  };

  bool submit(Job &job) {
    std::lock_guard lock(gate);
    if (pending)
      return false;
    if (!wake)
      wake = xSemaphoreCreateBinaryStatic(&wakeStorage);
    if (!task && xTaskCreate([](void *owner) { static_cast<NativeCatalogWorker *>(owner)->serve(); },
                             "rr-catalog", 16 * 1024, this, 4, &task) != pdPASS)
      return false;
    job.done.store(false);
    pending = &job;
    xSemaphoreGive(wake);
    return true;
  }

  void releaseIfIdle() {
    std::lock_guard lock(gate);
    if (task && !pending) {
      // Only the dispatcher touches this handle. No application lock or
      // borrowed job is held by the worker once it has published completion.
      vTaskDelete(task);
      task = nullptr;
    }
  }

private:
  std::mutex gate;
  StaticSemaphore_t wakeStorage{};
  SemaphoreHandle_t wake = nullptr;
  TaskHandle_t task = nullptr;
  Job *pending = nullptr;

  void serve() {
    for (;;) {
      xSemaphoreTake(wake, portMAX_DELAY);
      Job *job;
      {
        std::lock_guard lock(gate);
        job = pending;
      }
      job->execute();
      {
        std::lock_guard lock(gate);
        pending = nullptr;
        job->done.store(true);
      }
    }
  }
};
} // namespace Catalog
