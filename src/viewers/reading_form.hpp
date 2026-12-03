#pragma once
#include "global.hpp"
#if INKPLATE_6PLUS || TOUCH_TRIAL
#include "controllers/event_mgr.hpp"
#include "models/edition_state.hpp"
#include "fonts.hpp"

class ReadingForm {
public:
  void start(bool forBook);
  // True when the caller should restore its original surface.
  bool input(const EventMgr::Event &event);
  void draw();
  void close();
private:
  enum class View { Main, More, Advanced, Families, Reset };
  View view{View::Main}, familyReturn{View::Main}, advancedReturn{View::Main};
  ReadingStyle draft{};
  ReadingScope scope{ReadingScope::Book};
  bool book{};
  int familyPage{}, loadedFamily{-1}, sampleFace{-1};
  std::unique_ptr<Fonts> preview;
  std::string feedback;
  void loadPreview();
};
#endif
