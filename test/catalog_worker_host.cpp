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
  int64_t time = 0;
  progress.beginRequest();
  for (Phase stage : {Phase::Preparing, Phase::Joining, Phase::Tunnel, Phase::Resolving,
                      Phase::TLS, Phase::OpeningShelf, Phase::RequestingBook, Phase::Indexing}) {
    phase(stage);
    assert(!progress.update(true,false,time,-1,count));
    time += 5000;
    assert(!progress.update(true,false,time,-1,count));
  }
  assert(frames == 0);
  ProgressPaint warm;
  warm.beginRequest(Phase::OpeningShelf);
  phase(Phase::TLS);
  assert(!warm.update(false,true,0,-1,count));
  assert(!warm.update(false,true,2399,-1,count));
  assert(warm.update(false,true,2400,-1,count));
  warm.beginRequest();
  phase(Phase::Reading);
  assert(!warm.update(true,false,3000,612,count));
  warm.received(612);
  assert(!warm.update(true,false,8000,612,count));
  warm.beginRequest();
  phase(Phase::Reading);
  warm.received(24);
  assert(!warm.update(true,false,8000,612,count));
  assert(!warm.update(true,false,10399,612,count));
  assert(warm.update(true,false,10400,612,count));
  assert(!warm.update(true,false,13000,612,count));
  phase(Phase::Checking);
  assert(!warm.update(true,false,13100,-1,count));
  assert(warm.update(true,false,14000,-1,count));
  assert(!warm.update(true,false,16000,-1,count));
  std::cout << "PASS native radio stays quiet and only a genuinely slow shelf or check earns progress feedback\n";

  ProgressPaint book;
  book.presented(Phase::RequestingBook,0);
  book.beginRequest(Phase::RequestingBook);
  phase(Phase::Receiving);
  assert(!book.update(true,false,1000,2614,count));
  book.received(2614);
  assert(!book.update(true,false,5000,2614,count));
  book.beginRequest(Phase::RequestingBook);
  phase(Phase::Receiving);
  book.received(32);
  assert(!book.update(true,false,5000,2614,count));
  assert(!book.update(true,false,7999,2614,count));
  assert(book.update(true,false,8000,2614,count));
  assert(!book.update(true,false,12000,2614,count));
  std::cout << "PASS completed small EPUB suppresses its extra body frame while a stalled small EPUB reports bytes\n";

  ProgressPaint large;
  large.beginRequest();
  phase(Phase::Receiving);
  large.received(8192);
  assert(!large.update(true,false,0,-1,count));
  assert(large.update(true,false,900,-1,count));
  large.received(12288);
  assert(!large.update(true,false,3800,-1,count));
  large.received(81920);
  assert(large.update(true,false,3800,-1,count));
  large.received(163840);
  assert(!large.update(true,false,5000,-1,count));
  std::cout << "PASS unknown-length EPUB reports meaningful byte increments with a minimum panel interval\n";

  std::binary_semaphore painted(0), releasePanel(0), begin(0), joined(0);
  std::thread painter([&] {
    assert(large.update(true,false,5800,-1,[&](Phase, size_t) {
      painted.release();
      releasePanel.acquire();
      assert(phase() == Phase::Receiving);
    }));
  });
  painted.acquire();
  std::thread request([&] { begin.release(); large.beginRequest(); joined.release(); });
  begin.acquire();
  assert(!joined.try_acquire_for(std::chrono::milliseconds(10)));
  releasePanel.release();
  request.join();
  painter.join();
  assert(phase() == Phase::Joining && !large.update(true,false,8500,-1,count));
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
