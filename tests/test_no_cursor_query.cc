/// @file test_no_cursor_query.cc
/// @brief The filter that keeps FTXUI from asking for the cursor shape.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/render/no_cursor_query.h"

#include <gtest/gtest.h>

#include <iostream>
#include <sstream>
#include <stdexcept>
#include <streambuf>
#include <string>

namespace einheit::cli::render {
namespace {

TEST(NoCursorQuery, TheQueryAndTheRestoreAreNotWritten) {
  std::ostringstream terminal;
  {
    ScopedNoCursorQuery quiet(terminal);
    // As FTXUI writes them: each in one `<<`.
    terminal << "\x1b[?1049h";
    terminal << std::string(kCursorShapeQuery);
    terminal << "frame";
    terminal << '\0' << std::flush;
    terminal << std::string(kCursorShapeRestore);
    terminal << "\x1b[?1049l";
  }
  EXPECT_EQ(terminal.str(), std::string("\x1b[?1049hframe") + '\0' +
                                "\x1b[?1049l");
}

TEST(NoCursorQuery, TheSameBytesInsideALongerWritePass) {
  // Only FTXUI's own writes are recognised; a frame that happens to hold
  // the bytes is drawn whole.
  std::ostringstream terminal;
  const std::string frame =
      "a" + std::string(kCursorShapeRestore) + "b";
  {
    ScopedNoCursorQuery quiet(terminal);
    terminal << frame;
  }
  EXPECT_EQ(terminal.str(), frame);
}

TEST(NoCursorQuery, AnotherCursorShapePasses) {
  // A view that does set a shape (a bar, 5) still gets it.
  std::ostringstream terminal;
  {
    ScopedNoCursorQuery quiet(terminal);
    terminal << "\x1b[5 q";
  }
  EXPECT_EQ(terminal.str(), "\x1b[5 q");
}

// A plain ostream over a string buffer: std::ostringstream::rdbuf()
// names its own buffer whatever the stream writes to.
TEST(NoCursorQuery, TheStreamGetsItsBufferBack) {
  std::stringbuf sink;
  std::ostream terminal(&sink);
  {
    ScopedNoCursorQuery quiet(terminal);
    EXPECT_NE(terminal.rdbuf(), &sink);
  }
  EXPECT_EQ(terminal.rdbuf(), &sink);
  terminal << std::string(kCursorShapeQuery);
  EXPECT_EQ(sink.str(), std::string(kCursorShapeQuery));
}

TEST(NoCursorQuery, AndGetsItBackWhenTheLoopThrows) {
  std::stringbuf sink;
  std::ostream terminal(&sink);
  try {
    ScopedNoCursorQuery quiet(terminal);
    terminal << "drawn";
    throw std::runtime_error("the loop failed");
  } catch (const std::runtime_error &) {
  }
  EXPECT_EQ(terminal.rdbuf(), &sink);
  EXPECT_EQ(sink.str(), "drawn");
}

TEST(NoCursorQuery, StdoutIsTheDefault) {
  std::ostringstream terminal;
  std::streambuf *const real = std::cout.rdbuf(terminal.rdbuf());
  {
    ScopedNoCursorQuery quiet;
    std::cout << std::string(kCursorShapeQuery) << "x";
  }
  std::cout.rdbuf(real);
  EXPECT_EQ(terminal.str(), "x");
}

}  // namespace
}  // namespace einheit::cli::render
