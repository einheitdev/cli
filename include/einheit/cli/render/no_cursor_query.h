/// @file no_cursor_query.h
/// @brief Keep a full-screen FTXUI loop from asking the terminal for
/// its cursor shape.
///
/// FTXUI's ScreenInteractive asks the terminal for its cursor shape
/// when its loop starts (DECRQSS: `ESC P $ q SP q ST`) and reads the
/// answer inside the loop; on the way out it sets the shape it heard,
/// or a block (`ESC [ 1 SP q`) when it heard none. The answer is the
/// trouble. A program that leaves before it arrives leaves it to the
/// shell's prompt, where it is typed as `1$r1 q`; and a web terminal
/// (xterm.js in a console's drawer) that replays its scrollback to a
/// page that re-attaches answers the question again, long after the
/// program has gone, at whatever prompt is there now.
///
/// A full-screen view that changes no cursor shape has nothing to
/// restore, so neither the question nor the restore needs writing.
/// Wrap its loop:
///
///     render::ScopedNoCursorQuery quiet;
///     screen.Loop(app);
///
/// Everything else FTXUI writes passes through unchanged.
// Copyright (c) 2026 Einheit Networks

#ifndef INCLUDE_EINHEIT_CLI_RENDER_NO_CURSOR_QUERY_H_
#define INCLUDE_EINHEIT_CLI_RENDER_NO_CURSOR_QUERY_H_

#include <iostream>
#include <streambuf>
#include <string_view>

namespace einheit::cli::render {

/// What FTXUI writes to ask for the cursor shape (DECRQSS DECSCUSR).
inline constexpr std::string_view kCursorShapeQuery = "\x1bP$q q\x1b\\";

/// What FTXUI writes on the way out when it never heard the answer:
/// the block cursor (DECSCUSR 1).
inline constexpr std::string_view kCursorShapeRestore = "\x1b[1 q";

/// A stream buffer that passes everything to `out` except a write that
/// is exactly kCursorShapeQuery or kCursorShapeRestore. FTXUI writes
/// each of them whole, in one `<<`, so a write is the unit compared;
/// the same bytes inside a longer write pass.
class NoCursorQuery : public std::streambuf {
 public:
  /// @param out Where everything else goes; not owned.
  explicit NoCursorQuery(std::streambuf *out) : out_(out) {}

 protected:
  auto overflow(int_type c) -> int_type override;
  auto xsputn(const char *s, std::streamsize n) -> std::streamsize override;
  auto sync() -> int override;

 private:
  std::streambuf *out_;
};

/// Puts a NoCursorQuery in front of `stream`'s buffer for its
/// lifetime, and the buffer back after (flushed), an exception
/// included. FTXUI writes to std::cout, the default.
class ScopedNoCursorQuery {
 public:
  /// @param stream The stream to filter.
  explicit ScopedNoCursorQuery(std::ostream &stream = std::cout)
      : stream_(stream),
        filter_(stream.rdbuf()),
        previous_(stream.rdbuf(&filter_)) {}
  ~ScopedNoCursorQuery() {
    stream_.flush();
    stream_.rdbuf(previous_);
  }
  ScopedNoCursorQuery(const ScopedNoCursorQuery &) = delete;
  auto operator=(const ScopedNoCursorQuery &)
      -> ScopedNoCursorQuery & = delete;

 private:
  std::ostream &stream_;
  NoCursorQuery filter_;
  std::streambuf *previous_;
};

}  // namespace einheit::cli::render

#endif  // INCLUDE_EINHEIT_CLI_RENDER_NO_CURSOR_QUERY_H_
