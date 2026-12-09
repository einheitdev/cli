/// @file line_marks.cc
/// @brief Structural line marks. See line_marks.h.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/render/line_marks.h"

namespace einheit::cli::render {
namespace {

thread_local bool g_marks_on = false;

}  // namespace

auto LineMarksOn() -> bool { return g_marks_on; }

auto SetLineMarks(bool on) -> bool {
  const bool previous = g_marks_on;
  g_marks_on = on;
  return previous;
}

auto MarkLines(const std::string &text, std::size_t count, char mark)
    -> std::string {
  if (!g_marks_on || count == 0 || text.empty()) return text;
  std::string out;
  out.reserve(text.size() + 8);
  std::size_t marked = 0;
  bool at_start = true;
  for (const char c : text) {
    if (at_start && marked < count) {
      out += mark;
      ++marked;
    }
    out += c;
    at_start = c == '\n';
  }
  return out;
}

auto MarkNotice(const std::string &text) -> std::string {
  return MarkLines(text, text.size() + 1, kNoticeMark);
}

}  // namespace einheit::cli::render
