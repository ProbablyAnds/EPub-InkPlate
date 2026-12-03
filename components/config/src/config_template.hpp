// Copyright (c) 2020 Guy Turcotte
//
// MIT License. Look at file licenses.txt for details.

#pragma once
#include "global.hpp"

#include "fonts_db.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <cmath>
#include <climits>
#include <sys/stat.h>
#include <unistd.h>
#include <inttypes.h>

template <class IdType, int cfg_size>
class ConfigBase {
  public:
    using Ident = IdType;
    enum class EntryType {
      STRING, INT, INT64, BYTE, FONTS_DB, DOUBLE
    };
    struct ConfigDescr {
      Ident ident;
      EntryType type;
      const char *caption;
      void *value;
      const void *default_value;
      uint8_t max_size;
    };
    using CfgType = std::array<ConfigDescr, cfg_size>;

  private:
    static constexpr char const *TAG = "Config";

    static CfgType cfg;
    std::string config_filename;
    bool readOnly = false;
    bool recoveredBackup = false;
    static constexpr const char *startMarker = "# RibbitReader settings v1\n";
    static constexpr const char *endMarker = "# End of RibbitReader settings\n";

    bool modified;
    bool comment;

    void resetValues();
    bool readValues(FILE *file);
    auto parseLine(char *buff, char **caption, char **value) -> bool;

  public:
    ConfigBase(const HimemString &conf_filename, bool show_comment)
      : config_filename(conf_filename), modified(false), comment(show_comment) {};

    ~ConfigBase() = default;

    auto get(IdType id, int32_t *val) -> bool;
    auto get(IdType id, int8_t *val) -> bool;
    auto get(IdType id, int64_t *val) -> bool;
    auto get(IdType id, HimemString &val) -> bool;
    auto get(IdType id, FontsDB **val) -> bool;
    auto get(IdType id, double *val) -> bool;
    auto put(IdType id, int32_t val) -> void;
    auto put(IdType id, int8_t val) -> void;
    auto put(IdType id, int64_t val) -> void;
    auto put(IdType id, HimemString &val) -> void;
    auto put(IdType id, double val) -> void;

    bool readFrom(const std::string &filename) { config_filename=filename; return read(false); }
    auto read(bool readOnly = false) -> bool;
    auto save(bool force = false) -> bool;

    [[nodiscard]] inline auto isModified() -> bool { return modified; }

    #if DEBUGGING
      auto show() -> void;
    #endif
};

// ----- get(int32_t) -----

template <class IdType, int cfg_size>
auto ConfigBase<IdType, cfg_size>::get(IdType id, int32_t *val) -> bool {
  for (auto &entry : cfg) {
    if ((entry.ident == id) && (entry.type == EntryType::INT)) {
      *val = *((int32_t *)entry.value);
      return true;
    }
  }
  return false;
}

// ----- get(int64_t) -----

template <class IdType, int cfg_size>
auto ConfigBase<IdType, cfg_size>::get(IdType id, int64_t *val) -> bool {
  for (auto &entry : cfg) {
    if ((entry.ident == id) && (entry.type == EntryType::INT64)) {
      *val = *((int64_t *)entry.value);
      return true;
    }
  }
  return false;
}

// ----- get(int8_t) -----

template <class IdType, int cfg_size>
auto ConfigBase<IdType, cfg_size>::get(IdType id, int8_t *val) -> bool {
  for (auto &entry : cfg) {
    if ((entry.ident == id) && (entry.type == EntryType::BYTE)) {
      *val = *((int8_t *)entry.value);
      return true;
    }
  }
  return false;
}

// ----- get(std::string) -----

template <class IdType, int cfg_size>
auto ConfigBase<IdType, cfg_size>::get(IdType id, HimemString &val) -> bool {
  for (auto &entry : cfg) {
    if ((entry.ident == id) && (entry.type == EntryType::STRING)) {
      val.assign(((char *)entry.value));
      return true;
    }
  }
  return false;
}

// ----- get(FontsDB) -----

template <class IdType, int cfg_size>
auto ConfigBase<IdType, cfg_size>::get(IdType id, FontsDB **val) -> bool {
  for (auto &entry : cfg) {
    if ((entry.ident == id) && (entry.type == EntryType::FONTS_DB)) {
      *val = (FontsDB *)entry.value;
      return true;
    }
  }
  return false;
}

// ----- get(double) -----

template <class IdType, int cfg_size>
auto ConfigBase<IdType, cfg_size>::get(IdType id, double *val) -> bool {
  for (auto &entry : cfg) {
    if ((entry.ident == id) && (entry.type == EntryType::DOUBLE)) {
      *val = *((double *)entry.value);
      return true;
    }
  }
  return false;
}

// ----- put(int32_t) -----

template <class IdType, int cfg_size>
void ConfigBase<IdType, cfg_size>::put(IdType id, int32_t val) {
  for (auto &entry : cfg) {
    if ((entry.ident == id) && (entry.type == EntryType::INT)) {
      *((int32_t *)entry.value) = val;
      modified                  = true;
      return;
    }
  }
}

// ----- put(int64_t) -----

template <class IdType, int cfg_size>
void ConfigBase<IdType, cfg_size>::put(IdType id, int64_t val) {
  for (auto &entry : cfg) {
    if ((entry.ident == id) && (entry.type == EntryType::INT64)) {
      *((int64_t *)entry.value) = val;
      modified                  = true;
      return;
    }
  }
}

// ----- put(int8_t) -----

template <class IdType, int cfg_size>
void ConfigBase<IdType, cfg_size>::put(IdType id, int8_t val) {
  for (auto &entry : cfg) {
    if ((entry.ident == id) && (entry.type == EntryType::BYTE)) {
      *((int8_t *)entry.value) = val;
      modified                 = true;
      return;
    }
  }
}

// ---- put(std::string) -----

template <class IdType, int cfg_size>
void ConfigBase<IdType, cfg_size>::put(IdType id, HimemString &val) {
  for (auto &entry : cfg) {
    if ((entry.ident == id) && (entry.type == EntryType::STRING)) {
      strlcpy((char *)entry.value, val.c_str(), entry.max_size);
      modified = true;
      return;
    }
  }
}

// ---- put(double) -----

template <class IdType, int cfg_size>
void ConfigBase<IdType, cfg_size>::put(IdType id, double val) {
  for (auto &entry : cfg) {
    if ((entry.ident == id) && (entry.type == EntryType::DOUBLE)) {
      *((double *)entry.value) = val;
      modified                 = true;
      return;
    }
  }
}

// ----- parseLine() -----

template <class IdType, int cfg_size>
auto ConfigBase<IdType, cfg_size>::parseLine(char *buff, char **caption, char **value) -> bool {
  char *start = buff;
  while (*start == ' ' || *start == '\t') ++start;
  if (!*start || *start == '#') return false;
  char *equal = strchr(start, '=');
  if (!equal) return false;
  char *end = equal;
  while (end > start && (end[-1] == ' ' || end[-1] == '\t')) --end;
  if (end == start) return false;
  *end = 0;
  *caption = start;
  start = equal + 1;
  while (*start == ' ' || *start == '\t') ++start;
  end = start + strlen(start);
  while (end > start && (end[-1] == ' ' || end[-1] == '\t' ||
                         end[-1] == '\r' || end[-1] == '\n')) --end;
  if (start < end && *start == '"') {
    if (end - start < 2 || end[-1] != '"') return false;
    ++start;
    --end;
  }
  *end = 0;
  *value = start;
  return true;
}

// ----- read() -----

template <class IdType, int cfg_size>
void ConfigBase<IdType, cfg_size>::resetValues() {
  for (auto &entry : cfg) {
    switch (entry.type) {
    case EntryType::STRING:
      strlcpy((char *)entry.value, (char *)entry.default_value, entry.max_size);
      break;
    case EntryType::INT:
      *((int32_t *)entry.value) = *((int32_t *)entry.default_value);
      break;
    case EntryType::INT64:
      *((int64_t *)entry.value) = *((int64_t *)entry.default_value);
      break;
    case EntryType::DOUBLE:
      *((double *)entry.value) = *((double *)entry.default_value);
      break;
    case EntryType::BYTE:
      *((int8_t *)entry.value) = *((int8_t *)entry.default_value);
      break;
    default:
      break;
    }
  }

}

template <class IdType, int cfg_size>
bool ConfigBase<IdType, cfg_size>::readValues(FILE *file) {
  resetValues();
  std::array<char, 512> buff{};
  bool valid = true, framed = false, complete = false, recognized = false;
  while (valid && fgets(buff.data(), buff.size(), file)) {
    if (!strchr(buff.data(), '\n') && !feof(file)) { valid = false; break; }
    if (strcmp(buff.data(), startMarker) == 0) { framed = true; continue; }
    if (strcmp(buff.data(), endMarker) == 0) { complete = true; continue; }
    char *caption = nullptr, *value = nullptr;
    if (!parseLine(buff.data(), &caption, &value)) {
      const char *first = buff.data() + strspn(buff.data(), " \t\r\n");
      valid = !*first || *first == '#';
      continue;
    }
    for (auto &entry : cfg) {
      if (strcmp(caption, entry.caption) != 0) continue;
      recognized = true;
      char *end = nullptr;
      errno = 0;
      switch (entry.type) {
      case EntryType::STRING:
        valid = strlen(value) < entry.max_size;
        if (valid) strlcpy(static_cast<char *>(entry.value), value, entry.max_size);
        break;
      case EntryType::DOUBLE: {
        double n = strtod(value, &end);
        valid = !errno && end != value && !*end && std::isfinite(n);
        if (valid) *static_cast<double *>(entry.value) = n;
        break;
      }
      case EntryType::INT:
      case EntryType::INT64:
      case EntryType::BYTE: {
        int64_t n = strtoll(value, &end, 10);
        valid = !errno && end != value && !*end;
        if (!valid) break;
        if (entry.type == EntryType::INT64) *static_cast<int64_t *>(entry.value) = n;
        if (entry.type == EntryType::INT) {
          valid = n >= INT32_MIN && n <= INT32_MAX;
          if (valid) *static_cast<int32_t *>(entry.value) = n;
        }
        if (entry.type == EntryType::BYTE) {
          valid = n >= INT8_MIN && n <= INT8_MAX;
          if (valid) *static_cast<int8_t *>(entry.value) = n;
        }
        break;
      }
      case EntryType::FONTS_DB: break;
      }
      break;
    }
  }
  valid = valid && recognized && !ferror(file) && (!framed || complete);
  return fclose(file) == 0 && valid;
}

template <class IdType, int cfg_size>
auto ConfigBase<IdType, cfg_size>::read(bool readOnly) -> bool {
  this->readOnly = readOnly;
  modified = false;
  recoveredBackup = false;
  FILE *file = fopen(config_filename.c_str(), "r");
  const bool missing = !file && errno == ENOENT;
  if (!file && !missing) return false;
  if (!file || !readValues(file)) {
    const auto backup = config_filename + ".bak";
    if (FILE *prior = fopen(backup.c_str(), "r")) {
      if (!readValues(prior)) return false;
      recoveredBackup = true;
    } else {
      if (!missing || errno != ENOENT || readOnly) return false;
      resetValues();
      if (!save(true)) return false;
    }
  }
  for (const auto &entry : cfg) {
    if (entry.type != EntryType::FONTS_DB) continue;
    const int8_t index = entry.default_value ? *static_cast<const int8_t *>(entry.default_value) : 0;
    HimemString family;
    if constexpr (requires { IdType::READING_FONT_FAMILY; }) get(IdType::READING_FONT_FAMILY, family);
    auto *faces = static_cast<FontsDB *>(entry.value);
    if (!faces->load(index, family.c_str())) return false;
#if INKPLATE_6PLUS || TOUCH_TRIAL
    if constexpr (requires { IdType::READING_FONT_FAMILY; }) {
      if (!readOnly && family.empty() && faces->getStandardFontCount()) {
        family = faces->getStandardFontName(faces->resolveFamily(index, ""));
        put(IdType::READING_FONT_FAMILY, family);
        if (!save()) LOG_W("Reading font preference will be saved with the next settings change");
      }
    }
#endif
  }
  return true;
}

// ----- save() -----

template <class IdType, int cfg_size>
auto ConfigBase<IdType, cfg_size>::save(bool force) -> bool {
  if (readOnly) return false;
  if (!force && !modified) return true;
  const std::string pending = config_filename + ".new", backup = config_filename + ".bak";
  FILE *file = fopen(pending.c_str(), "w");
  if (!file) return false;
  bool ok = fputs(startMarker, file) >= 0;
  if (comment) ok = ok && fputs("# EPub-InkPlate settings\n", file) >= 0;
  for (const auto &entry : cfg) {
    if (!ok) break;
    int written = 0;
    switch (entry.type) {
    case EntryType::STRING: {
      const char *v = static_cast<const char *>(entry.value);
      if (strpbrk(v, "\n\r")) { ok = false; break; }
      written = fprintf(file, "%s = \"%s\"\n", entry.caption, v);
      break;
    }
    case EntryType::INT:
      written = fprintf(file, "%s = %" PRId32 "\n", entry.caption, *static_cast<int32_t *>(entry.value));
      break;
    case EntryType::INT64:
      written = fprintf(file, "%s = %" PRId64 "\n", entry.caption, *static_cast<int64_t *>(entry.value));
      break;
    case EntryType::BYTE:
      written = fprintf(file, "%s = %d\n", entry.caption, int(*static_cast<int8_t *>(entry.value)));
      break;
    case EntryType::DOUBLE:
      written = fprintf(file, "%s = %.12g\n", entry.caption, *static_cast<double *>(entry.value));
      break;
    case EntryType::FONTS_DB: break;
    }
    ok = ok && written >= 0;
  }
  ok = ok && fputs(endMarker, file) >= 0 && fflush(file) == 0 && fsync(fileno(file)) == 0;
  if (fclose(file) != 0) ok = false;
  if (!ok) return false;
  struct stat st{};
  const bool live = stat(config_filename.c_str(), &st) == 0;
  if (!live && errno != ENOENT) return false;
  if (live && recoveredBackup) {
    if (unlink(config_filename.c_str())) return false;
  } else if (live) {
    if (unlink(backup.c_str()) && errno != ENOENT) return false;
    if (rename(config_filename.c_str(), backup.c_str())) return false;
  }
  if (rename(pending.c_str(), config_filename.c_str())) {
    if (live && !recoveredBackup) rename(backup.c_str(), config_filename.c_str());
    return false;
  }
  recoveredBackup = false;
  modified = false;
  return true;
}

#if DEBUGGING

  // ----- show() -----

  template <class IdType, int cfg_size>
  void ConfigBase<IdType, cfg_size>::show() {
    LOG_D("Configuration");
    LOG_D("-------------");
    for (auto entry : cfg) {
      switch (entry.type) {
      case EntryType::STRING:
        LOG_D("{} = <text setting>", entry.caption);
        break;
      case EntryType::INT:
        LOG_D("{} = {}", entry.caption, *(int32_t *)entry.value);
        break;
      case EntryType::INT64:
        LOG_D("{} = {}", entry.caption, *(int64_t *)entry.value);
        break;
      case EntryType::FONTS_DB:
        LOG_D("{} = <FontsDB>", entry.caption);
        break;
      case EntryType::DOUBLE:
        LOG_D("{} = {}", entry.caption, *(double *)entry.value);
        break;
      case EntryType::BYTE:
        LOG_D("{} = {}", entry.caption, *(int8_t *)entry.value);
        break;
      default:
        break;
      }
    }
    LOG_D("---");
  }
#endif
