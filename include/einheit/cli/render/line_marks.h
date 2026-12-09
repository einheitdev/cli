/// @file line_marks.h
/// @brief Which lines of rendered output are structure, not data.
///
/// An output filter (`show interfaces | grep up`) works on the text a
/// command printed, but a table's header and the rule under it are not
/// rows: filtering them away leaves columns nobody can read, and an
/// error box cut to the lines that mention the pattern says nothing.
/// The renderer knows which lines those are at the moment it draws
/// them, and nobody can recover it from the text afterwards (an ASCII
/// table's rule is a line of spaces).
///
/// So while a pipe is capturing a command's output, the renderer puts
/// kKeepMark in front of every such line, and the pipe takes the marks
/// off again before anything is shown. With no pipe the marks are off
/// and the output is byte for byte what it always was.
// Copyright (c) 2026 Einheit Networks

#ifndef INCLUDE_EINHEIT_CLI_RENDER_LINE_MARKS_H_
#define INCLUDE_EINHEIT_CLI_RENDER_LINE_MARKS_H_

#include <cstddef>
#include <string>

namespace einheit::cli::render {

/// Put in front of a table's header and the rule under it: grep, head
/// and tail pass the line through and `count` does not count it. ASCII
/// record separator: never in rendered output otherwise.
inline constexpr char kKeepMark = '\x1e';

/// Put in front of an error or a note: every filter passes the line
/// through, `count` included. ASCII unit separator.
inline constexpr char kNoticeMark = '\x1f';

/// True while a pipe is capturing output on this thread.
/// @returns Whether renderers should mark structural lines.
auto LineMarksOn() -> bool;

/// Turn marking on or off for this thread.
/// @param on New state.
/// @returns The previous state, so a caller can put it back.
auto SetLineMarks(bool on) -> bool;

/// Mark the first `count` lines of `text` when marking is on.
/// Unchanged when it is off.
/// @param text Rendered text, lines ending in '\n'.
/// @param count How many lines from the top to mark.
/// @param mark kKeepMark or kNoticeMark.
/// @returns The text with `mark` at the start of those lines.
auto MarkLines(const std::string &text, std::size_t count,
               char mark = kKeepMark) -> std::string;

/// Mark every line of `text` as a notice, when marking is on.
/// @param text Rendered text, lines ending in '\n'.
/// @returns The text with kNoticeMark at the start of every line.
auto MarkNotice(const std::string &text) -> std::string;

/// Turns marking on for its lifetime, and back to what it was after.
class ScopedLineMarks {
 public:
  ScopedLineMarks() : previous_(SetLineMarks(true)) {}
  ~ScopedLineMarks() { SetLineMarks(previous_); }
  ScopedLineMarks(const ScopedLineMarks &) = delete;
  auto operator=(const ScopedLineMarks &) -> ScopedLineMarks & = delete;

 private:
  bool previous_;
};

}  // namespace einheit::cli::render

#endif  // INCLUDE_EINHEIT_CLI_RENDER_LINE_MARKS_H_
