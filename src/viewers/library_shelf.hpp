#pragma once
#include "global.hpp"
#if INKPLATE_6PLUS || TOUCH_TRIAL
#include "models/books_dir.hpp"
#include "viewers/reader_shell.hpp"

namespace LibraryShelf {
void cover(Page &page, const BooksDir::EBookRecord &book, int left, int top, int width, int height);
void draw(const std::vector<int16_t> &order, int first, bool tile, int resume, bool filter);
int bookAt(int designX, int designY, bool tile);
}
#endif
