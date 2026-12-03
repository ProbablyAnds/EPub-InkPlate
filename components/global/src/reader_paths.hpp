#pragma once
#include "global.hpp"
#include <cstdio>

namespace ReaderPaths {
#if EPUB_INKPLATE_BUILD && INKPLATE_6PLUS
  // Selected once at boot, before the catalog or any of its workers open files.
  inline bool fixtureProfile = false;
  inline char fixtureRoot[82]{}, fixtureBooks[90]{}, fixtureDb[104]{}, fixtureNewDb[104]{};

  inline void selectFixture(const char *runId) {
    std::snprintf(fixtureRoot, sizeof(fixtureRoot), MAIN_FOLDER "/rr-test-%.24s", runId);
    std::snprintf(fixtureBooks, sizeof(fixtureBooks), "%s/books", fixtureRoot);
    std::snprintf(fixtureDb, sizeof(fixtureDb), "%s/books_dir.db", fixtureRoot);
    std::snprintf(fixtureNewDb, sizeof(fixtureNewDb), "%s/new_dir.db", fixtureRoot);
    fixtureProfile = true;
  }
  inline const char *root() { return fixtureProfile ? fixtureRoot : MAIN_FOLDER; }
  inline const char *books() { return fixtureProfile ? fixtureBooks : BOOKS_FOLDER; }
  inline const char *database() { return fixtureProfile ? fixtureDb : MAIN_FOLDER "/books_dir.db"; }
  inline const char *newDatabase() { return fixtureProfile ? fixtureNewDb : MAIN_FOLDER "/new_dir.db"; }
#else
  inline const char *root() { return MAIN_FOLDER; }
  inline const char *books() { return BOOKS_FOLDER; }
  inline const char *database() { return MAIN_FOLDER "/books_dir.db"; }
  inline const char *newDatabase() { return MAIN_FOLDER "/new_dir.db"; }
#endif
}
