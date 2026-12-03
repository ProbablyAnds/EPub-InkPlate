// Copyright (c) 2020 Guy Turcotte
//
// MIT License. Look at file licenses.txt for details.

// #undef DEBUGGING
// #define DEBUGGING 1

#define __BOOKS_DIR__ 1
#include "models/books_dir.hpp"

#include "config.hpp"
#include "controllers/book_controller.hpp"
#include "models/default_cover.hpp"
#include "models/epub.hpp"
#include "models/page_locs.hpp"
#include "picture_factory.hpp"
#include "viewers/book_viewer.hpp"
#include "viewers/msg_viewer.hpp"

#if EPUB_INKPLATE_BUILD
  #include "esp.hpp"
  #include "models/nvs_mgr.hpp"
#endif

extern "C" {
  #include <dirent.h>
}

#include "reader_paths.hpp"
#include "models/library_search.hpp"
#if INKPLATE_6PLUS || TOUCH_TRIAL
#include "viewers/reader_shell.hpp"
#include <chrono>
#endif
#include "models/edition_digest.hpp"
#include <cerrno>
#include <unistd.h>
#include <sstream>
#include <stdlib.h>
#include <sys/stat.h>

Dim BooksDir::coverDim{ BooksDir::SMALL_COVER_WIDTH, BooksDir::SMALL_COVER_HEIGHT };

#if 0
  const uint32_t CRC32_INITIAL    = 0xFFFFFFFFUL;
  const uint32_t CRC32_POLYNOMIAL = 0x1EDC6F41UL;

  static uint32_t
  generateId(const uint8_t * buffer, uint32_t bufferLength)
  {
    uint32_t i;
    int8_t   j;
    uint32_t mask;
    uint32_t crc = CRC32_INITIAL;

    for (i = 0; i < bufferLength; ++i) {
      crc ^= ((uint8_t *)buffer)[i];
      for (j = 7; j >= 0; --j) {
        mask = -(crc & 1);
        crc = (crc >> 1) ^ (CRC32_POLYNOMIAL & mask);
      }
    }

    return crc;
  }
#else

// Jenkins96 algorithm. See: http://burtleburtle.net/bob/hash/evahash.html

  #define mix(a, b, c)                                                                             \
          {                                                                                              \
            a = a - b;                                                                                   \
            a = a - c;                                                                                   \
            a = a ^ (c >> 13);                                                                           \
            b = b - c;                                                                                   \
            b = b - a;                                                                                   \
            b = b ^ (a << 8);                                                                            \
            c = c - a;                                                                                   \
            c = c - b;                                                                                   \
            c = c ^ (b >> 13);                                                                           \
            a = a - b;                                                                                   \
            a = a - c;                                                                                   \
            a = a ^ (c >> 12);                                                                           \
            b = b - c;                                                                                   \
            b = b - a;                                                                                   \
            b = b ^ (a << 16);                                                                           \
            c = c - a;                                                                                   \
            c = c - b;                                                                                   \
            c = c ^ (b >> 5);                                                                            \
            a = a - b;                                                                                   \
            a = a - c;                                                                                   \
            a = a ^ (c >> 3);                                                                            \
            b = b - c;                                                                                   \
            b = b - a;                                                                                   \
            b = b ^ (a << 10);                                                                           \
            c = c - a;                                                                                   \
            c = c - b;                                                                                   \
            c = c ^ (b >> 15);                                                                           \
          }

  auto generateId(const uint8_t *k, uint32_t bufferLength) -> uint32_t {
    uint32_t a, b, c;
    uint32_t len;

    len = bufferLength;
    a = b = 0x9e3779b9;
    c     = 0;

    // handle most of the key
    while (len >= 12) {
      uint32_t words[3];
      memcpy(words, k, sizeof(words));
      a += words[0];
      b += words[1];
      c += words[2];
      mix(a, b, c);
      k = k + 12;
      len -= 12;
    }

    /*------------------------------------- handle the last 11 bytes */
    c = c + bufferLength;
    switch (len) {
    case 11:
      c = c + ((uint32_t)k[10] << 24);
      [[fallthrough]];
    case 10:
      c = c + ((uint32_t)k[9] << 16);
      [[fallthrough]];
    case 9:
      c = c + ((uint32_t)k[8] << 8);
      [[fallthrough]];
    /* the first byte of c is reserved for the length */
    case 8:
      b = b + ((uint32_t)k[7] << 24);
      [[fallthrough]];
    case 7:
      b = b + ((uint32_t)k[6] << 16);
      [[fallthrough]];
    case 6:
      b = b + ((uint32_t)k[5] << 8);
      [[fallthrough]];
    case 5:
      b = b + k[4];
      [[fallthrough]];
    case 4:
      a = a + ((uint32_t)k[3] << 24);
      [[fallthrough]];
    case 3:
      a = a + ((uint32_t)k[2] << 16);
      [[fallthrough]];
    case 2:
      a = a + ((uint32_t)k[1] << 8);
      [[fallthrough]];
    case 1:
      a = a + k[0];
      /* case 0: nothing left to add */
    }
    mix(a, b, c);

    return c;
  }

#endif

static HimemString shelfKey(char const *title, char const *filename, uint32_t id) {
  char rank = 'z';
#if EPUB_INKPLATE_BUILD && !INKPLATE_6PLUS
  const int pos = nvsMgr.getPos(id);
  if (pos >= 0) rank = 'a' + pos;
#else
  (void)id;
#endif
  HimemString key(1, rank);
  key += title;
  key.push_back('\0'); // Separate even when one title is a prefix of another.
  key += filename;
  return key;
}

int16_t BooksDir::findByFilename(const char *filename) const {
  int16_t ordinal = 0;
  for (const auto &[key, info] : sortedIndex) {
    if (std::strcmp(key.data() + key.find('\0') + 1, filename) == 0) return ordinal;
    ++ordinal;
  }
  return -1;
}

bool BooksDir::legacyAlias(uint32_t id,std::string &basename,std::string &edition) const {
  bool found = false;
  for (const auto &[key,row] : sortedIndex) {
    if (row.id != id) continue;
    if (found) return false;
    basename = key.data()+key.find('\0')+1;
    edition = row.edition;
    found = true;
  }
  return found;
}

bool BooksDir::projection(uint16_t dbIdx, PartialRecord &record) {
  db->setCurrentIdx(dbIdx);
  if (db->getRecordSize() < static_cast<int32_t>(sizeof(EBookRecord)) ||
      !db->getRecord(&record, sizeof(record))) return false;
  return memchr(record.filename, 0, sizeof(record.filename)) &&
         memchr(record.title, 0, sizeof(record.title)) &&
         memchr(record.author, 0, sizeof(record.author)) && record.edition[64] == 0 &&
         EditionState::validDigest(record.edition);
}

bool BooksDir::find(std::string_view query, Matches &matches, size_t &total) {
  matches.clear();
  total = 0;
  PartialRecord record;
  for (const auto &[key, info] : sortedIndex) {
    if (!projection(info.dbIndex, record)) {
      matches.clear();
      return false;
    }
    if (LibrarySearch::contains(record.title, query) ||
        LibrarySearch::contains(record.author, query)) {
      ++total;
      if (matches.size() < SEARCH_LIMIT) matches.push_back(info.dbIndex);
    }
  }
  return true;
}

namespace {
bool recoverPreviousIndex(const std::string &name, const std::string &previous) {
  struct stat st{};
  if (stat(previous.c_str(), &st)) return errno == ENOENT;
  if (!S_ISREG(st.st_mode)) return false;
  // A previous index is kept until the replacement is completely published.
  if (unlink(name.c_str()) && errno != ENOENT) return false;
  return rename(previous.c_str(), name.c_str()) == 0;
}
}

bool BooksDir::rebuild() {
  const std::string live=ReaderPaths::database(), saved=live+".previous";
  int16_t index=-1;
  closeDb();
  if (!recoverPreviousIndex(live,live+".swap") || !recoverPreviousIndex(live,saved)) return false;
  struct stat st{};
  bool exists=stat(live.c_str(),&st)==0;
  if (!exists && errno!=ENOENT) return false;
  if (exists && rename(live.c_str(),saved.c_str())) return false;
  rebuilding=true;
  bool ok=readBooksDirectory(nullptr,index);
  rebuilding=false;
  if (ok) ok=db->sync();
  closeDb();
  ok=ok && db->open(live.c_str());
  if (ok && (!exists || !unlink(saved.c_str()))) {
    #if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
      BookController::migrateLegacyShelf();
    #endif
    return true;
  }
  closeDb();
  if (exists && recoverPreviousIndex(live,saved)) restorePublished();
  return false;
}

auto BooksDir::readBooksDirectory(char *bookFilename, int16_t &bookIndex) -> bool {
  available = false;
  bookIndex = -1;
  LOG_D("Reading books directory: {}.", ReaderPaths::database());

  if (!rebuilding && (!recoverPreviousIndex(ReaderPaths::database(), std::string(ReaderPaths::database()) + ".swap") ||
      !recoverPreviousIndex(ReaderPaths::database(), std::string(ReaderPaths::database()) + ".previous"))) return false;
  if (!db->open(ReaderPaths::database())) {
    LOG_E("Can't open database: {}", ReaderPaths::database());
    return false;
  }

  #if DEBUGGING
    showDb();
  #endif

  // We first verify if the database content is of the current version

  bool          versionOk = false;
  VersionRecord versionRecord;

  if (db->getRecordCount() == 0) {
    memset(&versionRecord, 0, sizeof(versionRecord));

    versionRecord.version = BOOKS_DIR_DB_VERSION;
    strcpy(versionRecord.appName, APP_NAME);

    if (!db->addRecord(&versionRecord, sizeof(versionRecord))) {
      LOG_E("Not able to set DB Version.");
      return false;
    }
    versionOk = true;
  } else {
    db->gotoFirst();
    if (db->getRecordSize() == sizeof(versionRecord)) {
      db->getRecord(&versionRecord, sizeof(versionRecord));
      if ((versionRecord.version == BOOKS_DIR_DB_VERSION) &&
          (strncmp(versionRecord.appName, APP_NAME, sizeof(versionRecord.appName)) == 0)) {
        versionOk = true;
      }
    }
  }

  if (!versionOk) {
    if (rebuilding || !rebuild()) return false;
    if (bookFilename) {
      for (const auto &[key,info] : sortedIndex) {
        if (std::strcmp(key.data()+key.find('\0')+1,bookFilename) == 0) { bookIndex=info.dbIndex; break; }
      }
    }
    return true;
  }

  if (!refresh(bookFilename, bookIndex)) {
    LOG_E("Unable to complete DB refresh");
    return false;
  }

  // showDb();

  LOG_D("Reading directory completed.");
  return true;
}

auto BooksDir::getBookData(uint16_t idx) -> EBookRecordPtr {
  if (idx >= sortedIndex.size()) {
    LOG_E("Idx too large: {}", idx);
    return nullptr;
  }

  int     i         = 0;
  int16_t index = -1;

  for (auto &entry : sortedIndex) {
    if (idx == i) {
      index = entry.second.dbIndex;
      break;
    }
    ++i;
  }
  if (index == -1) {
    LOG_E("Unable to find idx: {}", idx);
    return nullptr;
  }

  db->setCurrentIdx(index);

  size_t                   recordSize = db->getRecordSize();

  BooksDir::EBookRecordPtr book{ nullptr };

  if (recordSize >= sizeof(EBookRecord) &&
      recordSize <= sizeof(EBookRecord) + LARGE_COVER_WIDTH * LARGE_COVER_HEIGHT) {
    book = EBookRecord::Make(recordSize);
    if (book && !db->getRecord(book.get(), recordSize)) {
      LOG_E("Unable to get record at index {}", index);
      book.reset();
    } else if (book && (book->coverSize() > recordSize - sizeof(EBookRecord) ||
                         !memchr(book->description, 0, sizeof(book->description)))) {
      LOG_E("Invalid cover or metadata in directory record");
      book.reset();
    }
  } else {
    LOG_E("Invalid record size: {}", recordSize);
  }

  return book;
}

auto BooksDir::getBookId(uint16_t idx, uint32_t &id) -> bool {
  if (idx >= sortedIndex.size()) {
    LOG_E("Idx too large: {}", idx);
    return false;
  }

  int  i      = 0;
  bool found = false;

  for (auto &entry : sortedIndex) {
    if (idx == i) {
      id    = entry.second.id;
      found = true;
      break;
    }
    ++i;
  }
  if (!found) { LOG_E("Unable to find idx: {}", idx); }

  return found;
}

auto BooksDir::getBookIndex(uint32_t id, uint16_t &idx) -> bool {
  int  i      = 0;
  bool found = false;

  for (auto &entry : sortedIndex) {
    if (entry.second.id == id) {
      idx   = i;
      found = true;
      break;
    }
    ++i;
  }
  if (!found) { LOG_E("Unable to find id: {:#010x}", id); }

  return found;
}

auto BooksDir::setTrackOrder(uint32_t id, int8_t pos) -> void {
#if INKPLATE_6PLUS || TOUCH_TRIAL
  // The original reader projects recency from edition journals. Search/shelf ordinals must
  // remain stable when the bounded legacy NVS wake cache changes.
  (void)id;
  (void)pos;
#else
  for (auto &entry : sortedIndex) {
    if (entry.second.id != id) continue;
    const char rank = pos >= 0 ? 'a' + pos : 'z';
    if (entry.first.front() != rank) {
      auto node = sortedIndex.extract(entry.first);
      node.key().front() = rank;
      sortedIndex.insert(std::move(node));
    }
    return;
  }
  // A removed book can still have a saved reading position. NVS owns its
  // eviction policy; updating the current shelf order must not erase it.
#endif
}

auto BooksDir::clearDb() -> void {
  db->gotoFirst();
  while (db->gotoNext()) {
    db->setDeleted();
  }
}

auto BooksDir::setCoverSize() -> void {
  int8_t coverSize = 0;
  config.get(Config::Ident::COVER_SIZE, &coverSize);
  switch (coverSize) {
  case 0:
    coverDim.width  = SMALL_COVER_WIDTH;
    coverDim.height = SMALL_COVER_HEIGHT;
    break;
  case 1:
    coverDim.width  = MEDIUM_COVER_WIDTH;
    coverDim.height = MEDIUM_COVER_HEIGHT;
    break;
  case 2:
    coverDim.width  = LARGE_COVER_WIDTH;
    coverDim.height = LARGE_COVER_HEIGHT;
    break;
  default:
    coverDim.width  = MEDIUM_COVER_WIDTH;
    coverDim.height = MEDIUM_COVER_HEIGHT;
  }
}

/**
 * @brief Validates and synchronizes the database with the file system, removing stale entries
 *        and building an index of available books.
 *
 * This method iterates through all book records in the database, checks if the corresponding
 * files exist in the file system with matching sizes, and removes outdated entries. For valid
 * books, it builds a sorted index for quick lookup and retrieval.
 *
 * @param[in] bookFilename Optional filename to search for and retrieve its database index.
 *                          If nullptr, no specific book search is performed.
 * @param[out] bookIndex   The database index of the book matching bookFilename.
 *                          Only set if bookFilename is provided and a match is found.
 * @param[out] tempIndex   A temporary index mapping filenames to their IndexInfo (id and
 * dbIndex). Used for intermediate storage during the validation process.
 *
 * @details
 * - Allocates a temporary PartialRecord structure to read database entries
 * - Removes database records if the corresponding file doesn't exist or has mismatched file size
 * - For valid books, constructs a sorted index with a special prefix character:
 *   - On EPUB_INKPLATE_BUILD: prefix is based on position from NVS manager ('a'-'z')
 *   - Otherwise: prefix is 'z'
 * - Logs book availability and title information
 *
 * @note If memory allocation fails, calls msg_viewer.outOfMemory() and does not return.
 *
 * @see nvsMgr, db, sortedIndex, ReaderPaths::books(), FILENAME_SIZE, TITLE_SIZE
 */
auto BooksDir::checkDbContent(char *bookFilename, int16_t &bookIndex, SortedIndex &tempIndex)
-> bool {

  auto partialRecord = PartialRecord::Make();

  if (!partialRecord) {
    MsgViewer::outOfMemory("partial record allocation");
    // Will not return...
  }

  db->gotoFirst();

  while (db->gotoNext()) { // Go pass the DB version record
    if (!projection(db->getCurrentIdx(), *partialRecord)) return false;

    std::string fname = ReaderPaths::books();
    fname += '/';
    fname.append(partialRecord->filename);

    struct stat statBuffer;

    // if file with filename not found or the file size is not the same,
    // remove the database entry
    const int status = stat(fname.c_str(), &statBuffer);
    if (status != 0 && errno != ENOENT) return false;
    bool changed = status != 0 || statBuffer.st_size != partialRecord->fileSize ||
      partialRecord->coverLimit.width != coverDim.width || partialRecord->coverLimit.height != coverDim.height ||
      partialRecord->coverQuality != uint8_t(screen.getPixelResolution());
    if (!changed) {
      const auto actual = Opds::fileDigest(fname);
      if (actual.empty()) return false;
      changed = actual != partialRecord->edition;
    }
    if (changed) {
      LOG_D("Book no longer available: {}", partialRecord->filename);
      db->setDeleted();
    } else {
      LOG_D("Title: {}", partialRecord->title);
      tempIndex[partialRecord->filename] = IndexInfo{ .id = 0, .dbIndex = 0 };

      auto title = shelfKey(partialRecord->title, partialRecord->filename, partialRecord->id);

      sortedIndex[title] = IndexInfo::make(partialRecord->id,db->getCurrentIdx(),partialRecord->edition);
      if (bookFilename) {
        if (strcmp(bookFilename, partialRecord->filename) == 0) { bookIndex = db->getCurrentIdx(); }
      }
    }
  }
  return true;
}

/**
 * @brief Cleans up and reorganizes the books database, rebuilding it with sorted index.
 *
 * This method defragments the internal database by creating a new database file,
 * copying all records from the old database, and rebuilding the sorted index.
 * The sorted index uses book titles with position prefixes for ordering.
 *
 * @param bookFilename Optional filename to search for in the database. If provided and found,
 *                       its corresponding database index will be stored in bookIndex.
 * @param bookIndex Output parameter that receives the database index of the book matching
 *                   bookFilename, if found. Only modified if bookFilename is provided and
 *                   a matching record is found.
 *
 * @return true if the cleanup operation completed successfully, false otherwise.
 *         Returns false if any of the following fail:
 *         - Creating the new database
 *         - Reading from the old database
 *         - Allocating memory for records
 *         - Writing records to the new database
 *         - File system operations (remove/rename)
 *         - Opening the reorganized database
 *
 * @note The first record in the database is treated as a version record and is
 *       not included in the sorted index.
 * @note On EPUB_INKPLATE_BUILD, book titles are prefixed with a position indicator
 *       ('a'-'z' from NVS manager, or 'z' if position not found).
 *       On other builds, titles are simply prefixed with 'z'.
 * @note This operation closes and recreates the database file on disk.
 */
auto BooksDir::cleanupDb(char *bookFilename, int16_t &bookIndex) -> bool {
  SimpleDBPtr newDb = SimpleDB::Make();
  sortedIndex.clear();

  if (!newDb->create(ReaderPaths::newDatabase())) return false;
  {
    if (!db->gotoFirst()) {
      LOG_E("db->gotoFirst() failed");
      return false;
    }
    bool first = true; // First record is the version record, we want to keep it as is and not put
                       // it in the sorted index
    do {
      size_t size = db->getRecordSize();
      if (first) {

        if (size != sizeof(VersionRecord)) {
          LOG_E("Unable to get proper record size: {} from db", size);
          return false;
        }
        VersionRecordPtr data = VersionRecord::Make();
        if (!data) {
          LOG_E("Unable to allocate {} bytes for version record", size);
          return false;
        }
        if (!db->getRecord(data.get(), size)) {
          LOG_E("Unable to get version record of size {} from db", size);
          return false;
        }
        if (!newDb->addRecord(data.get(), size)) {
          LOG_E("Unable to add version record to db");
          return false;
        }

        first = false;
      } else {
        if (size < sizeof(EBookRecord)) {
          LOG_E("Unable to get proper record size: {} from db", size);
          return false;
        }
        EBookRecordPtr data = EBookRecord::Make(size);
        if (!data) {
          LOG_E("Unable to allocate {} bytes for ebook record", size);
          return false;
        }
        if (!db->getRecord(data.get(), size)) {
          LOG_E("Unable to get record of size {} from db", size);
          return false;
        }
        if (!newDb->addRecord(data.get(), size)) {
          LOG_E("Unable to add record to db");
          return false;
        }

        uint16_t idx = newDb->getRecordCount() - 1;
        auto title = shelfKey(data->title, data->filename, data->id);
        sortedIndex[title] = IndexInfo::make(data->id,idx,data->edition);
        if (bookFilename) {
          if (strcmp(bookFilename, data->filename) == 0) { bookIndex = newDb->getRecordCount() - 1; }
        }
      }
    } while (db->gotoNext());

    if (!newDb->sync()) return false;
    db->close();
    newDb->close();

    const std::string live=ReaderPaths::database(), saved=live+".swap";
    if (rename(live.c_str(),saved.c_str())) return false;
    if (rename(ReaderPaths::newDatabase(),live.c_str())) {
      rename(saved.c_str(),live.c_str());
      return false;
    }
    if (unlink(saved.c_str())) return false;
    if (!db->open(ReaderPaths::database())) {
      LOG_E("Inable to open directory DB File.");
      return false;
    }
  }

  return true;
}

/**
 * @brief Loads new e-book files from the books folder into the database.
 *
 * Scans the books folder for new EPUB files that are not yet in the database.
 * For each new book found, extracts metadata (title, author, description),
 * retrieves and resizes the cover image, and adds a new record to the database.
 * Updates the sorted index with the newly added books.
 *
 * @param bookFilename Optional filename to search for and return its database index.
 *                       If provided and found, bookIndex will be set to its position.
 *                       Can be nullptr if not needed.
 * @param bookIndex    Output parameter. Set to the database index if bookFilename
 *                      matches a newly added book. Only modified if bookFilename is provided
 *                      and a matching book is added.
 * @param tempIndex    Reference to a sorted index (map) containing existing books in the database.
 *                      Used to identify which EPUB files are new.
 *
 * @return std::pair<bool, bool>
 *         - first:  Operation result status (true if successful, false on error)
 *         - second: Whether any new books were added (true if at least one book was added,
 *                   false if no new books were found or if the operation failed)
 *
 * @note Displays user messages through msg_viewer during the metadata retrieval process.
 *       Closes and reopens the database file after adding records to ensure data is
 *       properly written to storage.
 *       Resizes book covers to match coverDim dimensions while maintaining aspect ratio.
 */
auto BooksDir::loadNewBooksToDb(const char *theTitle, char *bookFilename, int16_t &bookIndex,
                                BooksDir::SortedIndex &tempIndex, bool showProgress) -> std::pair<bool, bool> {

  struct dirent *de = nullptr;
  DIR *          dp           = nullptr;

  LOG_D("Looking at book files in folder {}", ReaderPaths::books());

  #if EPUB_INKPLATE_BUILD && (LOG_LOCAL_LEVEL == ESP_LOG_VERBOSE)
    ESP::show_heaps_info();
  #endif

  bool someAddedRecord = false;
  bool result          = true;

  int  fileCount = 0;
  dp            = opendir(ReaderPaths::books());
  if (!dp) return { false, false };
  errno = 0;
  while ((de = readdir(dp))) {
    int16_t size = strlen(de->d_name);
    if ((size > 5) && (strcasecmp(&de->d_name[size - 5], ".epub") == 0) &&
        (tempIndex.find(de->d_name) == tempIndex.end())) {
      fileCount++;
    }
    errno = 0;
  }
  const bool counted = errno == 0;
  closedir(dp);
  if (!counted) return { false, false };

  LOG_D("Found {} new book files in the folder.", fileCount);

  if (fileCount == 0) {
    return { true, false };
  }

  if (!backupForRefresh()) return {false,false};
  dp = opendir(ReaderPaths::books());
  if (!dp) return { false, false };

  #if INKPLATE_6PLUS || TOUCH_TRIAL
  auto lastPaint=std::chrono::steady_clock::time_point{};
  auto progress=[&](int done,bool final=false) {
    if (!showProgress) return;
    auto now=std::chrono::steady_clock::now();
    if (!final && lastPaint.time_since_epoch().count() && now-lastPaint<std::chrono::seconds(2)) return;
    lastPaint=now;
    auto page=Page::Make(appFonts);
    if (!page) return;
    page->start(Page::Format{});
    using namespace ReaderShell;
    status(*page);
    text(*page,"Updating Library",24,102,710,20);
    box(*page,24,136,710,145);
    text(*page,final?"Writing the index":"Reading book information",43,187,675,13);
    text(*page,std::to_string(done)+" of "+std::to_string(fileCount)+" EPUBs checked",43,240,675,11);
    box(*page,24,311,710,11);
    if (done) rule(*page,24,311,std::max(1,done*710/fileCount),11);
    text(*page,std::to_string(skipped)+" skipped",24,372,710,10);
    text(*page,"Changes are in progress, please wait",24,421,710,10);
    if (rebuilding) button(*page,"Cancel",24,924,710,78);
    page->paint();
  };
  progress(0);
  #else
  PagePtr pagerPtr;
  MsgViewer::ProgressDataPtr progressDataPtr;
  if (showProgress) std::tie(pagerPtr,progressDataPtr)=MsgViewer::showProgress("%s",theTitle);
  #endif

  int cptr = 0;

  if (dp != nullptr) {

    // bool first = true;

    while (true) {
      errno = 0;
      de = readdir(dp);
      if (!de) {
        if (errno != 0) result = false;
        break;
      }

      int16_t size = strlen(de->d_name);
      if ((size > 5) && (strcasecmp(&de->d_name[size - 5], ".epub") == 0)) {

        if (size >= FILENAME_SIZE) {
          ++skipped;
          continue;
        }
        HimemString fname = de->d_name;

        // check if ebook file named fname is in the database

        if (tempIndex.find(fname) == tempIndex.end()) {

          // The book is not in the database, we add it now

          // if (first) {
          //   first = false;
          //   // MsgViewer::showProgress("Computing new books pages location...");
          //   if (db->getRecordCount() == 1) {
          //     MsgViewer::showProgress("E-books metadata retrieval",
          //                             "System parameters changed requiring metadata retrieval. "
          //                             "It will take between 5 and 10 seconds for each book.");
          //   } else {
          //     MsgViewer::show(
          //         MsgViewer::MsgType::INFO, false, true, "New e-books metadata retrieval",
          //         "New e-books have been found (%s). Please wait while we retrieve some metadata.
          //         " "It will take between 5 and 10 seconds for each e-book.", de->d_name);
          //   }
          // }

          someAddedRecord = true;

          LOG_D("New book found: {}", de->d_name);

          fname = ReaderPaths::books();
          fname += '/';
          fname.append(de->d_name);

          int32_t     fileSize = 0;
          struct stat statBuffer;
          if (stat(fname.c_str(), &statBuffer) != 0) {
            LOG_E("Unable to get stats for file: {}", fname);
            result = false;
            break;
          } else {
            fileSize = statBuffer.st_size;
          }

          const auto edition = Opds::fileDigest(fname.c_str());
          if (edition.empty()) { result=false; break; }
          LOG_D("Opening file through the EPub class: {}", fname);

          auto epub = EPub::Make();

          if (epub && epub->open(fname)) {
            HimemString filename = epub->getCoverFilename();

            PicturePtr  pict;
            if (!filename.empty()) {

              // LOG_D("Cover filename: {}", filename);
              pict = epub->getPicture(filename, true);
              if (!pict) {
                LOG_D("Unable to retrieve cover file: {}", filename);
                pict = PictureFactory::create(defaultCoverDim, defaultCover,
                                              defaultCoverDim.width * defaultCoverDim.height);
              }
            } else {
              pict = PictureFactory::create(defaultCoverDim, defaultCover,
                                            defaultCoverDim.width * defaultCoverDim.height);
            }
            if (!pict || !pict->getDim().width || !pict->getDim().height) { ++skipped; continue; }
            LOG_D("Picture: width: {} height: {}", pict->getDim().width, pict->getDim().height);

            int32_t w = coverDim.width;
            int32_t h = pict->getDim().height * coverDim.width / pict->getDim().width;

            if (h > coverDim.height) {
              h = coverDim.height;
              w = pict->getDim().width * coverDim.height / pict->getDim().height;
            }

            w = std::max<int32_t>(1, w);
            h = std::max<int32_t>(1, h);
            pict->convert_to_4bpp();
            pict->resize(Dim(w, h));

            const size_t packedBytes = ((w + 1) / 2) * h;
            auto           bookRecordSize    = sizeof(EBookRecord) + packedBytes;
            EBookRecordPtr theBook = EBookRecord::Make(bookRecordSize);

            if (!theBook) {
              LOG_E("Not enough memory for new book: {} bytes required.", bookRecordSize);
              result = false;
              break;
            }

            memset((void *)theBook.get(), 0, sizeof(EBookRecord));
            if (!pict->getBitmap()) { ++skipped; continue; }
            memcpy(theBook->coverBitmap,pict->getBitmap(),packedBytes);
            strlcpy(theBook->edition,edition.c_str(),sizeof(theBook->edition));
            theBook->coverLimit = coverDim;
            theBook->coverQuality = uint8_t(screen.getPixelResolution());
            theBook->coverDim = Dim(w, h);

            LOG_D("Retrieving metadata");
            strlcpy(theBook->filename, de->d_name, FILENAME_SIZE);
            theBook->fileSize = fileSize;
            theBook->id       = generateId((uint8_t *)theBook->filename, strlen(theBook->filename));

            const char *str;

            if ((str = epub->getTitle())) { strlcpy(theBook->title, str, TITLE_SIZE); }
            if ((str = epub->getAuthor())) { strlcpy(theBook->author, str, AUTHOR_SIZE); }
            if ((str = epub->getDescription())) {
              strlcpy(theBook->description, str, DESCRIPTION_SIZE);
            }

            if (!db->addRecord(theBook.get(), bookRecordSize)) {
              LOG_E("Unable to add a new record to DB file.");
              result = false;
              break;
            }

            uint16_t idx = db->getRecordCount() - 1;
            auto title = shelfKey(theBook->title, theBook->filename, theBook->id);
            sortedIndex[title] = IndexInfo::make(theBook->id,idx,theBook->edition);

            if (bookFilename) {
              if (strcmp(bookFilename, theBook->filename) == 0) {
                bookIndex = db->getRecordCount() - 1;
              }
            }

            epub->closeFile();

            #if EPUB_INKPLATE_BUILD && (LOG_LOCAL_LEVEL == ESP_LOG_VERBOSE)
              ESP::show_heaps_info();
            #endif
          } else {
            ++skipped;
          }

          ++cptr;
          #if INKPLATE_6PLUS || TOUCH_TRIAL
          progress(cptr);
          #if EPUB_INKPLATE_BUILD
          if (showProgress && rebuilding && eventMgr.someEventWaiting()) {
            auto event=eventMgr.getEvent();
            if (event.kind==EventMgr::EventKind::TAP && ReaderShell::designY(event.y)>=924) {
              result=false;break;
            }
          }
          #endif
          #else
          if (pagerPtr)
            std::tie(pagerPtr,progressDataPtr)=MsgViewer::updateProgress(
              std::move(pagerPtr),std::move(progressDataPtr),cptr*100/(fileCount+1),"%d / %d",cptr,fileCount);
          #endif
        }
      }
    }

    #if INKPLATE_6PLUS || TOUCH_TRIAL
    if (result) progress(cptr,true);
    #else
    if (pagerPtr) {
      std::tie(pagerPtr, progressDataPtr) =
        MsgViewer::updateProgress(std::move(pagerPtr), std::move(progressDataPtr), 100,
                                  "Completing... Writing to the SD Card...");
    }

    #endif
    closedir(dp);
  }

  if (someAddedRecord && !db->sync()) result = false;

  return { result, someAddedRecord };
}

/**
 * @brief Refreshes the books directory database by scanning for new e-books and updating existing
 * records.
 *
 * This method performs a comprehensive refresh of the e-books database:
 * - Validates existing database entries against the file system
 * - Removes deleted or modified entries from the database
 * - Scans the books folder for new EPUB files
 * - Extracts metadata (title, author, description) and cover images from new e-books
 * - Maintains a sorted index of books with configurable cover sizes
 * - Supports selective initialization with forceInit parameter
 *
 * @param bookFilename Optional pointer to a specific book filename to locate its index.
 *                      If provided and found, bookIndex will be set to its database index.
 * @param bookIndex Reference to store the database index of the book matching bookFilename.
 *                   Only modified if bookFilename is provided and the book is found.
 * @param forceInit If true, removes all existing database records before refresh, forcing complete
 *                   re-initialization. If false, performs incremental update.
 *
 * @return true if the refresh completed successfully; false if an error occurred during the
 * process. On failure, the database state may be inconsistent and should be re-opened.
 *
 * @note This operation is time-intensive as it:
 *       - Performs file system stat operations for existing entries
 *       - Opens and parses EPUB files to extract metadata and cover images
 *       - May take 5-10 seconds per new book on embedded systems
 *       - Displays progress messages to the user via msg_viewer
 *
 * @warning May temporarily allocate significant memory for cover images and records.
 *          Calls outOfMemory() via msg_viewer if allocation fails.
 */
bool BooksDir::backupForRefresh() {
  if (rebuilding || haveRefreshBackup) return true;
  const std::string live=ReaderPaths::database(), saved=live+".previous", temp=saved+".tmp";
  haveRefreshBackup = db->snapshot(temp) && rename(temp.c_str(),saved.c_str()) == 0;
  return haveRefreshBackup;
}
bool BooksDir::restorePublished() {
  closeDb();
  sortedIndex.clear();
  available=false;
  if (!db->open(ReaderPaths::database()) || !db->gotoFirst()) return false;
  VersionRecord version{};
  if (db->getRecordSize()!=sizeof(version) || !db->getRecord(&version,sizeof(version)) ||
      version.version!=BOOKS_DIR_DB_VERSION || std::strncmp(version.appName,APP_NAME,sizeof(version.appName))) return false;
  PartialRecord row;
  while (db->gotoNext()) {
    const auto idx=db->getCurrentIdx();
    if (!projection(idx,row)) {sortedIndex.clear(); return false;}
    sortedIndex[shelfKey(row.title,row.filename,row.id)]=IndexInfo::make(row.id,idx,row.edition);
  }
  available=true;
  return true;
}
auto BooksDir::refresh(char *file,int16_t &index,bool forceInit,bool showProgress) -> bool {
  haveRefreshBackup=false;
  bool ok=refreshContents(file,index,forceInit,showProgress);
  if (rebuilding) return ok;
  const std::string live=ReaderPaths::database(),saved=live+".previous";
  if (ok && haveRefreshBackup) ok=db->sync() && unlink(saved.c_str())==0;
  if (!ok) {
    closeDb();
    if (!haveRefreshBackup || recoverPreviousIndex(live,saved)) restorePublished();
    DIR *volume = opendir(ReaderPaths::books());
    if (volume) closedir(volume);
    else available = false;
  }
  haveRefreshBackup=false;
  #if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
    if (ok) BookController::migrateLegacyShelf();
  #endif
  return ok;
}
auto BooksDir::refreshContents(char *bookFilename, int16_t &bookIndex, bool forceInit, bool showProgress) -> bool {
  //  First look if existing entries in the database exists as ebook.
  //  Build a list of filenames for next step.

  LOG_D("Refreshing database content");

  ++revision;
  skipped = 0;
  available = false;
  bookIndex = -1;
  // Verify the directory before treating stat failures as removed books.
  DIR *dir = opendir(ReaderPaths::books());
  if (!dir) return false;
  closedir(dir);
  pageLocs.stopControlTask();
  bookController.leave(true); // true -> reset epub

  SortedIndex tempIndex;

  sortedIndex.clear();

  setCoverSize();

  // theTitle will be used in the progress page displayed to the user
  // during metadata retrieval. It will indicate
  // whether we are doing a full refresh (forceInit) or just looking for new books.
  const char *theTitle = forceInit ? "Refreshing e-books database..." : "Found new e-books...";

  if (forceInit) {

    clearDb();

  } else {

    if (!checkDbContent(bookFilename, bookIndex, tempIndex)) return false;
  }

  if (db->someRecordsWereDeleted()) {

    // Some record have been deleted. We have to recreate a database
    // with the cleaned records

    if (!backupForRefresh() || !cleanupDb(bookFilename, bookIndex)) {
      tempIndex.clear();
      return false;
    }
  }

  // Find ebooks that are new since last database refresh

  auto [result, someAddedRecord] = loadNewBooksToDb(theTitle, bookFilename, bookIndex, tempIndex, showProgress);

  tempIndex.clear();

  available = result;
  return result;
}

auto BooksDir::showDb() -> void {
  #if DEBUGGING
    VersionRecord  versionRecord;
    EBookRecordPtr book;

    if (!db->gotoFirst()) { return; }

    if (!db->getRecord(&versionRecord, sizeof(VersionRecord))) { return; }

    std::cout << "DB Version: " << versionRecord.version << " app: " << versionRecord.appName
              << " record count: " << db->getRecordCount() - 1 << std::endl;

    while (db->gotoNext()) {
      size_t recordSize = db->getRecordSize();
      if (recordSize >= sizeof(EBookRecord)) {
        book = EBookRecord::Make(recordSize);
        if (!db->getRecord(book.get(), recordSize)) { return; }
        std::cout << "Book: " << book->filename << std::endl
                  << "  id: " << book->id << std::endl
                  << "  title: " << book->title << std::endl
                  << "  author: " << book->author << std::endl
                  << "  description: " << book->description << std::endl
                  << "  bitmap size: " << +book->coverDim.width << " " << +book->coverDim.height
                  << std::endl;
      } else {
        std::cout << "Record size too small: " << recordSize << std::endl;
        continue;
      }
    }
  #endif
}
