#pragma once
#include "global.hpp"

#if INKPLATE_6PLUS || TOUCH_TRIAL
#include "controllers/event_mgr.hpp"
#include "viewers/page.hpp"
#include "viewers/reader_icons.hpp"

namespace ReaderShell {
enum class Tab { Library, Online, Storage };
// Layout coordinates are in the 758 by 1024 design frame.
int x(int designX);
int y(int designY);
int designX(int actual);
int designY(int actual);
void text(Page &p, const std::string &value, int left, int baseline, int width, int pt = 10);
void center(Page &p, const std::string &value, int cx, int baseline, int pt = 10);
void box(Page &p, int left, int top, int width, int height, bool clear = false);
void rule(Page &p, int left, int top, int width, int thickness = 1);
void button(Page &p, const std::string &value, int left, int top, int width, int height, bool selected = false);
void icon(Page &p, const ReaderIcons::Icon &art, int cx, int cy, bool enabled = true);
void slider(Page &p, int left, int top, int width, int level);
int light();
void light(int level);
bool commitLight();
void status(Page &p);
void mainNav(Page &p, Tab active);
bool tapMainNav(const EventMgr::Event &event, Tab caller);
void allSettings();
void openDrawer(Tab caller);
} // namespace ReaderShell
#endif
