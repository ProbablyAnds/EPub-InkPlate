// Copyright (c) 2020 Guy Turcotte
//
// MIT License. Look at file licenses.txt for details.

// Using GTK on Linux to emulate InkPlate screen
//
// As all GTK related code is located in this module, we also implement
// some part of the event manager code here...

#define __SCREEN__ 1
#include "screen.hpp"

#include <iomanip>

#define BYTES_PER_PIXEL 3

Screen                    Screen::singleton;

uint16_t                  Screen::width;
uint16_t                  Screen::height;

const uint8_t             Screen::LUT1BIT[8] = { 0x80, 0x40, 0x20, 0x10, 0x08, 0x04, 0x02, 0x01 };



inline void setRgb(guchar *a, int row, int col, int stride, guchar color) {
  int p = row * stride + col * BYTES_PER_PIXEL;
  a[p] = a[p + 1] = a[p + 2] = color;
}

#define NIBBLE(k, p) static_cast<uint8_t>(((k & 1) ? (bitmapData[p] & 0x0F) : (bitmapData[p] >> 4)) << 4)

auto Screen::drawPicture(PicturePtr &picture, Pos pos) -> void {

  GdkPixbuf *pb = gtk_image_get_pixbuf(pictureData.picture);
  guchar *   g     = gdk_pixbuf_get_pixels(pb);

  auto       dim        = picture->getDim();
  auto       bitmapData = picture->getBitmap();
  auto       bpp        = picture->getBitsPerPixel();

  if (pos.x > width) { pos.x = 0; }
  if (pos.y > height) { pos.y = 0; }

  int16_t xMax = pos.x + dim.width;
  int16_t yMax = pos.y + dim.height;

  if (yMax > height) { yMax = height; }
  if (xMax > width) { xMax = width; }

  // LOG_I("Picture position: [{}, {}], dimensions: [{}, {}], bpp: {}", pos.x, pos.y, dim.width, dim.height, bpp);

  if (pixelResolution == PixelResolution::ONE_BIT) {
    // The widest surface is the portrait height after rotation. Each pixel diffuses two columns ahead.
    static int16_t err[std::max(PORTRAIT_WIDTH,PORTRAIT_HEIGHT)+2];
    int16_t        error;
    memset(err, 0, sizeof(err));

    if (bpp == 4) {
      uint16_t w = (dim.width + 1) >> 1;
      for (int j = pos.y, q = 0; j < yMax; ++j, ++q) {
        // LOG_I("Nibbles of line {}: {:#04x} <--> {:#04x} {:#04x}", q, NIBBLE(0, (q*w)), NIBBLE(0, ((q+1)*w)-1), NIBBLE(1, ((q+1)*w)-1));
        for (int i = pos.x, p = q * w, k = 0; i < (xMax - 1); ++i, ++k) {
          int32_t v = NIBBLE(k, p) + err[k + 1];
          if (v > 128) {
            error = (v - 255);
            setRgb(g, j, i, pictureData.stride, 255);
          } else {
            error = v;
            setRgb(g, j, i, pictureData.stride, 0);
          }
          if (k != 0) {
            err[k - 1] += error / 8;
          }
          err[k] += 3 * error / 8;
          err[k + 1] = error / 8;
          err[k + 2] += 3 * error / 8;

          if (k & 1) { ++p; }
        }
      }
    } else {
      for (int j = pos.y, q = 0; j < yMax; ++j, ++q) {
        for (int i = pos.x, p = q * dim.width, k = 0; i < (xMax - 1); ++i, ++p, ++k) {
          int32_t v = bitmapData[p] + err[k + 1];
          if (v > 128) {
            error = (v - 255);
            setRgb(g, j, i, pictureData.stride, 255);
          } else {
            error = v;
            setRgb(g, j, i, pictureData.stride, 0);
          }
          if (k != 0) {
            err[k - 1] += error / 8;
          }
          err[k] += 3 * error / 8;
          err[k + 1] = error / 8;
          err[k + 2] += 3 * error / 8;
        }
      }
    }
  }
  else {
    if (bpp == 4) {
      uint16_t w = (dim.width + 1) >> 1;
      for (int j = pos.y, q = 0; j < yMax; ++j, ++q) {
        for (int i = pos.x, p = q * w, k = 0; i < xMax; ++i, ++k) {
          setRgb(g, j, i, pictureData.stride, NIBBLE(k, p));
          if (k & 1) { ++p; }
        }
      }
    } else {
      for (int j = pos.y, q = 0; j < yMax; ++j, ++q) {
        for (int i = pos.x, p = q * dim.width; i < xMax; ++i, ++p) {
          setRgb(g, j, i, pictureData.stride, bitmapData[p]);
        }
      }
    }
  }
}

#undef NIBBLE

auto Screen::drawRectangle(Dim dim, Pos pos,
                           Color color) //, bool show)
-> void {
  GdkPixbuf *pb = gtk_image_get_pixbuf(pictureData.picture);
  guchar *   g     = gdk_pixbuf_get_pixels(pb);

  int16_t    xMax = pos.x + dim.width;
  int16_t    yMax = pos.y + dim.height;

  if (yMax > height) { yMax = height; }
  if (xMax > width) { xMax = width; }

  for (int i = pos.x; i < xMax; ++i) {
    setRgb(g, pos.y,    i, pictureData.stride, color);
    setRgb(g, yMax - 1, i, pictureData.stride, color);
  }
  for (int j = pos.y; j < yMax; ++j) {
    setRgb(g, j, pos.x,    pictureData.stride, color);
    setRgb(g, j, xMax - 1, pictureData.stride, color);
  }
}

auto Screen::drawArc(uint16_t xMid, uint16_t yMid, uint8_t radius, Corner corner, Color color)
-> void {
  int16_t    f    = 1 - radius;
  int16_t    ddFx = 1;
  int16_t    ddFy = -2 * radius;
  int16_t    x    = 0;
  int16_t    y    = radius;

  GdkPixbuf *pb = gtk_image_get_pixbuf(pictureData.picture);
  guchar *   g     = gdk_pixbuf_get_pixels(pb);

  // Bottom middle
  //  drawPixel(xMid, yMid + radius);

  // Top Middle
  //  drawPixel(xMid, yMid - radius);

  // Right Middle
  //  drawPixel(xMid + radius, yMid);

  // Left Middle
  //  drawPixel(xMid - radius, yMid);

  while (x < y) {
    if (f >= 0) {
      y--;
      ddFy += 2;
      f += ddFy;
    }
    ++x;
    ddFx += 2;
    f += ddFx;

    switch (corner) {
    case Corner::TOP_LEFT:
      setRgb(g, yMid - y, xMid - x, pictureData.stride, color);
      setRgb(g, yMid - x, xMid - y, pictureData.stride, color);
      break;

    case Corner::TOP_RIGHT:
      setRgb(g, yMid - y, xMid + x, pictureData.stride, color);
      setRgb(g, yMid - x, xMid + y, pictureData.stride, color);
      break;

    case Corner::LOWER_LEFT:
      setRgb(g, yMid + y, xMid - x, pictureData.stride, color);
      setRgb(g, yMid + x, xMid - y, pictureData.stride, color);
      break;

    case Corner::LOWER_RIGHT:
      setRgb(g, yMid + y, xMid + x, pictureData.stride, color);
      setRgb(g, yMid + x, xMid + y, pictureData.stride, color);
      break;
    }
  }
}

auto Screen::drawRoundRectangle(Dim dim, Pos pos,
                                Color color) //, bool show)
-> void {
  GdkPixbuf *pb = gtk_image_get_pixbuf(pictureData.picture);
  guchar *   g     = gdk_pixbuf_get_pixels(pb);

  int16_t    xMax = pos.x + dim.width;
  int16_t    yMax = pos.y + dim.height;

  if (yMax > height) { yMax = height; }
  if (xMax > width) { xMax = width; }

  for (int i = pos.x + 10; i < xMax - 10; ++i) {
    setRgb(g, pos.y,    i, pictureData.stride, color);
    setRgb(g, yMax - 1, i, pictureData.stride, color);
  }
  for (int j = pos.y + 10; j < yMax - 10; ++j) {
    setRgb(g, j, pos.x,    pictureData.stride, color);
    setRgb(g, j, xMax - 1, pictureData.stride, color);
  }

  drawArc(pos.x + 10,             pos.y + 10,              10, Corner::TOP_LEFT,    color);
  drawArc(pos.x + dim.width - 11, pos.y + 10,              10, Corner::TOP_RIGHT,   color);
  drawArc(pos.x + 10,             pos.y + dim.height - 11, 10, Corner::LOWER_LEFT,  color);
  drawArc(pos.x + dim.width - 11, pos.y + dim.height - 11, 10, Corner::LOWER_RIGHT, color);
}

auto Screen::colorizeRegion(Dim dim, Pos pos, Color color) -> void {
  GdkPixbuf *pb = gtk_image_get_pixbuf(pictureData.picture);
  guchar *   g     = gdk_pixbuf_get_pixels(pb);

  int16_t    xMax = pos.x + dim.width;
  int16_t    yMax = pos.y + dim.height;

  if (yMax > height) { yMax = height; }
  if (xMax > width) { xMax = width; }

  for (int j = pos.y; j < yMax; ++j) {
    for (int i = pos.x; i < xMax; ++i) {
      setRgb(g, j, i, pictureData.stride, color);
    }
  }
}

auto Screen::drawGlyph(const unsigned char *bitmapData, Dim dim, Pos pos, uint16_t pitch) -> void {
  GdkPixbuf *pb = gtk_image_get_pixbuf(pictureData.picture);
  guchar *   g     = gdk_pixbuf_get_pixels(pb);

  int        xMax = pos.x + dim.width;
  int        yMax = pos.y + dim.height;

  if (yMax > height) { yMax = height; }
  if (xMax > width) { xMax = width; }

  if (pixelResolution == PixelResolution::ONE_BIT) {
    for (int j = pos.y, q = 0; j < yMax; ++j, ++q) {
      for (int i = pos.x, p = (q * pitch) << 3; i < xMax; ++i, ++p) {
        // int v = (255 - bitmapData[p]);
        // if (v != 255) {
        //   v &= 0xE0; // 8 levels of grayscale
        //   setRgb(g, j, i, pictureData.stride, v);
        // }
        uint8_t v = bitmapData[p >> 3] & LUT1BIT[p & 7];
        if (v) { setRgb(g, j, i, pictureData.stride, 0); }
      }
    }
  } else {
    for (int j = pos.y, q = 0; j < yMax; ++j, ++q) {
      for (int i = pos.x, p = q * pitch; i < xMax; ++i, ++p) {
        // int v = (255 - bitmapData[p]);
        // if (v != 255) {
        //   v &= 0xE0; // 8 levels of grayscale
        //   setRgb(g, j, i, pictureData.stride, v);
        // }
        uint8_t v = (255 - bitmapData[p]) & 0xE0;
        if (v != 0xE0) { setRgb(g, j, i, pictureData.stride, v); }
      }
    }
  }
}

auto Screen::clear() -> void {
  GdkPixbuf *pb = gtk_image_get_pixbuf(pictureData.picture);
  gdk_pixbuf_fill(pb, 0xFFFFFFFF); // clear to white
}

auto Screen::test() -> void {
  static int N = 0;

  GdkPixbuf *pb = gtk_image_get_pixbuf(pictureData.picture);

  gdk_pixbuf_fill(pb, 0xFFFFFFFF); // clear to white

  guchar *g = gdk_pixbuf_get_pixels(pb);

  for (int r = 0; r < pictureData.rows; ++r)
    for (int c = 0; c < pictureData.cols; ++c)
      if ((r + N) / 20 % 2 && (c + N) / 20 % 2) { setRgb(g, r, c, pictureData.stride, 0); }

  N = (N + 1) % 100;

  update();
}

auto Screen::update(bool noFull) -> void {
  ++updates;
  gtk_widget_queue_draw(GTK_WIDGET(pictureData.picture));
}

extern void exitApp();

static auto destroyApp(GtkWidget *widget, gpointer data) -> void {
  char const *TAG = "DestroyApp";
  LOG_I("Exiting application...");
  exitApp();
  gtk_main_quit();

}

auto Screen::setup(PixelResolution resolution, Orientation orientation) -> void {
  setOrientation(orientation);
  setPixelResolution(resolution);

  #if TOUCH_TRIAL
    static GtkWidget *vbox1;
  #else
    static GtkWidget *vbox1, *hbox1;
  #endif

  gtk_init(nullptr, nullptr);

  pictureData.picture=GTK_IMAGE(gtk_image_new());
  allocatePicture();

  window = gtk_window_new(GTK_WINDOW_TOPLEVEL);

  gtk_window_set_title(GTK_WINDOW(window), "epub-inkplate");
  gtk_container_set_border_width(GTK_CONTAINER(window), 10);
  gtk_window_set_position(GTK_WINDOW(window), GTK_WIN_POS_CENTER);

  vbox1 = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
  gtk_box_set_homogeneous(GTK_BOX(vbox1), FALSE);

  #if TOUCH_TRIAL
    pictureBox = gtk_event_box_new();

    gtk_container_add(GTK_CONTAINER(pictureBox), (GtkWidget *)pictureData.picture);
    gtk_box_pack_start(GTK_BOX(vbox1), GTK_WIDGET(pictureBox), FALSE, FALSE, 0);
  #else

    gtk_box_pack_start(GTK_BOX(vbox1), GTK_WIDGET(pictureData.picture), FALSE, FALSE, 0);
    hbox1 = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);

    gtk_box_set_homogeneous(GTK_BOX(hbox1), FALSE);

    leftButton   = gtk_button_new_with_label(" < ");
    rightButton  = gtk_button_new_with_label(" > ");
    upButton     = gtk_button_new_with_label(" << ");
    downButton   = gtk_button_new_with_label(" >> ");
    selectButton = gtk_button_new_with_label("Select");
    homeButton   = gtk_button_new_with_label("DClick-Select");

    gtk_box_pack_start(GTK_BOX(hbox1), GTK_WIDGET(upButton),     FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hbox1), GTK_WIDGET(leftButton),   FALSE, TRUE,  0);
    gtk_box_pack_start(GTK_BOX(hbox1), GTK_WIDGET(rightButton),  FALSE, TRUE,  0);
    gtk_box_pack_start(GTK_BOX(hbox1), GTK_WIDGET(downButton),   FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(hbox1), GTK_WIDGET(selectButton), TRUE,  TRUE,  0);
    gtk_box_pack_start(GTK_BOX(hbox1), GTK_WIDGET(homeButton),   FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox1), GTK_WIDGET(hbox1),        FALSE, FALSE, 0);
  #endif

  gtk_container_add(GTK_CONTAINER(window), GTK_WIDGET(vbox1));

  g_signal_connect(window, "destroy", G_CALLBACK(destroyApp), nullptr);

  gtk_widget_show_all(window);
}

auto Screen::setPixelResolution(PixelResolution resolution, bool force) -> void {
  if (force || (pixelResolution != resolution)) {
    pixelResolution = resolution;
  }
}

void Screen::allocatePicture() {
  auto *buffer=gdk_pixbuf_new(GDK_COLORSPACE_RGB,false,8,width,height);
  if(!buffer) return;
  pictureData.rows=height;pictureData.cols=width;
  pictureData.stride=gdk_pixbuf_get_rowstride(buffer);
  gdk_pixbuf_fill(buffer,0xffffffff);
  gtk_image_set_from_pixbuf(pictureData.picture,buffer);
  g_object_unref(buffer);
}
auto Screen::setOrientation(Orientation orient) -> void {
  const auto oldWidth=width;
  orientation = orient;
  if ((orientation == Orientation::LEFT) || (orientation == Orientation::RIGHT)) {
    width  = PORTRAIT_WIDTH;
    height = PORTRAIT_HEIGHT;
  } else {
    width  = PORTRAIT_HEIGHT;
    height = PORTRAIT_WIDTH;
  }
  if(pictureData.picture && width!=oldWidth) allocatePicture();
}
