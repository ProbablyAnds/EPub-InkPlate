#pragma once

#if EPUB_INKPLATE_BUILD

  #include "global.hpp"

  #include "nvs_flash.h"

  #include <map>
  #include <string>
  #include <vector>

  class NVSMgr {
  public:
    NVSMgr() = default;
    ~NVSMgr() {}

    #pragma pack(push, 1)
    struct NVSData {
      int32_t offset;
      int16_t itemrefIndex;
      uint8_t wasShown;
      uint8_t filler;
    };
    #pragma pack(pop)

    auto setup(bool forceErase = false) -> bool;
    auto saveLocation(uint32_t id, const NVSData &nvsData) -> bool;
    auto getLast(uint32_t &id, NVSData &nvsData) -> bool;
    auto getLocation(uint32_t id, NVSData &nvsData) -> bool;
    bool getLegacyLocation(uint32_t id, NVSData &location);
    std::vector<std::pair<uint32_t,NVSData>> legacyRecentBooks();
    auto idExists(uint32_t id) -> bool;
    bool readingStateFingerprint(uint32_t &hash);
    auto getPos(uint32_t id) -> int8_t;
    auto erase(uint32_t id) -> bool;

  private:
    static constexpr char const *TAG            = "NVSMgr";
    static constexpr char const *OWNER_NAMESPACE = "EPUB-InkPlate";
    const char *nameSpace = OWNER_NAMESPACE;
    static constexpr char const *PARTITION_NAME = "nvs";
    static constexpr size_t MAX_ENTRIES = 10;

    using TrackList = std::map<uint32_t, uint32_t>;

    TrackList trackList;
    uint32_t nextIdx{};

    #pragma pack(push, 1)
    union SavedData {
      NVSData nvsData;
      uint64_t data;
    };
    #pragma pack(pop)

    nvs_handle_t nvsHandle;
    bool initialized{};

    auto retrieve(uint32_t index, NVSData &nvsData) -> bool;
    bool append(uint32_t id, const SavedData &saved);
    void trimHistory();
    bool remove(uint32_t index);
    auto findId(uint32_t id, uint32_t &index) -> bool;
    auto show() -> void;

    [[nodiscard]] inline auto bldKey(const char *prefix, uint32_t index) -> std::string {
      return std::string(prefix) + std::to_string(index);
    }


  };

  #if __NVS_MGR__
    NVSMgr nvsMgr;
  #else
    extern NVSMgr nvsMgr;
  #endif

#endif
