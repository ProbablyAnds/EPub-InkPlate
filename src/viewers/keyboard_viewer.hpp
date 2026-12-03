// Copyright (c) 2020 Guy Turcotte
// MIT License. Look at file licenses.txt for details.
#pragma once

#include "controllers/event_mgr.hpp"
#include <string>

#if INKPLATE_6PLUS || INKPLATE_6PLUS_V2 || INKPLATE_6FLICK || TOUCH_TRIAL
class Page;
class KeyboardViewer {
public:
  enum class Result { EDITING, ACCEPTED, CANCELLED };
  using Preview=void (*)(Page &,const std::string &);
  void begin(const char *title,const std::string &initial,size_t limit,bool masked=false,Preview preview=nullptr);
  Result inputEvent(const EventMgr::Event &event);
  const std::string &text() const { return value; }
  void show() const;
#if INKPLATE_6PLUS || TOUCH_TRIAL
  bool compactSearch() const { return prompt=="Find by title or author" && !expanded; }
  bool clearedSearch() const { return cleared; }
#endif
  void clear() { std::fill(value.begin(), value.end(), '\0'); value.clear(); }

private:
  enum class Layout { LOWER, UPPER, NUMBERS, SYMBOLS, ACCENTS, ACCENTS_UPPER };
  Layout layout = Layout::LOWER;
  std::string prompt, value;
  size_t maxBytes = 0;
  bool masked = false, revealed = false;
  const char *row(unsigned index) const;
  void paintValue(Page &page) const;
  std::string key(unsigned rowIndex, unsigned column) const;
  unsigned keyCount(unsigned rowIndex) const;
#if INKPLATE_6PLUS || TOUCH_TRIAL
  bool expanded{},cleared{};
  Preview preview{};
  std::string compactDraft;
  void nativeView() const;
  Result nativeInput(const EventMgr::Event &event);
  void nativeValue(Page &page) const;
#endif
  int lastKeyRow=-1, lastKeyCol=-1;
};
#endif
