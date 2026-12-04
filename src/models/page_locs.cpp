// Copyright (c) 2020 Guy Turcotte
//
// MIT License. Look at file licenses.txt for details.

#define __PAGE_LOCS__ 1
#include "models/page_locs.hpp"
#include "models/derived_cache.hpp"

#include "config.hpp"
#include "controllers/event_mgr.hpp"
#include "helpers/show_load_icon.hpp"
#include "models/page_locs_control.hpp"

#include "viewers/book_viewer.hpp"
#include "viewers/msg_viewer.hpp"
#include "viewers/page.hpp"

#if EPUB_LINUX_BUILD
  #include <chrono>
#else
  #include <esp_pthread.h>
#endif

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>
#include <fstream>
#include <ios>
#include <iostream>

#if EPUB_INKPLATE_BUILD
  QueueHandle_t PageLocs::mgrQueue{ nullptr };
#else
  #include <mqueue.h>
  mqd_t PageLocs::mgrQueue{ -1 };
#endif

/**
 * Initialize manager-side computation state and queues for a new document run.
 */
auto PageLocs::setupPagesComputation(EPubPtr &epub) -> bool {

  completed                   = false;
  aborted                     = false;
  controlTaskReadyToBeStopped = false;
  computationDone.store(false);

  #if EPUB_LINUX_BUILD
    mq_unlink("/mgr");

    mgrQueue = mq_open("/mgr", O_RDWR | O_CREAT, S_IRWXU, &mgrAttr);
    if (mgrQueue == -1) {
      LOG_E("Unable to open mgrQueue: {}", errno);
      return false;
    }

  #else
    esp_pthread_init();

    if (mgrQueue == nullptr) {
      mgrQueue = xQueueCreate(5, sizeof(QueueData));
      if (!mgrQueue) return false;
    } else {
      xQueueReset(mgrQueue);
    }

  #endif
  auto control = PageLocsControl::Make();
  if (!control || !control->setup(epub->getCurrentFilename(), epub.get())) return false;
  controlTask = std::move(control);
  return true;
}

/**
 * Stop control/retriever pipeline, wait for STOPPED, and flush deferred save.
 */
auto PageLocs::stopControlTask() -> void {

  if (isRunning()) {
    LOG_D("Sending STOP");
    #if EPUB_INKPLATE_BUILD
    // Admission of STOP must not depend on a free slot in a work queue.
    controlTask->requestStop();
    #else
    if (PageLocsControl::send({ .req = PageLocsControl::Req::STOP }) < 0) {
      LOG_E("stopControlTask: failed to send STOP");
      telemetry.queueSendFailures.fetch_add(1);
      telemetry.stopTaskFailures.fetch_add(1);
      // Cannot safely join the control thread if STOP was not delivered.
      // Leave the task running and let caller decide fallback behavior.
      return;
    }

    QueueData queueData;
    bool      stopped = false;

    // Hardening #3: Bounded wait with retries and timeout
    auto start_time = std::chrono::steady_clock::now();
    int  retry_count = 0;

    while (!stopped && retry_count < STOP_MAX_RETRIES) {
      // SHOW_IT("==> Waiting for STOPPED (retry {}/{})... <==", retry_count + 1, STOP_MAX_RETRIES);

      // Try to receive with bounded timeout
      if (receive(queueData, STOP_RETRY_TIMEOUT_MS)) {
        if (queueData.req == Req::STOPPED) {
          stopped = true;
          LOG_D("-> STOPPED received <-");
        } else if ((queueData.req == Req::PERCENT) || (queueData.req == Req::ASAP_READY)) {
          // Expected stale manager traffic while shutting down; ignore.
          LOG_D("Ignoring stale message type {} while waiting for STOPPED", (int)queueData.req);
        } else {
          LOG_W("Received unexpected message type: {}, discarding and retrying",
                (int)queueData.req);
          telemetry.stopTaskRetries++;
        }
      } else {
        // Timeout occurred
        LOG_W("STOP wait timeout (retry {}/{})", retry_count + 1, STOP_MAX_RETRIES);
        telemetry.stopTaskTimeouts++;
      }

      retry_count++;

      // Check hard limit
      auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start_time)
                        .count();
      if (elapsed_ms > STOP_TOTAL_TIMEOUT_MS && !stopped) {
        LOG_E("STOP hard timeout reached ({} ms) - forcefully terminating", elapsed_ms);
        telemetry.stopTaskFailures++;
        break;
      }
    }

    if (!stopped) {
      auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start_time)
                        .count();
      LOG_E("Failed to receive STOPPED message after {} retries, {} ms elapsed; waiting for worker exit",
            STOP_MAX_RETRIES, elapsed_ms);
      telemetry.stopTaskFailures++;
    }
    #endif
    LOG_D("Waiting for task exit...");
    controlTask->waitForExit();
    controlTask.reset();
    LOG_D("Control task cleaned up");
  }
  // Save after worker teardown so SD/FATFS file locks are released.
  if (pendingSave) {
    pendingSave = false;
    save(currentFilename);
  }

  controlTaskReadyToBeStopped = false;
}

/**
 * Return completed page count when available; otherwise request and return
 * current percentage from control task.
 */
auto PageLocs::getPageCountOrPercent() -> int16_t {
  if (isControlTaskReadyToBeStopped()) { stopControlTask(); }

  // LOG_I("getPageCountOrPercent: completed={} aborted={} controlTask={} itemsSet.size()={} "
  //       "itemCount={}",
  //       completed, aborted, controlTask ? "yes" : "no", static_cast<int>(itemsSet.size()),
  //       static_cast<int>(itemCount));

  if (completed) { return pageCount; }

  if (aborted) { return -1; }

  if (!controlTask) { return -1; }

  // Do not consume mgrQueue here while computation is in progress.
  // Navigation ASAP waits use the same queue; competing consumers can starve
  // correlated ASAP replies and cause avoidable navigation timeouts.
  {
    std::scoped_lock guard(mutex);
    if (itemCount <= 0) { return 0; }

    int16_t percent = static_cast<int16_t>((itemsSet.size() * 100) / itemCount);

    // LOG_I("Progress: {}%% ({}/{} items)", percent, static_cast<int>(itemsSet.size()),
    //       static_cast<int>(itemCount));

    if (percent < 0) { percent = 0; }
    if (percent > 99) { percent = 99; }
    return percent;
  }
}

/**
 * Entry point for switching to a new book context.
 */
auto PageLocs::startNewDocument(EPubPtr &epub, int16_t itemrefIndex) -> void {
  stopControlTask();

  currentFilename = epub->getCurrentFilename();
  checkForFormatChanges(epub, itemrefIndex, !load(currentFilename));
}

/**
 * Insert one computed page boundary into shared map/set under strict locking.
 */
auto PageLocs::insert(PageId &id, PageInfo &info) -> void {
  // LOG_I("Inserting page: PageId{itemref={} offset={}} PageInfo{size={} pageNumber={}}",
  //       id.itemrefIndex, id.offset, info.size, info.pageNumber);
  bool contentious = false;
  int  attempts     = 0;

  while (true) {
    if (mutex.try_lock_for(std::chrono::milliseconds(2))) {
      auto inserted = pagesMap.insert(std::make_pair(id, info));
      if (inserted.second) {
        itemsSet.insert(id.itemrefIndex);
        generatedPageEntryCount.fetch_add(1, std::memory_order_relaxed);
        telemetry.mapInsertions.fetch_add(1);
        pagesChanged.notify_all();
      }
      mutex.unlock();
      if (contentious) {
        telemetry.mapLockContentions.fetch_add(1);
      }
      break;
    }
    attempts++;
    contentious = (attempts > 1);
  }
}

/**
 * Lookup helper that triggers ASAP retrieval when data is missing and
 * computation is still active.
 */
auto PageLocs::checkAndFind(const PageId &pageId) -> PageLocs::PagesMap::iterator {
  if (pageId.itemrefIndex < 0) { return pagesMap.end(); }

  auto it = pagesMap.find(pageId);
  if (it != pagesMap.end() || completed || aborted || !controlTask) return it;
  prioritize(pageId.itemrefIndex);
  ++telemetry.asapRequestsSubmitted;
  // The caller already owns this mutex once. Temporarily release it while the
  // retriever inserts pages. Concurrent readers and the writer always lock the map.
  std::unique_lock<std::recursive_timed_mutex> lock(mutex,std::adopt_lock);
  bool changed = pagesChanged.wait_for(lock,std::chrono::seconds(8),[&] {
    return pagesMap.contains(pageId) || completed || aborted || finishedItems.contains(pageId.itemrefIndex);
  });
  lock.release();
  if (changed) ++telemetry.asapRepliesMatched;
  else ++telemetry.asapReplyTimeouts;
  return pagesMap.find(pageId);
}

/**
 * Resolve next navigable page from current page id, optionally stepping by
 * multiple pages and crossing item boundaries.
 */
auto PageLocs::getNextPageId(const PageId &pageId, int16_t count) -> const PageId * {
  if (isControlTaskReadyToBeStopped()) stopControlTask();
  std::scoped_lock guard(mutex);
  auto it = checkAndFind(pageId);
  if (it == pagesMap.end()) return nullptr;
  auto last = it;
  while (count > 0) {
    PageId next{it->first.itemrefIndex, it->first.offset + std::abs(it->second.size)};
    auto candidate = pagesMap.find(next);
    if (candidate == it || candidate == pagesMap.end()) {
      if (next.itemrefIndex + 1 >= itemCount) break;
      candidate = checkAndFind(PageId{int16_t(next.itemrefIndex + 1),0});
    }
    if (candidate == pagesMap.end()) break;
    it = candidate;
    if (it->second.size >= 0) { last = it; --count; }
  }
  return &last->first;
}

auto PageLocs::getPrevPageId(const PageId &pageId, int count) -> const PageId * {
  if (isControlTaskReadyToBeStopped()) stopControlTask();
  std::scoped_lock guard(mutex);
  auto it = checkAndFind(pageId);
  if (it == pagesMap.end()) return nullptr;
  auto last = it;
  while (count > 0) {
    const int16_t index = it->first.itemrefIndex;
    if (!it->first.offset) {
      if (index == 0 || checkAndFind(PageId{int16_t(index - 1),0}) == pagesMap.end()) break;
      it = pagesMap.lower_bound(PageId{index,0});
    }
    if (it == pagesMap.begin()) break;
    --it;
    if (it->second.size >= 0) { last = it; --count; }
  }
  return &last->first;
}

void PageLocs::itemComplete(int16_t spine) {
  std::scoped_lock guard(mutex);
  finishedItems.insert(spine);
  pagesChanged.notify_all();
}
void PageLocs::prioritize(int16_t spine) {
  if (controlTask && spine >= 0 && spine < itemCount) {
    PageLocsControl::send({.req = PageLocsControl::Req::GET_ASAP, .itemrefIndex = spine,
                           .correlationId = UINT32_MAX});
  }
}
PageLocs::Availability PageLocs::locateReady(PageId anchor, PageId &mapped) {
  std::scoped_lock guard(mutex);
  if (anchor.itemrefIndex < 0 || anchor.itemrefIndex >= itemCount || anchor.offset < 0) return Availability::Missing;
  auto end = pagesMap.upper_bound(anchor);
  if (end != pagesMap.begin()) {
    auto it = std::prev(end);
    if (it->first.itemrefIndex == anchor.itemrefIndex && it->second.size >= 0 &&
        (it->first.offset == anchor.offset || int64_t(anchor.offset) < int64_t(it->first.offset) + it->second.size)) {
      mapped = it->first;
      return Availability::Ready;
    }
  }
  return completed || aborted || finishedItems.contains(anchor.itemrefIndex) ? Availability::Missing : Availability::Waiting;
}
PageLocs::Availability PageLocs::locateForOpen(PageId anchor,PageId &mapped,int16_t &wanted) {
  std::scoped_lock guard(mutex);
  wanted=anchor.itemrefIndex;
  const auto result=locateReady(anchor,mapped);
  if (result==Availability::Ready) return result;
  auto end=pagesMap.upper_bound(anchor);
  if (end==pagesMap.begin()) return result;
  const auto hidden=std::prev(end);
  if (hidden->first.itemrefIndex!=anchor.itemrefIndex || hidden->second.size>=0 ||
      int64_t(anchor.offset)>=int64_t(hidden->first.offset)-hidden->second.size) return result;
  // A source passage may be hidden by the current style, including an image-only opening.
  // Keep its logical anchor while displaying the next available reading page.
  auto next=turnReady(hidden->first,1,mapped,wanted);
  if (next==Availability::Waiting || (next==Availability::Ready && !(mapped==hidden->first))) return next;
  next=turnReady(hidden->first,-1,mapped,wanted);
  return next==Availability::Ready && mapped==hidden->first ? Availability::Missing : next;
}
PageLocs::Availability PageLocs::turnReady(PageId from, int steps, PageId &to, int16_t &wanted) {
  std::scoped_lock guard(mutex);
  auto it = pagesMap.find(from);
  if (it == pagesMap.end()) return Availability::Missing;
  to = from;
  while (steps != 0) {
    int16_t index = it->first.itemrefIndex;
    if (steps > 0) {
      PageId expected{index, int32_t(int64_t(it->first.offset) + std::abs(it->second.size))};
      auto next = pagesMap.find(expected);
      if (next == it || next == pagesMap.end()) {
        if (!completed && !finishedItems.contains(index)) { wanted=index; return Availability::Waiting; }
        if (index + 1 >= itemCount) break;
        wanted = index + 1;
        next = pagesMap.find({wanted,0});
        if (next == pagesMap.end()) return completed || aborted ? Availability::Missing : Availability::Waiting;
      }
      it = next;
      if (it->second.size >= 0) { to = it->first; --steps; }
    } else {
      if (!it->first.offset) {
        if (!index) break;
        wanted = index - 1;
        if (!completed && !finishedItems.contains(wanted)) return Availability::Waiting;
      }
      if (it == pagesMap.begin()) break;
      --it;
      if (it->second.size >= 0) { to = it->first; ++steps; }
    }
  }
  return Availability::Ready;
}
bool PageLocs::atOrdinal(int oneBased, PageId &target) {
  if (isControlTaskReadyToBeStopped()) stopControlTask();
  std::scoped_lock guard(mutex);
  if (!completed || oneBased < 1 || oneBased > pageCount) return false;
  for (const auto &[id, info] : pagesMap) {
    if (info.size >= 0 && info.pageNumber == oneBased - 1) { target = id; return true; }
  }
  return false;
}

/**
 * Resolve the page entry containing a specific item offset.
 */
auto PageLocs::getPageId(const PageId &pageId) -> const PageId * {

  if (isControlTaskReadyToBeStopped()) { stopControlTask(); }

  {
    std::scoped_lock   guard(mutex);

    PagesMap::iterator it     = checkAndFind(PageId(pageId.itemrefIndex, 0));
    PagesMap::iterator result = pagesMap.end();
    while ((it != pagesMap.end()) && (it->first.itemrefIndex == pageId.itemrefIndex)) {
      if ((it->first.offset == pageId.offset) ||
          ((it->first.offset < pageId.offset) &&
           ((it->first.offset + abs(it->second.size)) > pageId.offset))) {
        result = it;
        break;
      }
      ++it;
    }
    return (result == pagesMap.end()) ? nullptr : &result->first;
  }
}

/**
 * Finalize successful computation state, number pages, and mark deferred save.
 */
auto PageLocs::computationCompleted() -> void {
  std::scoped_lock guard(mutex);

  if (!completed) {
    int16_t pageNbr = 0;
    for (auto &entry : pagesMap) {
      if (entry.second.size >= 0) { entry.second.pageNumber = pageNbr++; }
    }

    pageCount = pageNbr;

    // Defer the save until stopControlTask() after control/retriever shutdown.
    pendingSave = true;

    // show();

    completed                   = true;
    controlTaskReadyToBeStopped = true;
    computationDone.store(true);
    pagesChanged.notify_all();

    // This cannot be done here!!!!
    // epub->toc->save(currentFilename);

    eventMgr.setStayOn(false);

    // #if EPUB_INKPLATE_BUILD && (LOG_LOCAL_LEVEL == ESP_LOG_VERBOSE)
    //   ESP::show_heaps_info();
    //   RetrieveQueueData retrieve_queue_data = {
    //     .req = RetrieveReq::SHOW_HEAP,
    //     .itemrefIndex = 0
    //   };
    //   LOG_D("Sending SHOW_HEAP to Retriever");
    //   QUEUE_SEND(retrieve_queue, retrieve_queue_data, 0);
    // #endif
  }
}

/**
 * Mark computation as aborted and notify user-facing layer with reason.
 */
auto PageLocs::computationAborted(std::string reason) -> void {
  LOG_W("Pagination stopped: {}",reason);
  std::scoped_lock guard(mutex);
  controlTaskReadyToBeStopped = true;
  aborted                     = true;
  pagesChanged.notify_all();
  completed                   = true;
  pendingSave                 = false;

  eventMgr.setStayOn(false);
}

#if DEBUGGING
  auto PageLocs::show() -> void {
    std::cout << "----- Page Locations -----" << std::endl;
    for (auto &entry : pagesMap) {
      std::cout << " idx: " << entry.first.itemrefIndex << " off: " << entry.first.offset
                << " siz: " << entry.second.size << " pg: " << entry.second.pageNumber << std::endl;
    }
    std::cout << "----- End Page Locations -----" << std::endl;
  }
#endif

/**
 * @brief Checks if page locations need to be recalculated due to format changes or missing TOC
 *
 * This method determines whether page locations should be recomputed by comparing the current
 * format parameters with those stored in the epub, or if forced recalculation is requested.
 * If recalculation is needed, it stops any existing control task, clears current page locations,
 * sets up new page computation, and initiates a new document processing task.
 *
 * @param epub Reference to the EPub object containing the document and format parameters
 * @param itemrefIndex Index of the current item reference in the epub manifest
 * @param force If true, forces recalculation regardless of format parameter changes
 *
 * @note This method will also trigger recalculation if no control task is running and
 *       no table of contents exists for the current filename
 * @note Sets the event manager to stay on during the recalculation process
 */
auto PageLocs::checkForFormatChanges(EPubPtr &epub, int16_t itemrefIndex, bool force) -> void {
  // Keep the target filename in sync even when callers invoke this directly
  // (without going through startNewDocument).
  currentFilename = epub->getCurrentFilename();
  itemCount       = epub->getItemCount();

  if (force ||
      (memcmp(epub->getBookFormatParams(), &currentFormatParams, sizeof(currentFormatParams)) !=
       0) ||
      (!controlTask && !TOC::exists(epub->getCurrentFilename(),epub->getEditionDigest()))) {

    showLoadIcon(Dim(500, 500));

    LOG_D("==> Page locations recalc. <==");

    stopControlTask();

    if (isRunning()) {
      LOG_E("Unable to stop existing control task. Aborting page locations computation.");
      return;
    }

    clear();

    epub->getFonts().clearGlyphCaches();

    if (!setupPagesComputation(epub)) {
      computationAborted("Unable to start pagination workers");
      return;
    }

    currentFormatParams = *epub->getBookFormatParams();

    LOG_D("Starting page locations computation for itemref index {} with format params: ident={}, "
          "orientation={}, "
          "showTitle={}, showPictures={}, fontSize={}, useFontsInBook={}, font={}",
          itemrefIndex, currentFormatParams.ident, currentFormatParams.orientation,
          currentFormatParams.showTitle, currentFormatParams.showPictures,
          currentFormatParams.fontSize, currentFormatParams.useFontsInBook,
          currentFormatParams.font);

    // SHOW_IT("startNewDocument: Sending START_DOCUMENT");
    if (PageLocsControl::send({ .req          = PageLocsControl::Req::START_DOCUMENT,
                                .itemrefIndex = itemrefIndex,
                                .itemrefCount = epub->getItemCount() }) < 0) {
      LOG_E("checkForFormatChanges: failed to send START_DOCUMENT");
      telemetry.queueSendFailures.fetch_add(1);
      stopControlTask();
      computationAborted("Unable to start document pagination");
      return;
    }

    eventMgr.setStayOn(true);
  }
}

/**
 * Load persisted page locations and associated format metadata from .locs file.
 */
namespace {
void crcBytes(uint32_t &crc, const void *data, size_t length) {
  auto bytes = static_cast<const uint8_t *>(data);
  for (size_t i = 0; i < length; ++i) {
    crc ^= bytes[i];
    for (int j = 0; j < 8; ++j) crc = (crc >> 1) ^ (0xedb88320u & (0u-(crc & 1u)));
  }
}

}
auto PageLocs::load(const std::string &epubFilename) -> bool {
  const auto name = epubFilename.substr(0,epubFilename.find_last_of('.')) + ".locs";
  FILE *file = std::fopen(name.c_str(),"rb");
  if (!file && errno == ENOENT) file = std::fopen((name + ".bak").c_str(),"rb");
  if (!file) return false;
  uint32_t crc = UINT32_MAX, expected{};
  auto read = [&](auto &value) {
    if (std::fread(&value,1,sizeof(value),file) != sizeof(value)) return false;
    crcBytes(crc,&value,sizeof(value));
    return true;
  };
  int8_t version{};
  int16_t entries{}, visible{};
  EPub::BookFormatParams format{};
  bool ok = read(version) && version == LOCS_FILE_VERSION && read(format) && read(entries) && entries > 0;
  clear();
  PageCompare before;
  PageId previous{};
  for (int i = 0; ok && i < entries; ++i) {
    PageId id;
    PageInfo info;
    ok = read(id.itemrefIndex) && read(id.offset) && read(info.size) &&
         id.itemrefIndex >= 0 && id.offset >= 0 && info.size && info.size != INT32_MIN &&
         int64_t(id.offset) + std::abs(info.size) <= INT32_MAX && (i == 0 || before(previous,id));
    if (ok) {
      previous = id;
      info.pageNumber = info.size > 0 ? visible++ : -1;
      insert(id,info);
    }
  }
  ok = ok && visible && std::fread(&expected,1,sizeof(expected),file) == sizeof(expected) &&
       expected == ~crc && std::fgetc(file) == EOF && !std::ferror(file);
  if (std::fclose(file)) ok = false;
  if (!ok) { clear(); return false; }
  currentFormatParams = format;
  pageCount = visible;
  completed = true;
  computationDone.store(true);
  return true;
}

auto PageLocs::save(const std::string &epubFilename) -> bool {
  if (pagesMap.empty() || pagesMap.size() > INT16_MAX) return false;
  const auto name = epubFilename.substr(0,epubFilename.find_last_of('.')) + ".locs";
  const auto pending = name + ".new";
  FILE *file = std::fopen(pending.c_str(),"wb");
  if (!file) return false;
  uint32_t crc = UINT32_MAX;
  auto write = [&](const auto &value) {
    crcBytes(crc,&value,sizeof(value));
    return std::fwrite(&value,1,sizeof(value),file) == sizeof(value);
  };
  int16_t count = pagesMap.size();
  bool ok = write(LOCS_FILE_VERSION) && write(currentFormatParams) && write(count);
  for (const auto &[id,info] : pagesMap) {
    if (!(ok = ok && write(id.itemrefIndex) && write(id.offset) && write(info.size))) break;
  }
  crc = ~crc;
  ok = ok && std::fwrite(&crc,1,sizeof(crc),file) == sizeof(crc) && !std::fflush(file) && !fsync(fileno(file));
  if (std::fclose(file)) ok = false;
  if (!ok) return false;
  return DerivedCache::publishCache(pending,name);
}
