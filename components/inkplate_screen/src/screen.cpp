// Copyright (c) 2020 Guy Turcotte
//
// MIT License. Look at file licenses.txt for details.

// Using GTK on Linux to emulate InkPlate screen
//
// As all GTK related code is located in this module, we also implement
// some part of the event manager code here...

#define __SCREEN__ 1
#include "screen.hpp"

#include "esp.hpp"
#if INKPLATE_6PLUS
#include "reader_trace.hpp"
#include "reader_paths.hpp"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "panel_frontlight.hpp"
#include "original_panel_power.hpp"
#include <cerrno>
#include <cstdio>

namespace {
// The original driver's two waveform overloads use the same pixels with different strides.
// These typed views borrow the screen's PSRAM allocation for the lifetime of the singleton.
template <typename Format>
class OriginalFrame final : public Format {
public:
  OriginalFrame(int32_t bytes, uint8_t *const &pixels)
    : Format(EInk6PLUS::WIDTH, EInk6PLUS::HEIGHT, bytes), pixels(pixels) {}
  uint8_t *get_data() override { return pixels; }
private:
  uint8_t *const &pixels;
};
}
#endif

#include <iomanip>

#define BYTES_PER_PIXEL 3

Screen        Screen::singleton;

uint16_t      Screen::width;
uint16_t      Screen::height;
uint16_t      Screen::yOffset;

const uint8_t Screen::LUT1BIT[8]     = { 0x80, 0x40, 0x20, 0x10, 0x08, 0x04, 0x02, 0x01 };
const uint8_t Screen::LUT1BIT_INV[8] = { 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80 };

#define SELECT(resolution)                                                                               \
        if (orientation == Orientation::LEFT) {                                                          \
          CODE(resolution, Left);                                                                        \
        } else if (orientation == Orientation::RIGHT) {                                                  \
          CODE(resolution, Right);                                                                       \
        } else if (orientation == Orientation::BOTTOM) {                                                 \
          CODE(resolution, Bottom);                                                                      \
        } else {                                                                                         \
          CODE(resolution, Top);                                                                         \
        }

#define NIBBLE(k, p) (((k & 1) ? (bitmapData[p] & 0x0F) : (bitmapData[p] >> 4)) << 4)
#define NIBBLE2(k, p) (((k & 1) ? ((bitmapData[p] & 0x0F) >> 1) : (bitmapData[p] >> 5)))

auto Screen::drawPicture(PicturePtr &picture, Pos pos) -> void {
  if (!frameBuffer1Bit && !frameBuffer3Bit) return;

  auto dim        = picture->getDim();
  auto bitmapData = picture->getBitmap();
  auto bpp        = picture->getBitsPerPixel();

  if (pos.x > width) { pos.x = 0; }
  if (pos.y > height) { pos.y = 0; }

  uint32_t xMax = pos.x + dim.width;
  uint32_t yMax = pos.y + dim.height;

  if (yMax > height) { yMax = height; }
  if (xMax > width) { xMax = width; }

  if (pixelResolution == PixelResolution::ONE_BIT) {
    static int16_t err[1201]; // This is the maximum width of all Inkplate devices + 1
    int16_t        error;
    memset(err, 0, 1201 * 2);

    if (bpp == 4) {
      uint16_t w = ((dim.width + 1) & 0xFFFE) >> 1; // Round up to even number of pixels
      // LOG_I("Two last nibbles from the first line: {:#04x} {:#04x}", NIBBLE(0, w-1), NIBBLE(1, w-1));
      #define CODE(resolution, orientation)                                                                    \
              for (int j = pos.y, q = 0; j < yMax; j++, q++) {                                                 \
                for (int i = pos.x, p = q * w, k = 0; i < (xMax - 1); i++, k++) {                              \
                  int32_t v = NIBBLE(k, p) + err[k + 1];                                                       \
                  if (v > 128) {                                                                               \
                    error = (v - 255);                                                                         \
                    setPixelO ## orientation ## resolution(i, j, 0);                                           \
                  } else {                                                                                     \
                    error = v;                                                                                 \
                    setPixelO ## orientation ## resolution(i, j, 1);                                           \
                  }                                                                                            \
                  if (k != 0) {                                                                                \
                    err[k - 1] += error / 8;                                                                   \
                  }                                                                                            \
                  err[k] += 3 * error / 8;                                                                     \
                  err[k + 1] = error / 8;                                                                      \
                  err[k + 2] += 3 * error / 8;                                                                 \
                  if (k & 1) { ++p; }                                                                          \
                }                                                                                              \
              }

      SELECT(1Bit);
      #undef CODE
    }
    else {
      #define CODE(resolution, orientation)                                                                    \
              for (int j = pos.y, q = 0; j < yMax; j++, q++) {                                                 \
                for (int i = pos.x, p = q * dim.width, k = 0; i < (xMax - 1); i++, p++, k++) {                 \
                  int32_t v = bitmapData[p] + err[k + 1];                                                      \
                  if (v > 128) {                                                                               \
                    error = (v - 255);                                                                         \
                    setPixelO ## orientation ## resolution(i, j, 0);                                           \
                  } else {                                                                                     \
                    error = v;                                                                                 \
                    setPixelO ## orientation ## resolution(i, j, 1);                                           \
                  }                                                                                            \
                  if (k != 0) {                                                                                \
                    err[k - 1] += error / 8;                                                                   \
                  }                                                                                            \
                  err[k] += 3 * error / 8;                                                                     \
                  err[k + 1] = error / 8;                                                                      \
                  err[k + 2] += 3 * error / 8;                                                                 \
                }                                                                                              \
              }

      SELECT(1Bit);
      #undef CODE
    }
  } else {
    if (bpp == 4) {
      uint16_t w = ((dim.width + 1) & 0xFFFE) >> 1; // Round up to even number of pixels
      #define CODE(resolution, orientation)                                                                    \
              for (int j = pos.y, q = 0; j < yMax; j++, q++) {                                                 \
                for (int i = pos.x, p = q * w, k = 0; i < xMax; i++, k++) {                                    \
                  int8_t v = NIBBLE2(k, p);                                                                    \
                  setPixelO ## orientation ## resolution(i, j, v);                                             \
                  if (k & 1) { ++p; }                                                                          \
                }                                                                                              \
              }

      SELECT(3Bit);
      #undef CODE
    } else {
      #define CODE(resolution, orientation)                                                                    \
              for (int j = pos.y, q = 0; j < yMax; j++, q++) {                                                 \
                for (int i = pos.x, p = q * dim.width; i < xMax; i++, p++) {                                   \
                  int8_t v = bitmapData[p] >> 5;                                                               \
                  setPixelO ## orientation ## resolution(i, j, v);                                             \
                }                                                                                              \
              }
      SELECT(3Bit);
      #undef CODE
    }
  }
}

#undef NIBBLE
#undef NIBBLE2

auto Screen::drawRectangle(Dim dim, Pos pos, uint8_t color) -> void {
  if (!frameBuffer1Bit && !frameBuffer3Bit) return;
  if (pos.x >= width || pos.y >= height || !dim.width || !dim.height) return;
  uint32_t xMax = pos.x + dim.width;
  uint32_t yMax = pos.y + dim.height;

  if (yMax > height) { yMax = height; }
  if (xMax > width) { xMax = width; }

  #define CODE(resolution, orientation)                                                                    \
          for (int i = pos.x; i < xMax; i++) {                                                             \
            setPixelO ## orientation ## resolution(i, pos.y, color);                                       \
            setPixelO ## orientation ## resolution(i, yMax - 1, color);                                    \
          }                                                                                                \
          for (int j = pos.y; j < yMax; j++) {                                                             \
            setPixelO ## orientation ## resolution(pos.x, j, color);                                       \
            setPixelO ## orientation ## resolution(xMax - 1, j, color);                                    \
          }

  if (pixelResolution == PixelResolution::ONE_BIT) {
    color = color == Color::BLACK ? 1 : 0;
    SELECT(1Bit);
  } else {
    #if INKPLATE_6PLUS || INKPLATE_6PLUS_V2 || INKPLATE_6FLICK || INKPLATE_10_V2
      color = color == Color::BLACK ? 0 : 7;
    #endif

    SELECT(3Bit);
  }

  #undef CODE
}

auto Screen::drawArc(uint16_t xMid, uint16_t yMid, uint8_t radius, Corner corner, uint8_t color)
-> void {
  int16_t f     = 1 - radius;
  int16_t ddF_x = 1;
  int16_t ddF_y = -2 * radius;
  int16_t x     = 0;
  int16_t y     = radius;

  #define CODE(resolution, orientation)                                                              \
          while (x < y) {                                                                                  \
            if (f >= 0) {                                                                                  \
              y--;                                                                                         \
              ddF_y += 2;                                                                                  \
              f += ddF_y;                                                                                  \
            }                                                                                              \
            x++;                                                                                           \
            ddF_x += 2;                                                                                    \
            f += ddF_x;                                                                                    \
                                                                                                   \
            switch (corner) {                                                                              \
            case Corner::TOP_LEFT:                                                                         \
              setPixelO ## orientation ## resolution(xMid - x, yMid - y, color);                               \
              setPixelO ## orientation ## resolution(xMid - y, yMid - x, color);                               \
              break;                                                                                       \
                                                                                                   \
            case Corner::TOP_RIGHT:                                                                        \
              setPixelO ## orientation ## resolution(xMid + x, yMid - y, color);                               \
              setPixelO ## orientation ## resolution(xMid + y, yMid - x, color);                               \
              break;                                                                                       \
                                                                                                   \
            case Corner::LOWER_LEFT:                                                                       \
              setPixelO ## orientation ## resolution(xMid - x, yMid + y, color);                               \
              setPixelO ## orientation ## resolution(xMid - y, yMid + x, color);                               \
              break;                                                                                       \
                                                                                                   \
            case Corner::LOWER_RIGHT:                                                                      \
              setPixelO ## orientation ## resolution(xMid + x, yMid + y, color);                               \
              setPixelO ## orientation ## resolution(xMid + y, yMid + x, color);                               \
              break;                                                                                       \
            }                                                                                              \
          }

  if (pixelResolution == PixelResolution::ONE_BIT) {
    SELECT(1Bit);
  } else {
    SELECT(3Bit);
  };

  #undef CODE
}

void Screen::drawRoundRectangle(Dim dim, Pos pos,
                                uint8_t color) //, bool show)
{
  if (!frameBuffer1Bit && !frameBuffer3Bit) return;
  if (pos.x >= width || pos.y >= height) return;
  dim.width = std::min<uint16_t>(width - pos.x, dim.width);
  dim.height = std::min<uint16_t>(height - pos.y, dim.height);
  if (dim.width < 22 || dim.height < 22) return drawRectangle(dim, pos, color);
  int16_t xMax = pos.x + dim.width;
  int16_t yMax = pos.y + dim.height;

  if (yMax > height) { yMax = height; }
  if (xMax > width) { xMax = width; }

  #define CODE(resolution, orientation)                                                              \
          for (int i = pos.x + 10; i < xMax - 10; i++) {                                                   \
            setPixelO ## orientation ## resolution(i, pos.y, color);                                           \
            setPixelO ## orientation ## resolution(i, yMax - 1, color);                                        \
          }                                                                                                \
          for (int j = pos.y + 10; j < yMax - 10; j++) {                                                   \
            setPixelO ## orientation ## resolution(pos.x, j, color);                                           \
            setPixelO ## orientation ## resolution(xMax - 1, j, color);                                        \
          }

  if (pixelResolution == PixelResolution::ONE_BIT) {
    color = color == Color::BLACK ? 1 : 0;
    SELECT(1Bit);
  } else {
    #if INKPLATE_6PLUS || INKPLATE_6PLUS_V2 || INKPLATE_6FLICK || INKPLATE_10_V2
      color = color == Color::BLACK ? 0 : 7;
    #endif

    SELECT(3Bit);
  }

  #undef CODE

  drawArc(pos.x + 10,             pos.y + 10,              10, Corner::TOP_LEFT,    color);
  drawArc(pos.x + dim.width - 11, pos.y + 10,              10, Corner::TOP_RIGHT,   color);
  drawArc(pos.x + 10,             pos.y + dim.height - 11, 10, Corner::LOWER_LEFT,  color);
  drawArc(pos.x + dim.width - 11, pos.y + dim.height - 11, 10, Corner::LOWER_RIGHT, color);
}

// High performance Colorize a rectangle in the frame buffer
// Does not work with Inkplate-10 and 10_V2 as the screen width is not a multiple of 32.

#if !(INKPLATE_10 || INKPLATE_10_V2)

  auto Screen::lowColorize3Bit(Dim dim, Pos pos, uint8_t color) -> void {
    if (!frameBuffer3Bit) return;
    uint32_t *temp =
      ((uint32_t *)(&(frameBuffer3Bit->get_data())[frameBuffer3Bit->get_line_size() * pos.y])) +
      (pos.x >> 3);

    uint32_t color_mask;
    uint16_t line_size_32 = frameBuffer3Bit->get_line_size() >> 2; // 32 bits count
    // int16_t  in_size_32   = (static_cast<int16_t>(dim.width) - (8 - (pos.x & 0x07)) -
    // ((static_cast<int16_t>(dim.width) + pos.x - 1) & 0x07) + 1) / 8;
    int16_t in_size_32 =
      ((dim.width + (pos.x & 0x07) + (8 - ((dim.width + pos.x - 1) & 0x07))) >> 3) - 2;
    uint16_t remaining_line_width_32 = line_size_32 - in_size_32 - 2;

    LOG_D("Line Size: {}, in_size: {}, remaining: {}", line_size_32, in_size_32,
          remaining_line_width_32);
    LOG_D("Pos: [{}, {}], Dim: [{}, {}]", pos.x, pos.y, dim.width, dim.height);

    color_mask = color | (color << 4);
    color_mask |= (color_mask << 8);
    color_mask |= (color_mask << 16);

    uint32_t first_mask = ~(0x77777777 << ((pos.x & 0x07) << 2));
    uint32_t last_mask  = ~(0x77777777u >> ((7 - ((pos.x + dim.width - 1) & 0x07)) << 2));

    LOG_D("Masks: {:#010x}, {:010x}, {:010x}", first_mask, last_mask, color_mask);

    if (in_size_32 < 0) { // All pixels in a row are in the same 32 bits word
      first_mask &= last_mask;
      color_mask &= ~first_mask;
      for (uint16_t i = 0; i < dim.height; i++) {
        *temp = (*temp & first_mask) | color_mask;
        temp += line_size_32;
      }
    } else {
      for (uint16_t i = 0; i < dim.height; i++) {
        *temp = (*temp & first_mask) | (color_mask & ~first_mask);
        temp++;
        for (int16_t j = 0; j < in_size_32; j++) {
          *temp++ = color_mask;
        }
        *temp = (*temp & last_mask) | (color_mask & ~last_mask);
        temp += remaining_line_width_32 + 1;
      }
    }
  }

  auto Screen::lowColorize1Bit(Dim dim, Pos pos, uint8_t color) -> void {
    if (!frameBuffer1Bit) return;
    uint32_t *temp =
      ((uint32_t *)(&(frameBuffer1Bit->get_data())[frameBuffer1Bit->get_line_size() * pos.y])) +
      (pos.x >> 5);

    uint16_t line_size_32 = frameBuffer1Bit->get_line_size() >> 2; // 32 bits count
    int16_t  in_size_32 =
      ((dim.width + (pos.x & 0x1F) + (32 - ((dim.width + pos.x - 1) & 0x1F))) >> 5) - 2;
    uint16_t remaining_line_width_32 = line_size_32 - in_size_32 - 2;

    LOG_D("Line Size: {}, in_size: {}, remaining: {}", line_size_32, in_size_32,
          remaining_line_width_32);
    LOG_D("Pos: [{}, {}], Dim: [{}, {}]", pos.x, pos.y, dim.width, dim.height);

    if (color == 1) {
      uint32_t first_mask = 0xFFFFFFFF << (pos.x & 0x1F);
      uint32_t last_mask  = 0xFFFFFFFFu >> (31 - ((pos.x + dim.width - 1) & 0x1F));

      LOG_D("Masks: {:#010x}, {:#010x}", first_mask, last_mask);

      if (in_size_32 < 0) {
        first_mask &= last_mask;
        for (uint16_t i = 0; i < dim.height; i++) {
          *temp |= first_mask;
          temp += line_size_32;
        }
      } else {
        for (uint16_t i = 0; i < dim.height; i++) {
          *temp++ |= first_mask;
          for (int16_t j = 0; j < in_size_32; j++) {
            *temp++ = 0xFFFFFFFF;
          }
          *temp++ |= last_mask;
          temp += remaining_line_width_32;
        }
      }
    } else {
      uint32_t first_mask = ~(0xFFFFFFFF << (pos.x & 0x1F));
      uint32_t last_mask  = ~(0xFFFFFFFFu >> (31 - ((pos.x + dim.width - 1) & 0x1F)));

      LOG_D("Masks: {:#010x}, {:#010x}", first_mask, last_mask);

      if (in_size_32 < 0) {
        first_mask |= last_mask;
        for (uint16_t i = 0; i < dim.height; i++) {
          *temp &= first_mask;
          temp += line_size_32;
        }
      } else {
        for (uint16_t i = 0; i < dim.height; i++) {
          *temp++ &= first_mask;
          for (int16_t j = 0; j < in_size_32; j++) {
            *temp++ = 0;
          }
          *temp++ &= last_mask;
          temp += remaining_line_width_32;
        }
      }
    }
  }

#endif

auto Screen::colorizeRegion(Dim dim, Pos pos,
                            uint8_t color) -> void //, bool show)
{
  if (!frameBuffer1Bit && !frameBuffer3Bit) return;
  if (pos.x >= width || pos.y >= height || !dim.width || !dim.height) return;
  dim.width = std::min<uint16_t>(width - pos.x, dim.width);
  dim.height = std::min<uint16_t>(height - pos.y, dim.height);
  #if !(INKPLATE_10 || INKPLATE_10_V2)
    if (pixelResolution == PixelResolution::ONE_BIT) {
      color = color == Color::BLACK ? 1 : 0;

      switch (orientation) {
      case Orientation::BOTTOM:
        lowColorize1Bit(dim, pos, color);
        break;
      case Orientation::TOP:
        lowColorize1Bit(dim, Pos(width - (pos.x + dim.width), height - (pos.y + dim.height)), color);
        break;
      case Orientation::LEFT:
        lowColorize1Bit(Dim(dim.height, dim.width), Pos(pos.y, width - (pos.x + dim.width)), color);
        break;
      case Orientation::RIGHT:
        lowColorize1Bit(Dim(dim.height, dim.width), Pos(height - (pos.y + dim.height), pos.x), color);
        break;
      }
    } else {
      #if INKPLATE_6PLUS || INKPLATE_6PLUS_V2 || INKPLATE_6FLICK
        color = color == Color::BLACK ? 0 : 7;
      #endif
      switch (orientation) {
      case Orientation::BOTTOM:
        lowColorize3Bit(dim, pos, color);
        break;
      case Orientation::TOP:
        lowColorize3Bit(dim, Pos(width - (pos.x + dim.width), height - (pos.y + dim.height)), color);
        break;
      case Orientation::LEFT:
        lowColorize3Bit(Dim(dim.height, dim.width), Pos(pos.y, width - (pos.x + dim.width)), color);
        break;
      case Orientation::RIGHT:
        lowColorize3Bit(Dim(dim.height, dim.width), Pos(height - (pos.y + dim.height), pos.x), color);
        break;
      }
    }

  #else
    int16_t xMax = pos.x + dim.width;
    int16_t yMax = pos.y + dim.height;

    if (yMax > height) { yMax = height; }
    if (xMax > width) { xMax = width; }

    #define CODE(resolution, orientation)                                                            \
            for (int j = pos.y; j < yMax; j++) {                                                           \
              for (int i = pos.x; i < xMax; i++) {                                                         \
                setPixelO ## orientation ## resolution(i, j, color);                                           \
              }                                                                                            \
            }

    if (pixelResolution == PixelResolution::ONE_BIT) {
      color = color == Color::BLACK ? 1 : 0;
      SELECT(1Bit);
    } else {
      color = color == Color::BLACK ? 0 : 7;
      SELECT(3Bit);
    }

    #undef CODE

  #endif
}

auto Screen::drawGlyph(const unsigned char *bitmapData, Dim dim, Pos pos, uint16_t pitch) -> void {
  if (!frameBuffer1Bit && !frameBuffer3Bit) return;
  int xMax = pos.x + dim.width;
  int yMax = pos.y + dim.height;

  if (yMax > height) { yMax = height; }
  if (xMax > width) { xMax = width; }

  if (pixelResolution == PixelResolution::ONE_BIT) {
    #define CODE(resolution, orientation)                                                              \
            for (uint32_t j = pos.y, q = 0; j < yMax; j++, q++) {                                            \
              for (uint32_t i = pos.x, p = (q * pitch) << 3; i < xMax; i++, p++) {                           \
                uint8_t v = bitmapData[p >> 3] &LUT1BIT[p & 7];                                             \
                if (v) setPixelO ## orientation ## resolution(i, j, 1);                                          \
              }                                                                                              \
            }
    SELECT(1Bit);
    #undef CODE
  } else {
    #define CODE(resolution, orientation)                                                              \
            for (uint32_t j = pos.y, q = 0; j < yMax; j++, q++) {                                            \
              for (uint32_t i = pos.x, p = q * pitch; i < xMax; i++, p++) {                                  \
                uint8_t v = 7 - (bitmapData[p] >> 5);                                                        \
                if (v != 7) setPixelO ## orientation ## resolution(i, j, v);                                     \
              }                                                                                              \
            }
    SELECT(3Bit);
    #undef CODE
  }
}

#if INKPLATE_6PLUS
bool Screen::setup(PixelResolution resolution, Orientation orient) {
  setOrientation(orient);
  if (setPixelResolution(resolution, true)) return true;
  // A previously saved gray preference can exceed the currently available contiguous PSRAM.
  return resolution != PixelResolution::ONE_BIT && setPixelResolution(PixelResolution::ONE_BIT, true);
}

void Screen::refuseNextFixtureModeAllocation() {
  if (ReaderPaths::fixtureProfile) refuseFixtureMode = true;
}

bool Screen::setPixelResolution(PixelResolution resolution, bool force) {
  if (resolution != PixelResolution::ONE_BIT && resolution != PixelResolution::THREE_BITS) {
    errno = EINVAL;
    return false;
  }
  if (!force && framePixels && resolution == pixelResolution) return true;

  const bool mono = resolution == PixelResolution::ONE_BIT;
  const size_t required = mono ? EInk6PLUS::BITMAP_SIZE_1BIT : EInk6PLUS::BITMAP_SIZE_3BIT;
  const bool refuse = ReaderPaths::fixtureProfile && refuseFixtureMode && resolution != pixelResolution;
  if (refuse) refuseFixtureMode = false;
  if (refuse || required > frameCapacity) {
    auto *replacement = refuse ? nullptr : static_cast<uint8_t *>(heap_caps_realloc(
        framePixels, required, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!replacement) {
      std::printf("RRTRACE display-buffer %d,%d,%u,%d\n", int(resolution), int(pixelResolution),
                  unsigned(required), ENOMEM);
      errno = ENOMEM;
      return false;
    }
    framePixels = replacement;
    frameCapacity = required;
  }

  static OriginalFrame<FrameBuffer1Bit> monoFrame(EInk6PLUS::BITMAP_SIZE_1BIT, framePixels);
  static OriginalFrame<FrameBuffer3Bit> grayFrame(EInk6PLUS::BITMAP_SIZE_3BIT, framePixels);
  frameBuffer1Bit = mono ? &monoFrame : nullptr;
  frameBuffer3Bit = mono ? nullptr : &grayFrame;
  pixelResolution = resolution;
  clear();
  setYOffset();
  forceFullUpdate();
  lastWaveCompleted = false;
  updateFailure = UpdateFailure::None;
  return true;
}
#else
auto Screen::setup(PixelResolution resolution, Orientation orientation) -> void {
  setOrientation(orientation);
  setPixelResolution(resolution, true);
  clear();
}

auto Screen::setPixelResolution(PixelResolution resolution, bool force) -> void {
  if (force || (pixelResolution != resolution)) {
    pixelResolution = resolution;
    if (pixelResolution == PixelResolution::ONE_BIT) {

      if (frameBuffer3Bit != nullptr) {
        free(frameBuffer3Bit);
        frameBuffer3Bit = nullptr;
      }

      if (!frameBuffer1Bit) frameBuffer1Bit = e_ink.new_frame_buffer_1bit();
      if (frameBuffer1Bit) {
        frameBuffer1Bit->clear();
      }
      partialCount = 0;
    } else {
      if (frameBuffer1Bit != nullptr) {
        free(frameBuffer1Bit);
        frameBuffer1Bit = nullptr;
      }

      if (!frameBuffer3Bit) frameBuffer3Bit = e_ink.new_frame_buffer_3bit();
      if (frameBuffer3Bit) {
        frameBuffer3Bit->clear();
      }
    }
  }

  setYOffset();
}
#endif

#if INKPLATE_6PLUS
const uint8_t *Screen::fixturePortraitPixels() const {
  if (!ReaderPaths::fixtureProfile || pixelResolution != PixelResolution::ONE_BIT ||
      orientation != Orientation::RIGHT || !frameBuffer1Bit ||
      width != 758 || height != 1024 || frameBuffer1Bit->get_data_size() != width * (height / 8))
    return nullptr;
  return frameBuffer1Bit->get_data();
}

void Screen::update(bool noFull) {
  const auto start = esp_timer_get_time();
  const bool mono = pixelResolution == PixelResolution::ONE_BIT;
  const bool partial = mono && panelBaseline && (noFull || (!cleanEveryPage && partialCount > 0));
  const int mode = partial ? 1 : mono ? 0 : 2;
  if (!framePixels) {
    lastWaveCompleted = false;
    updateFailure = UpdateFailure::NoBuffer;
    std::printf("RRTRACE display-panel %d,%d\n", mode, int(updateFailure));
    return;
  }
  bool blocking = false;
  auto blockInput = [&] {
    if (!blocking) {
      blocking = true;
      if (blockingUpdateObserver) blockingUpdateObserver(true);
    }
  };
  // Preserve queued-input suppression during long refreshes at high brightness.
  if (!partial || PanelFrontlight::selected > 32) blockInput();
  auto verifyLamp = [&] {
    if (PanelFrontlight::matchesSelected()) return true;
    blockInput();
    return PanelFrontlight::writeSelected();
  };
  ReaderTrace::mark(ReaderTrace::Point::Refresh, mode, -1);
  bool ready = verifyLamp();
  updateFailure = ready ? UpdateFailure::None : UpdateFailure::LampBefore;
  if (ready) {
    ready = OriginalPanelPower::start(blockInput);
    if (!ready) updateFailure = UpdateFailure::PowerGood;
  }
  if (ready) {
    if (partial) e_ink.partial_update(*frameBuffer1Bit);
    else if (mono) e_ink.update(*frameBuffer1Bit);
    else e_ink.update(*frameBuffer3Bit);
    OriginalPanelPower::finished();
    ready = verifyLamp();
    if (!ready) updateFailure = UpdateFailure::LampAfter;
  }
  if (!ready) {
    panelBaseline = false;
    partialCount = 0;
  } else if (partial) {
    if (partialCount > 0) --partialCount;
    ++partialUpdates;
  } else {
    panelBaseline = mono;
    partialCount = PARTIAL_COUNT_ALLOWED;
    ++fullUpdates;
  }
  lastWaveCompleted = ready;
  if (blocking && blockingUpdateObserver) blockingUpdateObserver(false);
  if (!lastWaveCompleted) std::printf("RRTRACE display-panel %d,%d\n", mode, int(updateFailure));
  ReaderTrace::mark(ReaderTrace::Point::Refresh, mode, lastWaveCompleted ? (esp_timer_get_time() - start) / 1000 : -2);
}
#endif

auto Screen::setOrientation(Orientation orient) -> void {
  orientation = orient;

  if ((orientation == Orientation::LEFT) || (orientation == Orientation::RIGHT)) {
    width  = e_ink.get_height();
    height = e_ink.get_width();
  } else {
    width  = e_ink.get_width();
    height = e_ink.get_height();
  }

  setYOffset();
}

auto Screen::setYOffset() -> void {
  yOffset = 0;

  if (orientation == Orientation::TOP) {
    if (pixelResolution == PixelResolution::ONE_BIT) {
      yOffset = ((height + 7) & 0xFFF8) - height;
    } else {
      yOffset = ((height + 1) & 0xFFFE) - height;
    }
  }

  LOG_I("Setting yOffset to {}", yOffset);
}

auto Screen::pageFingerprint() const -> uint32_t {
  // Test sessions select portrait RIGHT, 1-bit. Exclude top and bottom 64 pixels.
  if (pixelResolution != PixelResolution::ONE_BIT || orientation != Orientation::RIGHT ||
      !frameBuffer1Bit) return 0;
  const auto *data = frameBuffer1Bit->get_data();
  const size_t stride = frameBuffer1Bit->get_line_size();
  uint32_t hash = 2166136261u;
  for (size_t base = 0; base + stride <= frameBuffer1Bit->get_data_size(); base += stride) {
    for (size_t i = 8; i + 8 < stride; ++i) hash = (hash ^ data[base + i]) * 16777619u;
  }
  return hash;
}
