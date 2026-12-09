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
#include <string_view>
#include <utility>
#include <vector>

#include <ftxui/dom/elements.hpp>
#include <ftxui/dom/node.hpp>
#include <ftxui/dom/table.hpp>
#include <ftxui/screen/color.hpp>
#include <ftxui/screen/screen.hpp>
#include <ftxui/screen/terminal.hpp>

#include "einheit/cli/render/foreground.h"
#include "einheit/cli/render/line_marks.h"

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
                     const std::vector<std::size_t> &visible,
                     std::size_t budget)
    -> ftxui::Element {
  using namespace ftxui;
  std::vector<std::vector<Element>> grid;

  // Pin every column but the last to the width its content needs.
  // FTXUI treats all of them as flexible -- each cell carries a
  // `filler()` so it can align -- and when the natural width exceeds
  // the terminal it shrinks them ALL in proportion. That cut
  // `apply system confirmed` down to `apply syste` to make room for a
  // sentence-long description, which is backwards: the command is the
  // part the reader needs whole and the description is the part that
  // can lose its tail. The last column absorbs the remainder, the way
  // `gh` and `kubectl` lay a table out.
  //
  // The constraint goes on the cell elements rather than through
  // `Table::SelectColumn`, which indexes FTXUI's internal grid --
  // separators included -- so decorating "column 0" there widened a
  // padding column and indented the whole table instead.
  //
  // `size(WIDTH, EQUAL, n)` is not enough on its own: a parent whose
  // children demand more than the terminal shrinks them all anyway,
  // EQUAL included. The column has to stop being flexible at all, so
  // for pinned columns the text is padded here and the `filler()` is
  // left out. Only the last column keeps one, and it is the only one
  // that can lose its tail.
  const auto content = ColumnWidthsFor(t, caps, visible);
  // What the flexible last column may occupy. Everything else is
  // rigid, so the remainder is arithmetic rather than negotiation --
  // and handing FTXUI a row that already fits is the only way to stop
  // it shrinking the rigid columns too. `size(WIDTH, EQUAL)` does not
  // survive an over-budget parent; nothing does.
  std::size_t fixed = 0;
  for (std::size_t n = 0; n + 1 < visible.size(); ++n) {
    fixed += content[n] + 2;
  }
  const std::size_t seps = visible.empty() ? 0 : visible.size() - 1;
  const std::size_t last_avail =
      (budget > fixed + seps + 2) ? budget - fixed - seps - 2 : 8;

  const auto clip = [&](const std::string &txt) -> std::string {
    if (txt.size() <= last_avail) return txt;
    // Say that something was cut. A description that simply stops
    // reads as a description that ended.
    const std::string mark = caps.unicode ? "\u2026" : "...";
    const std::size_t keep =
        last_avail > mark.size() ? last_avail - mark.size() : 0;
    return txt.substr(0, keep) + mark;
  };

  const auto rigid = [&](const std::string &txt, Align align,
                         std::size_t i) -> Element {
    const std::size_t w = content[i];
    const std::size_t pad = w > txt.size() ? w - txt.size() : 0;
    std::string body;
    switch (align) {
      case Align::Right:
        body = " " + std::string(pad, ' ') + txt + " ";
        break;
      case Align::Center: {
        const std::size_t left = pad / 2;
        body = " " + std::string(left, ' ') + txt +
               std::string(pad - left, ' ') + " ";
        break;
      }
      case Align::Left:
      default:
        body = " " + txt + std::string(pad, ' ') + " ";
        break;
    }
    return ftxui::text(body);
  };

  // Header row — emphasis colour + bold.
  std::vector<Element> header;
  header.reserve(visible.size());
  for (std::size_t n = 0; n < visible.size(); ++n) {
    const auto i = visible[n];
    const bool last = (n + 1 == visible.size());
    Element h = (last ? AlignedElement(clip(t.columns[i].header),
                                       t.columns[i].align)
                      : rigid(t.columns[i].header,
                              t.columns[i].align, n)) |
                bold;
    if (!caps.force_plain && caps.colors != ColorDepth::None) {
      h = h | Foreground(theme.emphasis);
    }
    header.push_back(std::move(h));
  }
  grid.push_back(std::move(header));

  // Body rows.
  for (const auto &row : t.rows) {
    std::vector<Element> ftx_row;
    ftx_row.reserve(visible.size());
    for (std::size_t n = 0; n < visible.size(); ++n) {
      const auto i = visible[n];
      const bool last = (n + 1 == visible.size());
      const Cell cell = (i < row.size()) ? row[i] : Cell{};
      const auto &col = t.columns[i];
      const Align align = cell.align.value_or(col.align);
      const auto display = DisplayText(cell, caps);
      Element e = last ? AlignedElement(clip(display), align)
                       : rigid(display, align, n);
      // Every cell its own colour, the plain ones the terminal's
      // foreground: the border colour below is for the rules only.
      if (!caps.force_plain && caps.colors != ColorDepth::None) {
        e = e | Foreground(ColorFor(cell.semantic, theme));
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
    // Stain the separators with the border colour. Every cell has a
    // colour of its own (Foreground above), or it would take this one.
    out = out | color(theme.border);
  }
  return out;
}

// What FTXUI hands back is written for a terminal in raw mode: rows
// joined by "\r\n", and SGR codes for every bold cell whatever the
// caps say. This is line-oriented output -- a pipe, a pager, a script
// -- so lines end in "\n", and when colour is off nothing styled
// survives either: a bold header is still an escape sequence to `grep`.
auto ScreenText(const ftxui::Screen &screen, const TerminalCaps &caps)
    -> std::string {
  const std::string raw = screen.ToString();
  const bool styled =
      !caps.force_plain && caps.colors != ColorDepth::None;
  std::string out;
  out.reserve(raw.size());
  for (std::size_t i = 0; i < raw.size(); ++i) {
    const char c = raw[i];
    if (c == '\r' && i + 1 < raw.size() && raw[i + 1] == '\n') continue;
    if (!styled && c == '\x1b' && i + 1 < raw.size()) {
      if (raw[i + 1] == '[') {
        // CSI: parameters, then one final byte in 0x40..0x7e.
        std::size_t j = i + 2;
        while (j < raw.size() && (raw[j] < 0x40 || raw[j] > 0x7e)) ++j;
        i = j;
        continue;
      }
      if (raw[i + 1] == ']') {
        // OSC (hyperlinks): runs to BEL or to ST, which is ESC '\'.
        std::size_t j = i + 2;
        while (j < raw.size() && raw[j] != '\a' &&
               !(raw[j] == '\x1b' && j + 1 < raw.size() &&
                 raw[j + 1] == '\\')) {
          ++j;
        }
        i = (j < raw.size() && raw[j] == '\x1b') ? j + 1 : j;
        continue;
      }
    }
    out += c;
  }
  return out;
}

// How many lines at the top of a rendered table are its header: the
// header row, and the line under it when that line is a rule (box
// drawing or dashes, with or without colour) rather than a row.
auto HeaderLines(const std::string &text) -> std::size_t {
  const auto first = text.find('\n');
  if (first == std::string::npos) return 1;
  auto end = text.find('\n', first + 1);
  if (end == std::string::npos) end = text.size();
  const std::string_view second(text.data() + first + 1, end - first - 1);
  bool dash = false;
  for (std::size_t i = 0; i < second.size(); ++i) {
    const char c = second[i];
    if (c == '\x1b') {
      // Skip an SGR sequence.
      while (i < second.size() && second[i] != 'm') ++i;
      continue;
    }
    if (c == '-' || c == '=') {
      dash = true;
    } else if (second.substr(i, 3) == "\u2500" ||
               second.substr(i, 3) == "\u2501" ||
               second.substr(i, 3) == "\u2550") {
      dash = true;
      i += 2;
    } else if (second.substr(i, 3) == "\u253c" ||
               second.substr(i, 3) == "\u2502" ||
               second.substr(i, 3) == "\u252c" ||
               second.substr(i, 3) == "\u2534") {
      i += 2;
    } else if (c != ' ' && c != '+' && c != '|') {
      return 1;
    }
  }
  return dash ? 2 : 1;
}

// `text` with the spaces at the end of every line removed. The last
// cell's right padding is there to keep a separator off the text on a
// terminal; in a file or a pipe it is only trailing whitespace.
auto TrimLineEnds(const std::string &text) -> std::string {
  std::string out;
  out.reserve(text.size());
  std::size_t start = 0;
  while (start < text.size()) {
    std::size_t nl = text.find('\n', start);
    const bool has_nl = nl != std::string::npos;
    if (!has_nl) nl = text.size();
    std::size_t end = nl;
    while (end > start && text[end - 1] == ' ') --end;
    out.append(text, start, end - start);
    if (has_nl) out += '\n';
    start = nl + 1;
  }
  return out;
}

// Display columns of a UTF-8 string, counted as code points. Close
// enough for the prose in an error box, which is what it measures.
auto Columns(const std::string &s) -> std::size_t {
  std::size_t n = 0;
  for (const char c : s) {
    if ((static_cast<unsigned char>(c) & 0xc0) != 0x80) ++n;
  }
  return n;
}

// Byte offset just past the first `cols` code points of `s`.
auto PrefixBytes(const std::string &s, std::size_t cols) -> std::size_t {
  std::size_t seen = 0;
  for (std::size_t i = 0; i < s.size(); ++i) {
    if ((static_cast<unsigned char>(s[i]) & 0xc0) != 0x80) {
      if (seen == cols) return i;
      ++seen;
    }
  }
  return s.size();
}

// Columns the table may occupy. With an unbounded width there is no
// edge to fit (stdout is not a terminal and no COLUMNS or --width said
// otherwise), so the budget is the table's own natural width: nothing
// is dropped or clipped, no note is printed, and the screen is no
// wider than the content.
auto TableBudget(const Table &t, const TerminalCaps &caps)
    -> std::size_t {
  if (!caps.unbounded_width) return caps.width > 0 ? caps.width : 80;
  std::vector<std::size_t> all(t.columns.size());
  for (std::size_t i = 0; i < all.size(); ++i) all[i] = i;
  return TotalRenderedWidth(ColumnWidthsFor(t, caps, all));
}

auto RenderViaFtxui(const Table &t, std::ostream &out,
                    const TerminalCaps &caps, const Theme &theme)
    -> void {
  using namespace ftxui;
  if (t.columns.empty()) return;

  const std::size_t budget = TableBudget(t, caps);
  auto visible = ChooseVisible(t, caps, budget);

  auto element = BuildFtxuiTable(t, caps, theme, visible, budget);

  // Size the screen ourselves rather than asking FTXUI to fit it.
  // Every cell carries a `filler()` so it can align, which makes the
  // table flexible in x -- and a flexible element has no natural
  // width for `Dimension::Fit` to find, so FTXUI resolved it against
  // the REAL terminal (80 columns when piped) and clipped the rest.
  // `caps.width` was only ever consulted to decide which columns
  // survive, never to decide how wide the result could be, so
  // `--width 200` and a caps.width of 100 in the tests both rendered
  // at 80 and cut `command` to `comman`.
  //
  // The natural width is already computed for the drop heuristic.
  // Capping it at the budget keeps a narrow table narrow instead of
  // stretching two columns across a wide terminal.
  const auto widths = ColumnWidthsFor(t, caps, visible);
  const std::size_t natural = TotalRenderedWidth(widths);
  const int screen_w = static_cast<int>(std::min(budget, natural));
  // extend_beyond_screen: a table's height is its content, not the
  // terminal's — FTXUI otherwise clamps to the tty size (80x24 when
  // piped), silently dropping rows past the fold; scripted
  // `show commits | grep` was losing history.
  auto screen = Screen::Create(
      Dimension::Fixed(screen_w),
      Dimension::Fit(element, /*extend_beyond_screen=*/true));
  Render(screen, element);
  // Unbounded output goes to a script or a log, not a screen. Escape
  // sequences would hide the spaces from the trim, so styled output
  // (`--color always` into a pipe) keeps them.
  const bool styled = !caps.force_plain && caps.colors != ColorDepth::None;
  const std::string text = ScreenText(screen, caps);
  // The header (and a rule under it, where one is drawn) is what makes
  // the rows readable, so a pipe filtering this table keeps it
  // (line_marks.h).
  out << MarkLines(
      (caps.unbounded_width && !styled ? TrimLineEnds(text) : text) + '\n',
      HeaderLines(text));

  // Say when the reader is not seeing everything: whenever what is
  // left still needs more columns than it was given, and so some cell
  // was cut. That includes the last, flexible column. A type cut to
  // `enum {tra…` reads as a complete if odd value, and a stranger has
  // no way to know otherwise, so any truncation the reader cannot see
  // is announced rather than only a cut identifier.
  const bool columns_clipped =
      TotalRenderedWidth(ColumnWidthsFor(t, caps, visible)) > budget;
  const std::size_t dropped = t.columns.size() - visible.size();
  if (columns_clipped || dropped > 0) {
    std::string note = "note: ";
    if (columns_clipped) {
      note += "terminal too narrow — values are clipped";
      if (dropped > 0) note += "; ";
    }
    if (dropped > 0) {
      note += std::format("{} column(s) hidden", dropped);
    }
    note += ". Widen the terminal or use --format json.";
    // Wrapped to the same budget as the table: a one-line apology
    // twice as wide as the terminal it apologises to is clipped too.
    const std::size_t note_w = budget > 4 ? budget - 2 : 2;
    for (const auto &l : WrapText(note, note_w)) {
      out << MarkNotice("  " + l + '\n');
    }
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

// Punctuation is the theme's `dim` (DimSgr): at sixteen colours it
// is left in the terminal's own foreground.
auto RenderJson(const Table &t, std::ostream &out,
                const TerminalCaps &caps, const Theme &theme) -> void {
  const bool colorize =
      !caps.force_plain && caps.colors != ColorDepth::None;
  constexpr const char *kKey = "\x1b[36m";
  constexpr const char *kStr = "\x1b[32m";
  constexpr const char *kReset = "\x1b[0m";
  const std::string punct =
      colorize ? DimSgr(theme, caps.colors) : "";
  const char *ck = colorize ? kKey : "";
  const char *cs = colorize ? kStr : "";
  const char *cp = punct.c_str();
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

auto RenderYaml(const Table &t, std::ostream &out,
                const TerminalCaps &caps, const Theme &theme) -> void {
  const bool colorize =
      !caps.force_plain && caps.colors != ColorDepth::None;
  constexpr const char *kKey = "\x1b[36m";
  constexpr const char *kReset = "\x1b[0m";
  const std::string dash = colorize ? DimSgr(theme, caps.colors) : "";
  const char *ck = colorize ? kKey : "";
  const char *cd = dash.c_str();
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

auto WrapText(const std::string &text, std::size_t width)
    -> std::vector<std::string> {
  if (width == 0) width = 1;
  std::vector<std::string> lines;
  std::size_t start = 0;
  while (true) {
    const std::size_t nl = text.find('\n', start);
    const std::string para = text.substr(
        start, nl == std::string::npos ? std::string::npos : nl - start);
    std::string line;
    std::size_t line_cols = 0;
    std::size_t pos = 0;
    while (pos < para.size()) {
      const std::size_t sp = para.find(' ', pos);
      std::string word =
          para.substr(pos, sp == std::string::npos ? std::string::npos
                                                   : sp - pos);
      pos = sp == std::string::npos ? para.size() : sp + 1;
      if (word.empty()) continue;
      std::size_t word_cols = Columns(word);
      if (line_cols > 0 && line_cols + 1 + word_cols > width) {
        lines.push_back(std::move(line));
        line.clear();
        line_cols = 0;
      }
      // A word wider than the line on its own -- a path, a URL -- is
      // split rather than allowed to run off the edge.
      while (word_cols > width) {
        const std::size_t room = line_cols > 0 ? 0 : width;
        if (room == 0) {
          lines.push_back(std::move(line));
          line.clear();
          line_cols = 0;
          continue;
        }
        const std::size_t cut = PrefixBytes(word, room);
        lines.push_back(word.substr(0, cut));
        word.erase(0, cut);
        word_cols -= room;
      }
      if (line_cols > 0) {
        line += ' ';
        ++line_cols;
      }
      line += word;
      line_cols += word_cols;
    }
    lines.push_back(std::move(line));
    if (nl == std::string::npos) break;
    start = nl + 1;
  }
  return lines;
}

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
      renderer.Out() << MarkNotice("[FAIL] " + l + "\n");
    }
    for (const auto &l : WrapWords(hint, text_width)) {
      if (hint.empty()) break;
      renderer.Out() << MarkNotice("       hint: " + l + "\n");
    }
    return;
  }

  // Wrapped here, to the configured width, rather than left to FTXUI.
  // `text()` never wraps and a screen fitted to it is clipped at the
  // real terminal -- 80 columns when piped -- so `--width 220` still
  // cut a hint mid-word, and the hint is the part that says what to do.
  // `budget` is the one computed above, for the plain branch too.
  // Two columns of border either side of the content.
  const std::size_t inner = budget > 4 ? budget - 2 : 2;
  const std::string hint_label = "hint: ";
  const std::size_t hint_indent = Columns(hint_label);
  const std::size_t hint_width =
      inner > hint_indent + 1 ? inner - hint_indent : 1;

  const auto message_lines = WrapText(message, inner);
  const auto hint_lines =
      hint.empty() ? std::vector<std::string>{} : WrapText(hint, hint_width);

  std::size_t natural = Columns("error  ") + Columns(code);
  for (const auto &l : message_lines) natural = std::max(natural, Columns(l));
  for (const auto &l : hint_lines) {
    natural = std::max(natural, hint_indent + Columns(l));
  }

  const auto bad = colorful ? color(theme.bad) : nothing;
  const auto warn = colorful ? color(theme.warn) : nothing;
  std::vector<Element> lines;
  lines.push_back(hbox({
      text("error  ") | bold | bad,
      text(code) | bold,
  }));
  for (const auto &l : message_lines) lines.push_back(text(l) | bad);
  if (!hint_lines.empty()) {
    lines.push_back(text(""));
    for (std::size_t i = 0; i < hint_lines.size(); ++i) {
      Element label = i == 0 ? text(hint_label) | bold | warn
                             : text(std::string(hint_indent, ' '));
      lines.push_back(hbox({std::move(label), text(hint_lines[i]) | warn}));
    }
  }

  Element body = vbox(std::move(lines));
  Element framed = body | borderRounded | bad;
  const int screen_w = static_cast<int>(std::min(budget, natural + 2));
  auto screen = Screen::Create(
      Dimension::Fixed(screen_w),
      Dimension::Fit(framed, /*extend_beyond_screen=*/true));
  Render(screen, framed);
  // An error is never filtered away: `show x | grep y` that failed
  // says why, not nothing (line_marks.h).
  renderer.Out() << MarkNotice(ScreenText(screen, caps) + '\n');
}

auto RenderFormatted(const Table &t, Renderer &renderer) -> void {
  switch (renderer.Format()) {
    case OutputFormat::Json:
      RenderJson(t, renderer.Out(), renderer.Caps(),
                 renderer.GetTheme());
      return;
    case OutputFormat::Yaml:
      RenderYaml(t, renderer.Out(), renderer.Caps(),
                 renderer.GetTheme());
      return;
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
