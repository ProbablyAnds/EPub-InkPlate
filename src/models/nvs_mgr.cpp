#if EPUB_INKPLATE_BUILD

  #define __NVS_MGR__ 1
  #include "models/nvs_mgr.hpp"
  #include "models/books_dir.hpp"
  #include "reader_paths.hpp"
  #include <algorithm>
  #include <charconv>
  #include <array>
  #include <cstring>
  namespace {
  // The old namespace is immutable after upgrade. A fresh card cannot acquire
  // another edition's position from the new bounded cache via a basename hit.
  using Legacy = std::map<uint32_t,std::pair<uint32_t,NVSMgr::NVSData>>;
  Legacy legacyRecords() {
    Legacy rows;
    nvs_handle_t handle;
    if (nvs_open("EPUB-InkPlate",NVS_READONLY,&handle) != ESP_OK) return rows;
    nvs_iterator_t it = nullptr;
    auto res = nvs_entry_find("nvs","EPUB-InkPlate",NVS_TYPE_U32,&it);
    while (res == ESP_OK) {
      nvs_entry_info_t info;
      nvs_entry_info(it,&info);
      if (!std::strncmp(info.key,"ID_",3)) {
        uint32_t index{}, id{};
        const auto *end = info.key + std::strlen(info.key);
        const auto parsed = std::from_chars(info.key + 3,end,index);
        uint64_t bytes{};
        if (parsed.ec == std::errc{} && parsed.ptr == end &&
            nvs_get_u32(handle,info.key,&id) == ESP_OK &&
            nvs_get_u64(handle,("DATA_" + std::to_string(index)).c_str(),&bytes) == ESP_OK) {
          NVSMgr::NVSData location{};
          static_assert(sizeof(location) == sizeof(bytes));
          std::memcpy(&location,&bytes,sizeof(bytes));
          if (location.offset >= 0 && location.itemrefIndex >= 0) rows[index] = {id,location};
        }
      }
      res = nvs_entry_next(&it);
    }
    nvs_release_iterator(it);
    nvs_close(handle);
    return rows;
  }
  }
  bool NVSMgr::getLegacyLocation(uint32_t id, NVSData &location) {
    #if INKPLATE_6PLUS
      if (ReaderPaths::fixtureProfile) return false;
    #endif
    auto rows = legacyRecords();
    for (auto it = rows.rbegin(); it != rows.rend(); ++it) {
      if (it->second.first == id) { location = it->second.second; return true; }
    }
    return false;
  }
  std::vector<std::pair<uint32_t,NVSMgr::NVSData>> NVSMgr::legacyRecentBooks() {
    std::vector<std::pair<uint32_t,NVSData>> recent;
    #if INKPLATE_6PLUS
      if (ReaderPaths::fixtureProfile) return recent;
    #endif
    const auto saved = legacyRecords();
    for (auto i=saved.rbegin(); i!=saved.rend() && recent.size()<MAX_ENTRIES; ++i) {
      if (std::none_of(recent.begin(),recent.end(),[&](const auto &row){return row.first==i->second.first;}))
        recent.push_back(i->second);
    }
    return recent;
  }
  auto NVSMgr::setup(bool forceErase) -> bool {
    initialized = false;
    nextIdx = 0;
    trackList.clear();
    #if INKPLATE_6PLUS
      nameSpace = ReaderPaths::fixtureProfile ? "rr-fixture-v1" : "rr-book-cache";
    #endif

    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
      LOG_E("Cannot initialize reading state: {}", esp_err_to_name(err));
      return false;
    }
    if ((err = nvs_open(nameSpace, NVS_READWRITE, &nvsHandle)) == ESP_OK) {
      if (forceErase && ((err = nvs_erase_all(nvsHandle)) != ESP_OK ||
                         (err = nvs_commit(nvsHandle)) != ESP_OK)) {
        nvs_close(nvsHandle);
        return false;
      }
      err = nvs_get_u32(nvsHandle, "NEXT_IDX", &nextIdx);
      if (err == ESP_ERR_NVS_NOT_FOUND) {
        nextIdx = 0;
        err = nvs_set_u32(nvsHandle, "NEXT_IDX", nextIdx);
        if (err == ESP_OK) err = nvs_commit(nvsHandle);
      }
      initialized = err == ESP_OK;

      if (initialized) {
        #if INKPLATE_6PLUS
          if (!ReaderPaths::fixtureProfile && !forceErase) {
            uint8_t copied{};
            if (nvs_get_u8(nvsHandle,"OLD_COPIED",&copied) == ESP_ERR_NVS_NOT_FOUND) {
              // Publish the marker only after an idempotent copy of every complete old pair.
              // Preserve the original keys and indices for rr2 rollback.
              const auto rows = legacyRecords();
              bool ok = true;
              for (const auto &[index,row] : rows) {
                uint64_t bytes;
                std::memcpy(&bytes,&row.second,sizeof(bytes));
                if (nvs_set_u64(nvsHandle,bldKey("DATA_",index).c_str(),bytes) != ESP_OK ||
                    nvs_set_u32(nvsHandle,bldKey("ID_",index).c_str(),row.first) != ESP_OK) { ok = false; break; }
              }
              if (!ok || nvs_commit(nvsHandle) != ESP_OK || nvs_set_u8(nvsHandle,"OLD_COPIED",1) != ESP_OK ||
                  nvs_commit(nvsHandle) != ESP_OK) { nvs_close(nvsHandle); return false; }
            }
          }
        #endif
        nvs_iterator_t it = nullptr;
        esp_err_t      res = nvs_entry_find(PARTITION_NAME, nameSpace, NVS_TYPE_ANY, &it);
        while (res == ESP_OK) {
          nvs_entry_info_t info;
          nvs_entry_info(it, &info);
          if (strncmp(info.key, "ID_", 3) == 0) {
            uint32_t index{}, id{};
            const char *end = info.key + strlen(info.key);
            const auto parsed = std::from_chars(info.key + 3, end, index);
            if (parsed.ec == std::errc{} && parsed.ptr == end &&
                nvs_get_u32(nvsHandle, info.key, &id) == ESP_OK) {
              NVSData data;
              if (retrieve(index, data)) trackList[index] = id;
            }
          }
          res = nvs_entry_next(&it);
        };
        nvs_release_iterator(it);
        if (res != ESP_ERR_NVS_NOT_FOUND) initialized = false;
        if (initialized && !trackList.empty()) {
          // Recover an append interrupted after its ID became visible.
          const auto newest = trackList.rbegin()->first;
          if (newest >= nextIdx) nextIdx = newest == UINT32_MAX ? newest : newest + 1;
          trimHistory();
        }
      }
      nvs_close(nvsHandle);
    } else {
      LOG_E("Unable to access nvs: {}.", esp_err_to_name(err));
    }

    #if 0 //DEBUGGING
      show();
    #endif

    return initialized;
  }

  auto NVSMgr::saveLocation(uint32_t id, const NVSData &nvsData) -> bool {
    if (!initialized) { return false; }

    if (nvs_open(nameSpace, NVS_READWRITE, &nvsHandle) != ESP_OK) return false;
    SavedData saved{};
    saved.nvsData = nvsData;
    bool result;
    if (!trackList.empty() && trackList.rbegin()->second == id) {
      // Updating the newest book leaves recency unchanged. NVS replaces a
      // single scalar atomically, retaining its previous value on failure.
      const std::string key = bldKey("DATA_", trackList.rbegin()->first);
      uint64_t old{};
      result = nvs_get_u64(nvsHandle, key.c_str(), &old) == ESP_OK && old == saved.data;
      if (!result) result = nvs_set_u64(nvsHandle, key.c_str(), saved.data) == ESP_OK &&
                            nvs_commit(nvsHandle) == ESP_OK;
    } else {
      result = append(id, saved);
    }
    nvs_close(nvsHandle);
    return result;
  }

  bool NVSMgr::readingStateFingerprint(uint32_t &hash) {
    if (!initialized || nvs_open(nameSpace, NVS_READONLY, &nvsHandle) != ESP_OK) return false;
    auto mix = [&](const void *bytes, size_t size) {
      const auto *data = static_cast<const uint8_t *>(bytes);
      while (size--) hash = (hash ^ *data++) * 16777619u;
    };
    bool ok = true;
    for (const auto &[index, id] : trackList) {
      NVSData location;
      if (!retrieve(index, location)) { ok = false; break; }
      mix(&id, sizeof(id));
      mix(&location, sizeof(location));
    }
    nvs_close(nvsHandle);
    return ok;
  }

  auto NVSMgr::getLast(uint32_t &id, NVSData &nvsData) -> bool {
    if (!initialized) { return false; }

    bool                        found = false;
    esp_err_t                   err;

    TrackList::reverse_iterator it = trackList.rbegin();

    if (it != trackList.rend()) {
      id = it->second;

      if ((err = nvs_open(nameSpace, NVS_READONLY, &nvsHandle)) == ESP_OK) {
        found = retrieve(it->first, nvsData);
        nvs_close(nvsHandle);
      } else {
        LOG_E("Unable to open NVS: {}", esp_err_to_name(err));
      }
    }
    return found;
  }

  auto NVSMgr::getLocation(uint32_t id, NVSData &nvsData) -> bool {
    if (!initialized) { return false; }

    esp_err_t err;
    uint32_t  index;
    bool      found = false;

    if ((err = nvs_open(nameSpace, NVS_READONLY, &nvsHandle)) == ESP_OK) {
      if (findId(id, index)) {
        found = retrieve(index, nvsData);
      }
      nvs_close(nvsHandle);
    } else {
      LOG_E("Unable to open NVS: {}", esp_err_to_name(err));
    }

    return found;
  }

  auto NVSMgr::erase(uint32_t id) -> bool {
    if (!initialized) { return false; }

    esp_err_t err;
    uint32_t  index;

    if ((err = nvs_open(nameSpace, NVS_READWRITE, &nvsHandle)) == ESP_OK) {
      if (findId(id, index)) {
        const bool removed = remove(index);
        bool saved = removed && nvs_commit(nvsHandle) == ESP_OK;
        if (saved) {
          trackList.erase(index);
          booksDir.setTrackOrder(id, -1);
        }
        nvs_close(nvsHandle);
        return saved;
      }
      nvs_close(nvsHandle);
    } else {
      LOG_E("Unable to open NVS: {}", esp_err_to_name(err));
    }
    return false;
  }

  auto NVSMgr::idExists(uint32_t id) -> bool {
    for (auto &e : trackList) {
      if (e.second == id) {
        return true;
      }
    }
    return false;
  }

  auto NVSMgr::retrieve(uint32_t index, NVSData &nvsData) -> bool {
    std::string key = bldKey("DATA_", index);
    SavedData   savedData;

    if (nvs_get_u64(nvsHandle, key.c_str(), &savedData.data) == ESP_OK) {
      nvsData = savedData.nvsData;
      return true;
    }

    return false;
  }

  bool NVSMgr::append(uint32_t id, const SavedData &saved) {
    if (nextIdx == UINT32_MAX) return false;
    const uint32_t index = nextIdx;
    const auto idKey = bldKey("ID_", index);
    const auto dataKey = bldKey("DATA_", index);
    // The ID publishes the record. A reset before publication leaves a
    // replaceable, unreferenced payload; the older valid position survives.
    if (nvs_set_u64(nvsHandle, dataKey.c_str(), saved.data) != ESP_OK) return false;
    if (nvs_set_u32(nvsHandle, idKey.c_str(), id) != ESP_OK) {
      nvs_erase_key(nvsHandle, dataKey.c_str());
      return false;
    }
    if (nvs_set_u32(nvsHandle, "NEXT_IDX", index + 1) != ESP_OK || nvs_commit(nvsHandle) != ESP_OK) {
      remove(index);
      nvs_commit(nvsHandle);
      return false;
    }
    nextIdx = index + 1;
    trackList.emplace(index, id);
    trimHistory();
    return true;
  }

  void NVSMgr::trimHistory() {
    std::array<uint32_t, MAX_ENTRIES> kept{};
    size_t count = 0;
    // Erasing from an ordered map can invalidate reverse iterators. Walk
    // backward using the forward iterator immediately after the next record.
    auto next = trackList.end();
    bool removed = false;
    while (next != trackList.begin()) {
      const auto it = std::prev(next);
      const auto id = it->second;
      const auto end = kept.begin() + count;
      const bool duplicate = std::find(kept.begin(), end, id) != end;
      if (duplicate || count == kept.size()) {
        // Old keys after a power cut are harmless. Startup repeats this pass.
        if (!remove(it->first)) LOG_E("Unable to discard obsolete reading-state entry");
        if (!duplicate) booksDir.setTrackOrder(id, -1);
        next = trackList.erase(it);
        removed = true;
      } else {
        kept[count++] = id;
        next = it;
      }
    }
    if (removed && nvs_commit(nvsHandle) != ESP_OK) LOG_E("Unable to commit reading history cleanup");
    for (size_t i = 0; i < count; ++i) booksDir.setTrackOrder(kept[i], i);
  }

  bool NVSMgr::remove(uint32_t index) {
    const auto erase = [&](const std::string &key) {
      const auto err = nvs_erase_key(nvsHandle, key.c_str());
      return err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND;
    };
    return erase(bldKey("ID_", index)) && erase(bldKey("DATA_", index));
  }

  auto NVSMgr::findId(uint32_t id, uint32_t &index) -> bool {
    for (auto &e : trackList) {
      if (e.second == id) {
        index = e.first;
        return true;
      }
    }

    return false;
  }

  auto NVSMgr::getPos(uint32_t id) -> int8_t {
    int8_t pos = 0;
    bool   found = false;

    for (TrackList::reverse_iterator rit = trackList.rbegin(); rit != trackList.rend();
         ++rit, ++pos) {
      if (rit->second == id) {
        found = true;
        break;
      }
    }

    return found ? pos : -1;
  }

  #if 0 //DEBUGGING
    void
    NVSMgr::show()
    {
      nvs_stats_t nvsStats;
      nvs_get_stats(NULL, &nvsStats);

      std::cout << "===== NVS Info =====" << std::endl
                << "Stats:" << std::endl
                << "    UsedEntries: " << nvsStats.used_entries  << std::endl
                << "    FreeEntries: " << nvsStats.free_entries  << std::endl
                << "    AllEntries: "  << nvsStats.total_entries << std::endl;

      nvs_iterator_t it = nvs_entry_find(PARTITION_NAME, nameSpace, NVS_TYPE_ANY);
      std::cout << "Content:" << std::endl;
      while (it != NULL) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        it = nvs_entry_next(it);
        std::cout << "    key: "  << info.key
                  <<    " type: " << info.type << std::endl;
      };
      nvs_release_iterator(it);

      std::cout << nameSpace << ":" << std::endl;
      if (nvs_open(nameSpace, NVS_READONLY, &nvsHandle) == ESP_OK) {
        uint32_t index;
        if (nvs_get_u32(nvsHandle, "NEXT_IDX", &index) == ESP_OK) {
          std::cout << "  NEXT_IDX: " << index << std::endl;
        }

        SavedData sData;

        std::cout << "  Track count: " << trackList.size() << std::endl;

        for (TrackList::reverse_iterator rit = trackList.rbegin();
             rit != trackList.rend();
             ++rit) {
          std::string key = bldKey("ID_", rit->first);
          uint32_t    id;
          if (nvs_get_u32(nvsHandle, key.c_str(), &id) == ESP_OK) {
            std::cout << "  " << key << ": " << rit->second << std::endl;
            if (id != rit->second) {
              LOG_E("THE IS IS NOT CONFORM ({} vs {})", id, rit->second);
            }
          }
          key = bldKey("DATA_", rit->first);
          if (nvs_get_u64(nvsHandle, key.c_str(), &sData.data) == ESP_OK) {
            std::cout << "  " << key << ": offset: "
                      << sData.nvsData.offset
                      << " itemrefIndex: "
                      << sData.nvsData.itemrefIndex
                      << " wasShown: "
                      << +sData.nvsData.wasShown << std::endl;
          }
        }
      }
      std::cout << "===== END NVS =====" << std::endl;
    }
  #endif

#endif
