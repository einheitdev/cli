/// @file table.cc
/// @brief Table rendering backed by FTXUI, with capability-aware
/// fallback and width-aware column dropping.
///
/// Behaviour per spec:
///  * Never wraps cells across lines.
///  * Drops lowest-priority columns first when the terminal is too
///    narrow to fit everything.
///  * Degrades to ASCII box-drawing + plain markers when caps can't
///    handle unicode + colour.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/render/table.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string>
#include <utility>
#include <vector>

#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/dom/table.hpp>
#include <ftxui/screen/color.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/terminal.hpp>

namespace einheit::cli::render {
namespace {

auto PlainMarker(Semantic s) -> std::string {
  switch (s) {
    case Semantic::Good: return "[OK]";
    case Semantic::Warn: return "[WARN]";
    case Semantic::Bad:  return "[FAIL]";
    case Semantic::Dim:  return "[--]";
    default:             return "";
  }
}

auto DisplayText(const Cell &c, const TerminalCaps &caps)
    -> std::string {
  if (!caps.force_plain) return c.text;
  const auto marker = PlainMarker(c.semantic);
  return marker.empty() ? c.text : marker + " " + c.text;
}

auto ColorFor(Semantic s, const Theme &theme) -> ftxui::Color {
  switch (s) {
    case Semantic::Good:     return theme.good;
    case Semantic::Warn:     return theme.warn;
    case Semantic::Bad:      return theme.bad;
    case Semantic::Dim:      return theme.dim;
    case Semantic::Emphasis: return theme.emphasis;
    case Semantic::Info:     return theme.info;
    case Semantic::Default:
    default:                 return ftxui::Color::Default;
  }
}

auto CellWidth(const Cell &c, const TerminalCaps &caps)
    -> std::size_t {
  return DisplayText(c, caps).size();
}

auto ColumnWidthsFor(const Table &t, const TerminalCaps &caps,
                     const std::vector<std::size_t> &visible)
    -> std::vector<std::size_t> {
  std::vector<std::size_t> widths(visible.size(), 0);
  for (std::size_t i = 0; i < visible.size(); ++i) {
    widths[i] = t.columns[visible[i]].header.size();
  }
  for (const auto &row : t.rows) {
    for (std::size_t i = 0; i < visible.size(); ++i) {
      const std::size_t src = visible[i];
      if (src >= row.size()) continue;
      widths[i] = std::max(widths[i], CellWidth(row[src], caps));
    }
  }
  return widths;
}

// Each column contributes content + 3 cells of border / separator
// overhead (left border, right border, vertical separator counted
// against the next column). A small constant close enough for the
// dropping heuristic.
constexpr std::size_t kBorderOverheadPerColumn = 3;

auto TotalRenderedWidth(const std::vector<std::size_t> &widths)
    -> std::size_t {
  std::size_t sum = 0;
  for (auto w : widths) sum += w + kBorderOverheadPerColumn;
  return sum;
}

// Determine which columns remain visible given the terminal width.
// Drops lowest-priority columns first; ties broken by rightmost.
auto ChooseVisible(const Table &t, const TerminalCaps &caps,
                   std::size_t budget)
    -> std::vector<std::size_t> {
  std::vector<std::size_t> visible(t.columns.size());
  for (std::size_t i = 0; i < t.columns.size(); ++i) visible[i] = i;

  while (visible.size() > 1) {
    auto widths = ColumnWidthsFor(t, caps, visible);
    if (TotalRenderedWidth(widths) <= budget) return visible;

    std::size_t drop_idx = 0;
    Priority worst = t.columns[visible[0]].priority;
    for (std::size_t i = 0; i < visible.size(); ++i) {
      const auto p = t.columns[visible[i]].priority;
      if (static_cast<int>(p) <= static_cast<int>(worst)) {
        worst = p;
        drop_idx = i;
      }
    }
    if (worst == Priority::High) return visible;
    visible.erase(visible.begin() + drop_idx);
  }
  return visible;
}

// One-space left + right padding inside every cell so tight content
// doesn't butt up against the column separators.
auto AlignedElement(const std::string &text, Align align)
    -> ftxui::Element {
  using namespace ftxui;
  Element e = ftxui::text(text);
  Element padded;
  switch (align) {
    case Align::Left:
      padded = hbox({ftxui::text(" "), e, filler(), ftxui::text(" ")});
      break;
    case Align::Right:
      padded = hbox({ftxui::text(" "), filler(), e, ftxui::text(" ")});
      break;
    case Align::Center:
      padded =
          hbox({ftxui::text(" "), filler(), e, filler(),
                ftxui::text(" ")});
      break;
  }
  return padded;
}

auto BuildFtxuiTable(const Table &t, const TerminalCaps &caps,
                     const Theme &theme,
                     const std::vector<std::size_t> &visible)
    -> ftxui::Element {
  using namespace ftxui;
  std::vector<std::vector<Element>> grid;

  // Header row — emphasis colour + bold.
  std::vector<Element> header;
  header.reserve(visible.size());
  for (auto i : visible) {
    Element h = AlignedElement(t.columns[i].header,
                               t.columns[i].align) |
                bold;
    if (!caps.force_plain && caps.colors != ColorDepth::None) {
      h = h | color(theme.emphasis);
    }
    header.push_back(std::move(h));
  }
  grid.push_back(std::move(header));

  // Body rows.
  for (const auto &row : t.rows) {
    std::vector<Element> ftx_row;
    ftx_row.reserve(visible.size());
    for (auto i : visible) {
      const Cell cell = (i < row.size()) ? row[i] : Cell{};
      const auto &col = t.columns[i];
      const Align align = cell.align.value_or(col.align);
      const auto display = DisplayText(cell, caps);
      Element e = AlignedElement(display, align);
      if (!caps.force_plain &&
          caps.colors != ColorDepth::None &&
          cell.semantic != Semantic::Default) {
        e = e | color(ColorFor(cell.semantic, theme));
      }
      if (cell.semantic == Semantic::Emphasis) e = e | bold;
      ftx_row.push_back(std::move(e));
    }
    grid.push_back(std::move(ftx_row));
  }

  ftxui::Table ftx(grid);
  const auto line_style = caps.unicode ? LIGHT : EMPTY;
  // No outer frame — feels lighter, especially on small tables.
  // Keep only the inter-column verticals and a rule under the
  // header row, the way `gh`, `kubectl`, and `docker` do.
  ftx.SelectAll().SeparatorVertical(line_style);
  ftx.SelectRow(0).Decorate(bold);
  ftx.SelectRow(0).SeparatorHorizontal(line_style);
  Element out = ftx.Render();
  if (!caps.force_plain && caps.colors != ColorDepth::None) {
    // Stain the separators with the border colour — cell content
    // keeps its own colours because FTXUI applies parent decorators
    // only to undecorated children.
    out = out | color(theme.border);
  }
  return out;
}

auto RenderViaFtxui(const Table &t, std::ostream &out,
                    const TerminalCaps &caps, const Theme &theme)
    -> void {
  using namespace ftxui;
  if (t.columns.empty()) return;

  const std::size_t budget = caps.width > 0 ? caps.width : 80;
  auto visible = ChooseVisible(t, caps, budget);

  // `Dimension::Fit`'s extend_beyond_screen flag only lifts the
  // *height* clamp; the width is always capped at Terminal::Size(),
  // which falls back to 80 whenever stdout is not a tty. Without this
  // a piped or redirected table was silently cut mid-cell — and a MAC
  // address clipped to sixteen characters still looks like a MAC
  // address, which is the worst possible way to be wrong. Point the
  // fallback at the width the caller actually asked for.
  Terminal::SetFallbackSize({static_cast<int>(budget),
                             caps.height > 0 ? caps.height : 25});

  auto element = BuildFtxuiTable(t, caps, theme, visible);
  // extend_beyond_screen: a table's height is its content, not the
  // terminal's — FTXUI otherwise clamps to the tty size (80x24 when
  // piped), silently dropping rows past the fold; scripted
  // `show commits | grep` was losing history.
  auto screen = Screen::Create(
      Dimension::Fit(element, /*extend_beyond_screen=*/true),
      Dimension::Fit(element, /*extend_beyond_screen=*/true));
  Render(screen, element);
  out << screen.ToString() << '\n';

  // Everything low-priority has already been dropped and it still
  // does not fit: the columns that are left will be cut. Say so —
  // truncation the reader cannot see is indistinguishable from data.
  const auto widths = ColumnWidthsFor(t, caps, visible);
  const auto needed = TotalRenderedWidth(widths);
  if (needed > budget) {
    out << std::format(
        "  (clipped: {} columns needed, {} available — widen the "
        "terminal or use --format json)\n",
        needed, budget);
  }
}

}  // namespace

auto AddColumn(Table &t, std::string header, Align align,
               Priority priority) -> void {
  Column c;
  c.header = std::move(header);
  c.align = align;
  c.priority = priority;
  t.columns.push_back(std::move(c));
}

auto AddRow(Table &t, std::vector<Cell> row) -> void {
  t.rows.push_back(std::move(row));
}

auto Render(const Table &t, std::ostream &out,
            const TerminalCaps &caps) -> void {
  RenderViaFtxui(t, out, caps, PickTheme(caps));
}

auto Render(const Table &t, std::ostream &out,
            const TerminalCaps &caps, const Theme &theme) -> void {
  RenderViaFtxui(t, out, caps, theme);
}

namespace {

auto JsonEscape(const std::string &s) -> std::string {
  std::string out;
  out.reserve(s.size() + 2);
  for (const char c : s) {
    switch (c) {
      case '"':  out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n";  break;
      case '\r': out += "\\r";  break;
      case '\t': out += "\\t";  break;
      case '\b': out += "\\b";  break;
      case '\f': out += "\\f";  break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          out += std::format("\\u{:04x}",
                             static_cast<unsigned>(c));
        } else {
          out += c;
        }
    }
  }
  return out;
}

auto RenderJson(const Table &t, std::ostream &out, bool colorize)
    -> void {
  constexpr const char *kKey = "\x1b[36m";
  constexpr const char *kStr = "\x1b[32m";
  constexpr const char *kPunct = "\x1b[90m";
  constexpr const char *kReset = "\x1b[0m";
  const char *ck = colorize ? kKey : "";
  const char *cs = colorize ? kStr : "";
  const char *cp = colorize ? kPunct : "";
  const char *cr = colorize ? kReset : "";

  out << cp << '[' << cr;
  for (std::size_t r = 0; r < t.rows.size(); ++r) {
    if (r > 0) out << cp << ',' << cr;
    out << cp << '{' << cr;
    for (std::size_t c = 0; c < t.columns.size(); ++c) {
      if (c > 0) out << cp << ',' << cr;
      const std::string &cell_text =
          (c < t.rows[r].size()) ? t.rows[r][c].text : std::string();
      out << ck << '"' << JsonEscape(t.columns[c].header)
          << '"' << cr << cp << ':' << cr << cs << '"'
          << JsonEscape(cell_text) << '"' << cr;
    }
    out << cp << '}' << cr;
  }
  out << cp << ']' << cr << "\n";
}

auto RenderYaml(const Table &t, std::ostream &out, bool colorize)
    -> void {
  constexpr const char *kKey = "\x1b[36m";
  constexpr const char *kDash = "\x1b[90m";
  constexpr const char *kReset = "\x1b[0m";
  const char *ck = colorize ? kKey : "";
  const char *cd = colorize ? kDash : "";
  const char *cr = colorize ? kReset : "";

  if (t.rows.empty()) {
    out << "[]\n";
    return;
  }
  for (const auto &row : t.rows) {
    bool first_field = true;
    for (std::size_t c = 0; c < t.columns.size(); ++c) {
      const std::string &cell_text =
          (c < row.size()) ? row[c].text : std::string();
      out << (first_field ? (std::string(cd) + "- " + cr) : "  ")
          << ck << t.columns[c].header << cr << ": " << cell_text
          << '\n';
      first_field = false;
    }
  }
}

auto RenderSet(const Table &t, std::ostream &out) -> void {
  // Junos-ish recreation. First column is the anchor; later columns
  // emit `set <anchor> <field> <value>`.
  if (t.columns.size() < 2) return;
  for (const auto &row : t.rows) {
    if (row.empty()) continue;
    const std::string &anchor = row[0].text;
    for (std::size_t c = 1; c < t.columns.size(); ++c) {
      const std::string &cell_text =
          (c < row.size()) ? row[c].text : std::string();
      out << std::format("set {} {} {}\n", anchor,
                         t.columns[c].header, cell_text);
    }
  }
}

}  // namespace

auto ClearScreen(std::ostream &out, const TerminalCaps &caps)
    -> void {
  if (caps.force_plain || caps.colors == ColorDepth::None) return;
  out << "\x1b[2J\x1b[H";
}

namespace {

/// Break `text` on word boundaries so nothing longer than `width` is
/// ever emitted. An error box is the one place where the words that
/// tell an operator what to do next actually live; the box used to cut
/// them at the terminal edge, so a long hint arrived as half a
/// sentence with no sign that the rest existed.
auto WrapWords(const std::string &text, std::size_t width)
    -> std::vector<std::string> {
  if (width < 16) width = 16;
  std::vector<std::string> lines;
  std::string line;
  std::size_t i = 0;
  while (i <= text.size()) {
    const auto space = text.find(' ', i);
    const auto word = text.substr(
        i, space == std::string::npos ? std::string::npos : space - i);
    if (!line.empty() && line.size() + 1 + word.size() > width) {
      lines.push_back(line);
      line.clear();
    }
    if (!line.empty()) line += ' ';
    line += word;
    if (space == std::string::npos) break;
    i = space + 1;
  }
  if (!line.empty()) lines.push_back(line);
  if (lines.empty()) lines.emplace_back();
  return lines;
}

}  // namespace

auto RenderError(const std::string &code, const std::string &message,
                 const std::string &hint, Renderer &renderer)
    -> void {
  using namespace ftxui;
  const auto &caps = renderer.Caps();
  const auto &theme = renderer.GetTheme();
  const bool colorful =
      !caps.force_plain && caps.colors != ColorDepth::None;
  const std::size_t budget = caps.width > 0 ? caps.width : 80;
  // Two border columns, two padding columns, and the "hint: " label.
  const std::size_t text_width = budget > 12 ? budget - 10 : 16;

  if (!caps.unicode) {
    for (const auto &l : WrapWords(std::format("{}: {}", code, message),
                                   text_width)) {
      renderer.Out() << "[FAIL] " << l << "\n";
    }
    for (const auto &l : WrapWords(hint, text_width)) {
      if (hint.empty()) break;
      renderer.Out() << "       hint: " << l << "\n";
    }
    return;
  }

  std::vector<Element> lines;
  lines.push_back(hbox({
      text("error  ") | bold |
          (colorful ? color(theme.bad) : nothing),
      text(code) | bold,
  }));
  for (const auto &l : WrapWords(message, text_width)) {
    lines.push_back(text(l) |
                    (colorful ? color(theme.bad) : nothing));
  }
  if (!hint.empty()) {
    lines.push_back(text(""));
    const auto wrapped = WrapWords(hint, text_width - 6);
    for (std::size_t i = 0; i < wrapped.size(); ++i) {
      lines.push_back(hbox(
          {text(i == 0 ? "hint: " : "      ") | bold |
               (colorful ? color(theme.warn) : nothing),
           text(wrapped[i]) |
               (colorful ? color(theme.warn) : nothing)}));
    }
  }

  Element body = vbox(std::move(lines));
  Element framed =
      body | borderRounded |
      (colorful ? color(theme.bad) : nothing);
  Terminal::SetFallbackSize({static_cast<int>(budget),
                             caps.height > 0 ? caps.height : 25});
  auto screen = Screen::Create(
      Dimension::Fit(framed, /*extend_beyond_screen=*/true),
      Dimension::Fit(framed, /*extend_beyond_screen=*/true));
  Render(screen, framed);
  renderer.Out() << screen.ToString() << '\n';
}

auto RenderFormatted(const Table &t, Renderer &renderer) -> void {
  switch (renderer.Format()) {
    case OutputFormat::Json: {
      const auto &c = renderer.Caps();
      RenderJson(t, renderer.Out(),
                 !c.force_plain && c.colors != ColorDepth::None);
      return;
    }
    case OutputFormat::Yaml: {
      const auto &c = renderer.Caps();
      RenderYaml(t, renderer.Out(),
                 !c.force_plain && c.colors != ColorDepth::None);
      return;
    }
    case OutputFormat::Set:
      RenderSet(t, renderer.Out());
      return;
    case OutputFormat::Table:
    default:
      Render(t, renderer.Out(), renderer.Caps(),
             renderer.GetTheme());
      return;
  }
}

}  // namespace einheit::cli::render
