/// @file pager_view.cc
/// @brief The built-in pager. See pager_view.h.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/pager_view.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <iostream>
#include <map>
#include <streambuf>

#include <ftxui/component/component.hpp>
#include <ftxui/component/component_base.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/color.hpp>
#include <ftxui/screen/terminal.hpp>

#include "einheit/cli/pipes.h"

namespace einheit::cli::pager {
namespace {

auto IsLead(char c) -> bool {
  return (static_cast<unsigned char>(c) & 0xc0) != 0x80;
}

// Display columns of a UTF-8 string, counted as code points: what the
// table renderer counts too.
auto Cols(std::string_view s) -> std::size_t {
  return static_cast<std::size_t>(std::count_if(s.begin(), s.end(), IsLead));
}

// Byte offset of column `col` in `s`.
auto ByteOf(std::string_view s, std::size_t col) -> std::size_t {
  std::size_t seen = 0;
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (IsLead(s[i])) {
      if (seen == col) return i;
      ++seen;
    }
  }
  return s.size();
}

// Column of byte offset `byte` in `s`.
auto ColOf(std::string_view s, std::size_t byte) -> std::size_t {
  return Cols(s.substr(0, std::min(byte, s.size())));
}

// Tabs to spaces at stops of eight, counting only what a reader sees.
auto ExpandTabs(std::string_view raw) -> std::string {
  if (raw.find('\t') == std::string_view::npos) return std::string(raw);
  std::string out;
  std::size_t col = 0;
  for (std::size_t i = 0; i < raw.size(); ++i) {
    const char c = raw[i];
    if (c == '\x1b' && i + 1 < raw.size() && raw[i + 1] == '[') {
      std::size_t j = i + 2;
      while (j < raw.size() && (raw[j] < 0x40 || raw[j] > 0x7e)) ++j;
      out.append(raw.substr(i, j - i + 1));
      i = j;
      continue;
    }
    if (c == '\t') {
      const std::size_t n = 8 - col % 8;
      out.append(n, ' ');
      col += n;
      continue;
    }
    out += c;
    if (IsLead(c)) ++col;
  }
  return out;
}

// One code point: a printable key, as opposed to a named one.
auto IsCharacter(std::string_view key) -> bool {
  return !key.empty() && Cols(key) == 1 &&
         static_cast<unsigned char>(key[0]) >= 0x20;
}

auto FirstRowOf(const std::vector<Row> &rows, std::size_t line)
    -> std::size_t {
  const auto it = std::lower_bound(
      rows.begin(), rows.end(), line,
      [](const Row &r, std::size_t l) { return r.line < l; });
  return static_cast<std::size_t>(it - rows.begin());
}

auto TopLine(const PagerModel &m) -> std::size_t {
  const auto rows = Rows(m);
  if (rows.empty()) return 0;
  return rows[std::min(m.top, rows.size() - 1)].line;
}

auto GoToLine(PagerModel &m, std::size_t line) -> void {
  const auto rows = Rows(m);
  m.top = std::min(FirstRowOf(rows, line), MaxTop(m));
}

auto Matches(const PagerModel &m, std::size_t line) -> bool {
  return m.regex && line < m.plain.size() &&
         std::regex_search(m.plain[line], *m.regex);
}

// The next line with a match, from `from` (inclusive) in `dir`.
auto FindFrom(const PagerModel &m, long from, int dir)
    -> std::optional<std::size_t> {
  for (long i = from; i >= 0 && i < static_cast<long>(m.lines.size());
       i += dir) {
    if (Matches(m, static_cast<std::size_t>(i))) {
      return static_cast<std::size_t>(i);
    }
  }
  return std::nullopt;
}

auto Land(PagerModel &m, std::size_t line) -> void {
  m.match_line = line;
  GoToLine(m, line);
  if (m.chop) {
    // A match off the right edge is a match nobody sees.
    const auto cols = MatchColumns(m, line);
    if (!cols.empty() &&
        (cols[0].first < m.left || cols[0].second > m.left + m.width)) {
      m.left = cols[0].first > m.width / 4 ? cols[0].first - m.width / 4
                                           : 0;
    }
  }
}

auto Go(PagerModel &m, bool backward, bool fresh) -> void {
  if (!m.regex) {
    m.status = "no pattern yet: / searches";
    return;
  }
  const int dir = backward ? -1 : 1;
  long from = 0;
  if (fresh || !m.match_line) {
    // A new search starts at the top of the screen, as less's does.
    from = static_cast<long>(TopLine(m)) + (backward ? -1 : 0);
  } else {
    from = static_cast<long>(*m.match_line) + dir;
  }
  if (const auto hit = FindFrom(m, from, dir)) {
    Land(m, *hit);
    return;
  }
  const bool anywhere = FindFrom(m, 0, 1).has_value();
  m.status = !anywhere ? std::format("pattern not found: {}", m.pattern)
             : backward ? std::string("no more matches above")
                        : std::string("no more matches below");
}

auto KeysHelp() -> std::string {
  return "j k line  space b page  d u half  g G ends  / ? n N search  "
         "-S wrap  q quit";
}

}  // namespace

auto ParsePagerMode(std::string_view word) -> std::optional<PagerMode> {
  if (word == "off") return PagerMode::Off;
  if (word == "builtin" || word == "on") return PagerMode::Builtin;
  if (word == "external") return PagerMode::External;
  return std::nullopt;
}

auto PagerModeName(PagerMode mode) -> std::string {
  switch (mode) {
    case PagerMode::Off: return "off";
    case PagerMode::External: return "external";
    case PagerMode::Builtin:
    default: return "builtin";
  }
}

auto MakeModel(std::string_view text, std::size_t width,
               std::size_t height) -> PagerModel {
  PagerModel m;
  m.width = std::max<std::size_t>(width, 1);
  m.height = std::max<std::size_t>(height, 2);
  std::size_t start = 0;
  while (start < text.size()) {
    std::size_t nl = text.find('\n', start);
    if (nl == std::string_view::npos) nl = text.size();
    auto line = ExpandTabs(text.substr(start, nl - start));
    if (!line.empty() && line.back() == '\r') line.pop_back();
    m.plain.push_back(pipes::StripAnsi(line));
    m.lines.push_back(std::move(line));
    start = nl + 1;
  }
  return m;
}

auto Rows(const PagerModel &m) -> std::vector<Row> {
  std::vector<Row> rows;
  rows.reserve(m.lines.size());
  const std::size_t w = std::max<std::size_t>(m.width, 1);
  for (std::size_t i = 0; i < m.plain.size(); ++i) {
    const std::size_t cols = Cols(m.plain[i]);
    if (m.chop || cols <= w) {
      rows.push_back(Row{i, 0, cols});
      continue;
    }
    for (std::size_t b = 0; b < cols; b += w) {
      rows.push_back(Row{i, b, std::min(b + w, cols)});
    }
  }
  return rows;
}

auto PageRows(const PagerModel &m) -> std::size_t {
  return m.height > 1 ? m.height - 1 : 1;
}

auto MaxTop(const PagerModel &m) -> std::size_t {
  const auto n = Rows(m).size();
  const auto page = PageRows(m);
  return n > page ? n - page : 0;
}

auto AtEnd(const PagerModel &m) -> bool { return m.top >= MaxTop(m); }

auto ScrollBy(PagerModel &m, long delta) -> void {
  const long top = static_cast<long>(m.top) + delta;
  m.top = static_cast<std::size_t>(
      std::clamp(top, 0L, static_cast<long>(MaxTop(m))));
}

auto Resize(PagerModel &m, std::size_t width, std::size_t height)
    -> void {
  if (width == m.width && height == m.height) return;
  const auto line = TopLine(m);
  m.width = std::max<std::size_t>(width, 1);
  m.height = std::max<std::size_t>(height, 2);
  GoToLine(m, line);
}

auto ToggleChop(PagerModel &m) -> void {
  const auto line = TopLine(m);
  m.chop = !m.chop;
  m.left = 0;
  GoToLine(m, line);
  m.status = m.chop ? "long lines are cut: left and right scroll"
                    : "long lines wrap";
}

auto Search(PagerModel &m, std::string_view pattern, bool backward)
    -> bool {
  if (pattern.empty()) {
    if (!m.regex) {
      m.status = "no pattern yet";
      return false;
    }
    m.backward = backward;
    Go(m, backward, /*fresh=*/false);
    return true;
  }
  // Smart case: a pattern with no capital letter ignores case.
  const bool has_upper = std::any_of(pattern.begin(), pattern.end(),
                                     [](char c) {
                                       return std::isupper(
                                                  static_cast<unsigned char>(
                                                      c)) != 0;
                                     });
  auto syntax = std::regex::extended;
  if (!has_upper) syntax |= std::regex::icase;
  try {
    m.regex.emplace(std::string(pattern), syntax);
  } catch (const std::regex_error &) {
    m.status = std::format("not a pattern: {}", pattern);
    return false;
  }
  m.pattern = std::string(pattern);
  m.backward = backward;
  m.match_line.reset();
  Go(m, backward, /*fresh=*/true);
  return true;
}

auto SearchAgain(PagerModel &m, bool reverse) -> void {
  Go(m, m.backward != reverse, /*fresh=*/false);
}

auto MatchColumns(const PagerModel &m, std::size_t line)
    -> std::vector<std::pair<std::size_t, std::size_t>> {
  std::vector<std::pair<std::size_t, std::size_t>> out;
  if (!m.regex || line >= m.plain.size()) return out;
  const auto &text = m.plain[line];
  for (auto it = std::sregex_iterator(text.begin(), text.end(), *m.regex);
       it != std::sregex_iterator(); ++it) {
    if (it->length() == 0) continue;
    const auto b = static_cast<std::size_t>(it->position());
    const auto e = b + static_cast<std::size_t>(it->length());
    out.emplace_back(ColOf(text, b), ColOf(text, e));
  }
  return out;
}

auto HandleKey(PagerModel &m, std::string_view key) -> void {
  m.status.clear();
  if (m.input == Input::SearchForward || m.input == Input::SearchBackward) {
    const bool backward = m.input == Input::SearchBackward;
    if (key == "Return") {
      m.input = Input::Normal;
      Search(m, m.typed, backward);
      m.typed.clear();
    } else if (key == "Escape" || key == "CtrlC") {
      m.input = Input::Normal;
      m.typed.clear();
    } else if (key == "Backspace") {
      if (m.typed.empty()) {
        m.input = Input::Normal;
      } else {
        // Remove one code point, not one byte.
        std::size_t cut = m.typed.size() - 1;
        while (cut > 0 && !IsLead(m.typed[cut])) --cut;
        m.typed.erase(cut);
      }
    } else if (IsCharacter(key)) {
      m.typed += key;
    }
    return;
  }
  if (m.input == Input::Option) {
    m.input = Input::Normal;
    if (key == "S") {
      ToggleChop(m);
    } else if (key != "Escape" && key != "CtrlC") {
      m.status = std::format("no option -{}: -S cuts long lines", key);
    }
    return;
  }
  const long page = static_cast<long>(PageRows(m));
  const bool forward = key == "j" || key == "Down" || key == "Return" ||
                       key == "e" || key == " " || key == "f" ||
                       key == "PageDown" || key == "CtrlF" ||
                       key == "d" || key == "CtrlD";
  if (forward && m.quit_at_end && AtEnd(m)) {
    m.quit = true;
    return;
  }
  if (key == "q" || key == "Q" || key == "Escape" || key == "CtrlC") {
    m.quit = true;
  } else if (key == "j" || key == "Down" || key == "Return" ||
             key == "e") {
    ScrollBy(m, 1);
  } else if (key == "k" || key == "Up" || key == "y") {
    ScrollBy(m, -1);
  } else if (key == " " || key == "f" || key == "PageDown" ||
             key == "CtrlF") {
    ScrollBy(m, page);
  } else if (key == "b" || key == "PageUp" || key == "CtrlB") {
    ScrollBy(m, -page);
  } else if (key == "d" || key == "CtrlD") {
    ScrollBy(m, std::max(page / 2, 1L));
  } else if (key == "u" || key == "CtrlU") {
    ScrollBy(m, -std::max(page / 2, 1L));
  } else if (key == "g" || key == "Home" || key == "<") {
    m.top = 0;
  } else if (key == "G" || key == "End" || key == ">") {
    m.top = MaxTop(m);
  } else if (key == "/") {
    m.input = Input::SearchForward;
    m.typed.clear();
  } else if (key == "?") {
    m.input = Input::SearchBackward;
    m.typed.clear();
  } else if (key == "n") {
    SearchAgain(m, /*reverse=*/false);
  } else if (key == "N") {
    SearchAgain(m, /*reverse=*/true);
  } else if (key == "-") {
    m.input = Input::Option;
  } else if (key == "Left" || key == "Right") {
    if (!m.chop) {
      m.status = "long lines wrap; -S cuts them and scrolls sideways";
    } else if (key == "Left") {
      m.left = m.left > m.width / 2 ? m.left - m.width / 2 : 0;
    } else {
      m.left += m.width / 2;
    }
  } else if (key == "h" || key == "H") {
    m.status = KeysHelp();
  } else {
    m.status = "h shows the keys, q quits";
  }
}

auto StatusLine(const PagerModel &m) -> std::string {
  std::string s;
  if (m.input == Input::SearchForward) {
    s = "/" + m.typed;
  } else if (m.input == Input::SearchBackward) {
    s = "?" + m.typed;
  } else if (m.input == Input::Option) {
    s = "-";
  } else if (!m.status.empty()) {
    s = m.status;
  } else {
    const auto rows = Rows(m);
    if (rows.empty()) {
      s = "(empty)  q quits";
    } else {
      const auto first = rows[std::min(m.top, rows.size() - 1)].line;
      const auto last_row =
          std::min(m.top + PageRows(m), rows.size()) - 1;
      const auto last = rows[last_row].line;
      const std::string where =
          last_row + 1 >= rows.size()
              ? std::string("(END)")
              : std::format("{}%", (last_row + 1) * 100 / rows.size());
      s = std::format("lines {}-{} of {}  {}  h keys, q quits", first + 1,
                      last + 1, m.lines.size(), where);
    }
  }
  if (Cols(s) > m.width) s.erase(ByteOf(s, m.width));
  return s;
}

auto ParseSgr(std::string_view raw) -> std::vector<Span> {
  std::vector<Span> out;
  Span cur;
  const auto flush = [&]() {
    if (!cur.text.empty()) {
      out.push_back(cur);
      cur.text.clear();
    }
  };
  for (std::size_t i = 0; i < raw.size(); ++i) {
    const char c = raw[i];
    if (c != '\x1b' || i + 1 >= raw.size()) {
      cur.text += c;
      continue;
    }
    if (raw[i + 1] == ']') {
      std::size_t j = i + 2;
      while (j < raw.size() && raw[j] != '\a' &&
             !(raw[j] == '\x1b' && j + 1 < raw.size() &&
               raw[j + 1] == '\\')) {
        ++j;
      }
      i = (j < raw.size() && raw[j] == '\x1b') ? j + 1 : j;
      continue;
    }
    if (raw[i + 1] != '[') {
      ++i;
      continue;
    }
    std::size_t j = i + 2;
    while (j < raw.size() && (raw[j] < 0x40 || raw[j] > 0x7e)) ++j;
    if (j >= raw.size() || raw[j] != 'm') {
      i = j;
      continue;
    }
    // Parameters, `;` or `:` separated; empty means 0.
    std::vector<int> p;
    int v = 0;
    bool any = false;
    for (std::size_t k = i + 2; k < j; ++k) {
      if (raw[k] == ';' || raw[k] == ':') {
        p.push_back(any ? v : 0);
        v = 0;
        any = false;
      } else if (raw[k] >= '0' && raw[k] <= '9') {
        v = v * 10 + (raw[k] - '0');
        any = true;
      }
    }
    p.push_back(any ? v : 0);
    i = j;
    Span next = cur;
    next.text.clear();
    for (std::size_t k = 0; k < p.size(); ++k) {
      const int n = p[k];
      // 38/48: an extended colour, 5;n or 2;r;g;b.
      if ((n == 38 || n == 48) && k + 1 < p.size()) {
        int value = -1;
        bool rgb = false;
        if (p[k + 1] == 5 && k + 2 < p.size()) {
          value = p[k + 2];
          k += 2;
        } else if (p[k + 1] == 2 && k + 4 < p.size()) {
          value = (p[k + 2] << 16) | (p[k + 3] << 8) | p[k + 4];
          rgb = true;
          k += 4;
        }
        if (n == 38) {
          next.fg = value;
          next.fg_rgb = rgb;
        } else {
          next.bg = value;
          next.bg_rgb = rgb;
        }
      } else if (n == 0) {
        next = Span{};
      } else if (n == 1) {
        next.bold = true;
      } else if (n == 2) {
        next.dim = true;
      } else if (n == 22) {
        next.bold = next.dim = false;
      } else if (n == 4) {
        next.underline = true;
      } else if (n == 24) {
        next.underline = false;
      } else if (n == 7) {
        next.inverse = true;
      } else if (n == 27) {
        next.inverse = false;
      } else if (n >= 30 && n <= 37) {
        next.fg = n - 30;
        next.fg_rgb = false;
      } else if (n >= 90 && n <= 97) {
        next.fg = n - 90 + 8;
        next.fg_rgb = false;
      } else if (n == 39) {
        next.fg = -1;
      } else if (n >= 40 && n <= 47) {
        next.bg = n - 40;
        next.bg_rgb = false;
      } else if (n >= 100 && n <= 107) {
        next.bg = n - 100 + 8;
        next.bg_rgb = false;
      } else if (n == 49) {
        next.bg = -1;
      }
    }
    flush();
    next.text = std::move(cur.text);
    cur = std::move(next);
  }
  flush();
  return out;
}

auto CanPage(const render::TerminalCaps &caps, const char *term,
             bool stdin_tty) -> bool {
  return caps.is_tty && stdin_tty && term != nullptr && *term != '\0' &&
         std::string_view(term) != "dumb";
}

namespace {

auto ToColor(int value, bool rgb) -> ftxui::Color {
  if (rgb) {
    return ftxui::Color::RGB(static_cast<std::uint8_t>(value >> 16),
                             static_cast<std::uint8_t>(value >> 8),
                             static_cast<std::uint8_t>(value));
  }
  if (value < 16) {
    return ftxui::Color(static_cast<ftxui::Color::Palette16>(value));
  }
  return ftxui::Color(static_cast<ftxui::Color::Palette256>(value & 0xff));
}

auto KeyName(const ftxui::Event &e) -> std::string {
  using ftxui::Event;
  if (e == Event::Return) return "Return";
  if (e == Event::Escape) return "Escape";
  if (e == Event::Backspace) return "Backspace";
  if (e == Event::ArrowUp) return "Up";
  if (e == Event::ArrowDown) return "Down";
  if (e == Event::ArrowLeft) return "Left";
  if (e == Event::ArrowRight) return "Right";
  if (e == Event::PageUp) return "PageUp";
  if (e == Event::PageDown) return "PageDown";
  if (e == Event::Home) return "Home";
  if (e == Event::End) return "End";
  if (e == Event::CtrlC) return "CtrlC";
  if (e == Event::CtrlD) return "CtrlD";
  if (e == Event::CtrlU) return "CtrlU";
  if (e == Event::CtrlF) return "CtrlF";
  if (e == Event::CtrlB) return "CtrlB";
  if (e.is_character()) return e.character();
  return {};
}

// FTXUI asks the terminal for its cursor shape when it starts
// (DECRQSS: ESC P $ q SP q, then ST) and reads the answer in its loop.
// A pager left before that answer arrives leaves it to the shell's
// prompt, where it is typed as `1$r1 q`; and a web terminal that
// replays its scrollback to a reopened drawer answers the question
// again, long after the pager has gone. The pager restores no cursor
// shape it changed, because it changes none, so the question is not
// asked and no shape is set on the way out: this buffer passes
// everything FTXUI writes but those two.
class NoCursorQuery : public std::streambuf {
 public:
  explicit NoCursorQuery(std::streambuf *out) : out_(out) {}

 protected:
  auto overflow(int_type c) -> int_type override {
    if (traits_type::eq_int_type(c, traits_type::eof())) {
      return traits_type::not_eof(c);
    }
    return out_->sputc(traits_type::to_char_type(c));
  }
  auto xsputn(const char *s, std::streamsize n) -> std::streamsize override {
    const std::string_view chunk(s, static_cast<std::size_t>(n));
    if (chunk == kQuery || chunk == kRestore) return n;
    return out_->sputn(s, n);
  }
  auto sync() -> int override { return out_->pubsync(); }

 private:
  static constexpr std::string_view kQuery = "\x1bP$q q\x1b\\";
  // What FTXUI "restores" when it never heard the answer: a block.
  static constexpr std::string_view kRestore = "\x1b[1 q";
  std::streambuf *out_;
};

}  // namespace

auto RunPager(std::string_view content, const render::TerminalCaps &caps,
              const render::Theme &theme, bool chop, bool quit_at_end)
    -> void {
  using ftxui::Element;
  using ftxui::Elements;
  using ftxui::text;
  const auto size = ftxui::Terminal::Size();
  PagerModel m = MakeModel(content, static_cast<std::size_t>(size.dimx),
                           static_cast<std::size_t>(size.dimy));
  m.chop = chop;
  m.quit_at_end = quit_at_end;
  const bool colour =
      !caps.force_plain && caps.colors != render::ColorDepth::None;
  // Parsed once per line, on first sight.
  std::map<std::size_t, std::vector<Span>> spans;

  const auto draw_row = [&](const Row &row) -> Element {
    auto it = spans.find(row.line);
    if (it == spans.end()) {
      it = spans.emplace(row.line, ParseSgr(m.lines[row.line])).first;
    }
    const std::size_t from = m.chop ? m.left : row.begin;
    const std::size_t to = m.chop ? m.left + m.width : row.end;
    const auto matches = MatchColumns(m, row.line);
    Elements pieces;
    std::size_t col = 0;
    for (const auto &sp : it->second) {
      const std::size_t n = Cols(sp.text);
      const std::size_t b = std::max(col, from);
      const std::size_t e = std::min(col + n, to);
      if (b < e) {
        // Cut at match edges so a match can be drawn on its own.
        std::vector<std::size_t> cuts = {b, e};
        for (const auto &[mb, me] : matches) {
          if (mb > b && mb < e) cuts.push_back(mb);
          if (me > b && me < e) cuts.push_back(me);
        }
        std::sort(cuts.begin(), cuts.end());
        for (std::size_t c = 0; c + 1 < cuts.size(); ++c) {
          const auto pb = cuts[c] - col;
          const auto pe = cuts[c + 1] - col;
          if (pb == pe) continue;
          const auto bb = ByteOf(sp.text, pb);
          Element el = text(sp.text.substr(bb, ByteOf(sp.text, pe) - bb));
          if (colour && sp.fg >= 0) {
            el = el | ftxui::color(ToColor(sp.fg, sp.fg_rgb));
          }
          if (colour && sp.bg >= 0) {
            el = el | ftxui::bgcolor(ToColor(sp.bg, sp.bg_rgb));
          }
          if (sp.bold) el = el | ftxui::bold;
          if (sp.dim) el = el | ftxui::dim;
          if (sp.underline) el = el | ftxui::underlined;
          bool hit = false;
          for (const auto &[mb, me] : matches) {
            if (cuts[c] >= mb && cuts[c] < me) hit = true;
          }
          if (sp.inverse != hit) el = el | ftxui::inverted;
          if (hit && colour) el = el | ftxui::color(theme.warn);
          pieces.push_back(std::move(el));
        }
      }
      col += n;
    }
    return ftxui::hbox(std::move(pieces));
  };

  auto screen = ftxui::ScreenInteractive::Fullscreen();
  // Selecting text to copy it is worth more here than a scroll wheel,
  // and a terminal that is not tracking the mouse turns the wheel
  // into arrow keys on its alternate screen anyway.
  screen.TrackMouse(false);
  // Ctrl-C is the pager's own: it leaves the pager, not the CLI.
  screen.ForceHandleCtrlC(false);

  auto view = ftxui::Renderer([&] {
    const auto dims = ftxui::Terminal::Size();
    Resize(m, static_cast<std::size_t>(std::max(dims.dimx, 1)),
           static_cast<std::size_t>(std::max(dims.dimy, 2)));
    const auto rows = Rows(m);
    const std::size_t page = PageRows(m);
    Elements lines;
    for (std::size_t r = m.top; r < m.top + page; ++r) {
      if (r < rows.size()) {
        lines.push_back(draw_row(rows[r]));
      } else {
        lines.push_back(text("~") | ftxui::dim);
      }
    }
    Element status = text(StatusLine(m)) | ftxui::inverted;
    if (colour && m.input == Input::Normal && !m.status.empty()) {
      status = status | ftxui::color(theme.info);
    }
    lines.push_back(status);
    return ftxui::vbox(std::move(lines));
  });
  auto app = ftxui::CatchEvent(view, [&](const ftxui::Event &e) {
    const auto key = KeyName(e);
    if (key.empty()) return false;
    HandleKey(m, key);
    if (m.quit) screen.Exit();
    return true;
  });
  std::cout << std::flush;
  NoCursorQuery filter(std::cout.rdbuf());
  std::streambuf *const previous = std::cout.rdbuf(&filter);
  try {
    screen.Loop(app);
  } catch (...) {
    std::cout.rdbuf(previous);
    throw;
  }
  std::cout.flush();
  std::cout.rdbuf(previous);
}

}  // namespace einheit::cli::pager
