// Copyright (c) 2020 Guy Turcotte
//
// MIT License. Look at file licenses.txt for details.

#define __SIMPLE_DB__ 1
#include "simple_db.hpp"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstring>
#include <unistd.h>
#include <inttypes.h>
#include <iostream>
#include <sys/stat.h>

// ---------------------------------------------------------------------------
// DMA-safe I/O helpers
// ---------------------------------------------------------------------------
#if EPUB_INKPLATE_BUILD
  #include "esp_heap_caps.h"
  #include "esp_memory_utils.h"
  // Cover bitmaps can be 50KB+; allocate a fixed bounce buffer and chunk the I/O
  // rather than trying to heap_caps_malloc the full record size at once.
  static constexpr size_t DMA_BOUNCE_SIZE = 4096;
  static auto fread_dma(void *dest, size_t elemSize, size_t count, FILE *f) -> size_t {
    if (esp_ptr_dma_capable(dest)) { return fread(dest, elemSize, count, f); }
    void *tmp = heap_caps_malloc(DMA_BOUNCE_SIZE, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (tmp == nullptr) { return 0; }
    size_t   remaining = elemSize * count;
    uint8_t *d       = static_cast<uint8_t *>(dest);
    while (remaining > 0) {
      size_t chunk = remaining < DMA_BOUNCE_SIZE ? remaining : DMA_BOUNCE_SIZE;
      if (fread(tmp, 1, chunk, f) != chunk) {
        heap_caps_free(tmp);
        return 0;
      }
      std::memcpy(d, tmp, chunk);
      d += chunk;
      remaining -= chunk;
    }
    heap_caps_free(tmp);
    return count;
  }
  static auto fwrite_dma(const void *src, size_t elemSize, size_t count, FILE *f) -> size_t {
    if (esp_ptr_dma_capable(src)) { return fwrite(src, elemSize, count, f); }
    void *tmp = heap_caps_malloc(DMA_BOUNCE_SIZE, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (tmp == nullptr) { return 0; }
    size_t         remaining = elemSize * count;
    const uint8_t *s = static_cast<const uint8_t *>(src);
    while (remaining > 0) {
      size_t chunk = remaining < DMA_BOUNCE_SIZE ? remaining : DMA_BOUNCE_SIZE;
      std::memcpy(tmp, s, chunk);
      if (fwrite(tmp, 1, chunk, f) != chunk) {
        heap_caps_free(tmp);
        return 0;
      }
      s += chunk;
      remaining -= chunk;
    }
    heap_caps_free(tmp);
    return count;
  }
#else
  static auto fread_dma(void *dest, size_t elemSize, size_t count, FILE *f) -> size_t {
    return fread(dest, elemSize, count, f);
  }
  static auto fwrite_dma(const void *src, size_t elemSize, size_t count, FILE *f) -> size_t {
    return fwrite(src, elemSize, count, f);
  }
#endif

auto SimpleDB::open(const HimemString &filename) -> bool {
  std::scoped_lock guard(mutex);
  LOG_D("Opening database file: {}", filename);

  if (dbIsOpen) {
    fclose(dbFile);
    dbIsOpen = false;
  }

  dbFile = fopen(filename.c_str(), "r+");
  if (!dbFile) return errno == ENOENT && create(filename);

  recordCount = 0;
  struct stat info;
  if (fstat(fileno(dbFile), &info) != 0 || info.st_size < 0 || info.st_size > INT32_MAX) {
    fclose(dbFile);
    return false;
  }
  fileSize = info.st_size;
  uint32_t offset = 0;
  while (offset < fileSize) {
    uint32_t size;
    if (recordCount == MAX_RECORD_COUNT || fileSize - offset < sizeof(size) ||
        fread(&size, sizeof(size), 1, dbFile) != 1 ||
        size > fileSize - offset - sizeof(size) || fseek(dbFile, size, SEEK_CUR) != 0) {
      fclose(dbFile);
      recordCount = 0;
      LOG_E("Invalid database record");
      return false;
    }
    recordOffset[recordCount] = offset;
    isDeleted[recordCount++] = false;
    offset += sizeof(size) + size;
  }
  dbIsOpen = true;
  someRecordsDeleted = false;
  currentRecordIdx = 0;
  return true;
}

auto SimpleDB::create(const HimemString &filename) -> bool {
  std::scoped_lock guard(mutex);
  LOG_D("Creating database file: {}", filename);
  if (dbIsOpen) {
    fclose(dbFile);
    dbIsOpen = false;
  }

  if ((dbFile = fopen(filename.c_str(), "w+")) == nullptr) { return false; }

  dbIsOpen           = true;
  someRecordsDeleted = false;
  currentRecordIdx   = 0;
  recordCount        = 0;
  fileSize           = 0;

  return true;
}

auto SimpleDB::close() -> void {
  std::scoped_lock guard(mutex);
  if (dbIsOpen) {
    dbIsOpen = false;
    fclose(dbFile);
  }
}

bool SimpleDB::sync() {
  std::scoped_lock guard(mutex);
  return dbIsOpen && fflush(dbFile) == 0 && fsync(fileno(dbFile)) == 0;
}

bool SimpleDB::snapshot(const std::string &destination) {
  std::scoped_lock guard(mutex);
  if (!sync()) return false;
  const long cursor = ftell(dbFile);
  if (cursor < 0 || fseek(dbFile, 0, SEEK_SET)) return false;
  FILE *copy = fopen(destination.c_str(), "wb");
  bool ok = copy != nullptr;
  uint8_t buffer[1024];
  for (uint32_t remaining = fileSize; ok && remaining;) {
    const size_t n = std::min<size_t>(remaining, sizeof(buffer));
    ok = fread_dma(buffer, 1, n, dbFile) == n && fwrite_dma(buffer, 1, n, copy) == n;
    remaining -= n;
  }
  if (copy) {
    if (fflush(copy) || fsync(fileno(copy))) ok = false;
    if (fclose(copy)) ok = false;
  }
  clearerr(dbFile);
  return fseek(dbFile, cursor, SEEK_SET) == 0 && ok;
}

auto SimpleDB::addRecord(void *record, int32_t size) -> bool {
  std::scoped_lock guard(mutex);
  LOG_D("Adding record of size {}", size);

  if (!dbIsOpen || recordCount >= MAX_RECORD_COUNT || size < 0 ||
      uint64_t(fileSize) + sizeof(size) + size > INT32_MAX) return false;
  if (fseek(dbFile, 0, SEEK_END) || ftell(dbFile) != static_cast<long>(fileSize)) return false;
  if (fwrite(&size, sizeof(size), 1, dbFile) != 1 ||
      (size && fwrite_dma(record, size, 1, dbFile) != 1) || fflush(dbFile) != 0) {
    // Discard a partially written tail before the next scan. Only published
    // entries (ending at fileSize) are visible to the in-memory index.
    fflush(dbFile);
    clearerr(dbFile);
    if (ftruncate(fileno(dbFile), fileSize) != 0 || fseek(dbFile, fileSize, SEEK_SET) != 0)
      close();
    return false;
  }
  recordOffset[recordCount] = fileSize;
  isDeleted[recordCount++] = false;
  fileSize += sizeof(int32_t) + size;
  return true;
}

auto SimpleDB::getRecord(void *record, int32_t size) -> bool {
  std::scoped_lock guard(mutex);
  // LOG_D("Reading record of size {}", size);

  if (!dbIsOpen || size <= 0 || size > getRecordSize()) return false;
  if (fseek(dbFile, recordOffset[currentRecordIdx] + sizeof(int32_t), SEEK_SET)) { return false; }
  if (fread_dma(record, size, 1, dbFile) != 1) { return false; }
  return true;
}

auto SimpleDB::getPartialRecord(void *record, int32_t size, int32_t offset) -> bool {
  std::scoped_lock guard(mutex);
  // LOG_D("Reading partial record of size {} at offset {}", size, offset);

  if (!dbIsOpen || size <= 0 || offset < 0 || size > getRecordSize() - offset) return false;
  if (fseek(dbFile, recordOffset[currentRecordIdx] + sizeof(int32_t) + offset, SEEK_SET)) {
    return false;
  }
  if (fread_dma(record, size, 1, dbFile) != 1) { return false; }
  return true;
}

auto SimpleDB::show() -> void {
  std::scoped_lock guard(mutex);
  if (dbIsOpen) {
    std::cout << "===== Database content: ====" << std::endl;
    std::cout << "Record count: " << recordCount << std::endl;

    for (int16_t idx = 0; idx < recordCount; idx++) {
      std::cout << idx << ":"
                << " offset: " << recordOffset[idx]
                << " size: " << recordOffset[idx + 1] - recordOffset[idx] - sizeof(int32_t)
                << (isDeleted[idx] ? " DELETED" : "") << std::endl;
    }

    std::cout << "===== End of database =====" << std::endl;
  }
}
