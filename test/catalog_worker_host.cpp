// Exercise the production worker dispatcher using deterministic task and semaphore doubles.
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <semaphore>
#include <thread>
#include <vector>

struct StaticSemaphore_t {
  std::mutex mutex;
  std::condition_variable ready;
  bool signalled = false;
};
using SemaphoreHandle_t = StaticSemaphore_t *;
struct Task {
  std::thread thread;
  std::atomic<bool> deleted{};
  std::atomic<SemaphoreHandle_t> wait{};
};
using TaskHandle_t = Task *;
constexpr int pdPASS = 1, portMAX_DELAY = -1;
thread_local TaskHandle_t current = nullptr;
bool refuseCreation = false;
unsigned created = 0, released = 0;
struct Deleted {};

SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t *s) { return s; }
void xSemaphoreGive(SemaphoreHandle_t s) {
  std::lock_guard lock(s->mutex);
  assert(!s->signalled);
  s->signalled = true;
  s->ready.notify_one();
}
void xSemaphoreTake(SemaphoreHandle_t s, int) {
  current->wait.store(s);
  std::unique_lock lock(s->mutex);
  s->ready.wait(lock, [&] { return s->signalled || current->deleted.load(); });
  if (current->deleted.load()) throw Deleted{};
  s->signalled = false;
}
int xTaskCreate(void (*entry)(void *), const char *, unsigned stack, void *context, int, TaskHandle_t *handle) {
  assert(stack == 16 * 1024);
  if (refuseCreation) return 0;
  ++created;
  auto task = new Task;
  task->thread = std::thread([=] {
    current = task;
    try { entry(context); } catch (Deleted &) {}
  });
  *handle = task;
  return pdPASS;
}
void vTaskDelete(TaskHandle_t task) {
  assert(task && task != current);
  task->deleted.store(true);
  if (auto s = task->wait.load()) {
    std::lock_guard lock(s->mutex);
    s->ready.notify_one();
  }
  task->thread.join();
  delete task;
  ++released;
}

#include "controllers/catalog_worker.hpp"
#include "controllers/catalog_progress.hpp"

namespace Catalog {
std::atomic<Phase> testPhase{};
void phase(Phase next, int32_t) { testPhase = next; }
Phase phase() { return testPhase.load(); }
}

void checkProgress() {
  using namespace Catalog;
  ProgressPaint progress;
  int frames = 0;
  auto count = [&](Phase, size_t) { ++frames; };
  progress.beginRequest();
  for (Phase stage : {Phase::Preparing, Phase::Joining, Phase::Tunnel, Phase::Resolving,
                      Phase::TLS, Phase::Reading, Phase::Checking, Phase::Indexing}) {
    phase(stage);
    progress.received(100);
    assert(!progress.update(true, count));
  }
  assert(frames == 0);
  progress.beginRequest();
  assert(progress.update(false, count));
  phase(Phase::TLS);
  assert(progress.update(false, count));
  phase(Phase::Receiving);
  assert(!progress.update(true, count));
  progress.received(4096);
  assert(progress.update(true, count) && !progress.update(true, count));
  std::cout << "PASS native joins, control, TLS and feed reads keep prepainted actions; LAN stages and EPUB bytes repaint\n";

  std::binary_semaphore painted(0), releasePanel(0), begin(0), joined(0);
  progress.received(8192);
  std::thread painter([&] {
    assert(progress.update(true, [&](Phase, size_t) {
      painted.release();
      releasePanel.acquire();
      assert(phase() == Phase::Receiving);
    }));
  });
  painted.acquire();
  std::thread request([&] { begin.release(); progress.beginRequest(); joined.release(); });
  begin.acquire();
  assert(!joined.try_acquire_for(std::chrono::milliseconds(10)));
  releasePanel.release();
  request.join();
  painter.join();
  assert(phase() == Phase::Joining && !progress.update(true, count));
  std::cout << "PASS following catalog request cannot start the radio while an EPUB progress frame is painting\n";
}

int main() {
  checkProgress();
  Catalog::NativeCatalogWorker worker;
  Catalog::NativeCatalogWorker::Job job;
  std::binary_semaphore entered(0), finish(0);
  job.execute = [&] { entered.release(); finish.acquire(); };
  refuseCreation = true;
  assert(!worker.submit(job));
  worker.releaseIfIdle();
  assert(!created && !released);
  refuseCreation = false;
  assert(worker.submit(job));
  entered.acquire();
  std::vector<std::thread> competing;
  for (int i = 0; i < 8; ++i) {
    competing.emplace_back([&] {
      Catalog::NativeCatalogWorker::Job another;
      assert(!worker.submit(another));
      worker.releaseIfIdle();
    });
  }
  for (auto &t : competing) t.join();
  assert(!job.done && !released);
  finish.release();
  while (!job.done.load()) std::this_thread::yield();
  std::cout << "PASS concurrent requests and disconnect cannot release an in-flight catalog job\n";

  int completed = 0;
  job.execute = [&] { ++completed; };
  refuseCreation = true;
  for (int i = 0; i < 200; ++i) {
    assert(worker.submit(job));
    while (!job.done.load()) std::this_thread::yield();
    assert(completed == i + 1);
  }
  assert(created == 1 && released == 0);
  worker.releaseIfIdle();
  worker.releaseIfIdle();
  assert(released == created && !worker.submit(job));
  std::cout << "PASS 200 catalog operations reuse one stack after further allocations fail\n";
  refuseCreation = false;
  assert(worker.submit(job));
  while (!job.done.load()) std::this_thread::yield();
  worker.releaseIfIdle();
  assert(created == 2 && released == 2 && completed == 201);
  std::cout << "PASS disconnect frees the stack once and a new session starts independently\n";
}
