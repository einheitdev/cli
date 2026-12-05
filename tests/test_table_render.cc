/// @file test_table_render.cc
/// @brief Tests for the FTXUI-backed table renderer. Because FTXUI's
/// exact byte output depends on the library version, we assert on
/// structural properties — presence of headers, ANSI codes for
/// semantics, column-drop behaviour — rather than exact strings.
// Copyright (c) 2026 Einheit Networks

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "einheit/cli/render/table.h"
#include "einheit/cli/render/terminal_caps.h"

namespace einheit::cli::render {
namespace {

auto PlainCaps(std::uint16_t width) -> TerminalCaps {
  TerminalCaps c;
  c.width = width;
  c.force_plain = true;
  c.colors = ColorDepth::None;
  c.unicode = false;
  return c;
}

auto ColorCaps(std::uint16_t width) -> TerminalCaps {
  TerminalCaps c;
  c.width = width;
  c.force_plain = false;
  c.colors = ColorDepth::Ansi16;
  c.unicode = true;
  return c;
}

auto MakeTunnelsTable() -> Table {
  Table t;
  AddColumn(t, "Tunnel", Align::Left, Priority::High);
  AddColumn(t, "Peer", Align::Left, Priority::High);
  AddColumn(t, "State", Align::Center, Priority::High);
  AddColumn(t, "Latency", Align::Right, Priority::Medium);
  AddColumn(t, "RX/TX", Align::Right, Priority::Low);

  AddRow(t, {Cell{"munich"}, Cell{"fleet://2:47"},
             Cell{"up", Semantic::Good}, Cell{"4.2ms"},
             Cell{"1.2M/800K"}});
  AddRow(t, {Cell{"berlin"}, Cell{"fleet://3:12"},
             Cell{"degraded", Semantic::Warn}, Cell{"120ms"},
             Cell{"200/100"}});
  return t;
}

// A unicode terminal with colour switched off: what a pipe or
// `--color never` gets on a UTF-8 locale.
auto PipedUnicodeCaps(std::uint16_t width) -> TerminalCaps {
  TerminalCaps c = PlainCaps(width);
  c.unicode = true;
  return c;
}

// A pipe or a file with no COLUMNS and no --width.
auto UnboundedCaps() -> TerminalCaps {
  TerminalCaps c = PipedUnicodeCaps(80);
  c.unbounded_width = true;
  return c;
}

// The text of every line, with the box border characters and the
// surrounding padding removed, joined by single spaces. Lets a test
// ask whether a wrapped sentence survived whole.
auto Unboxed(const std::string &s) -> std::string {
  std::string out;
  std::istringstream in(s);
  std::string line;
  while (std::getline(in, line)) {
    for (const char *glyph : {"\u2502", "\u256d", "\u256e", "\u2570",
                              "\u256f", "\u2500"}) {
      for (auto p = line.find(glyph); p != std::string::npos;
           p = line.find(glyph)) {
        line.erase(p, std::string(glyph).size());
      }
    }
    const auto b = line.find_first_not_of(' ');
    if (b == std::string::npos) continue;
    const auto e = line.find_last_not_of(' ');
    if (!out.empty()) out += ' ';
    out += line.substr(b, e - b + 1);
  }
  return out;
}

auto MaxLineColumns(const std::string &s) -> std::size_t {
  std::size_t best = 0;
  std::istringstream in(s);
  std::string line;
  while (std::getline(in, line)) {
    std::size_t n = 0;
    for (const char c : line) {
      if ((static_cast<unsigned char>(c) & 0xc0) != 0x80) ++n;
    }
    best = std::max(best, n);
  }
  return best;
}

const char kLongHint[] =
    "this interface has no hardware address yet; bring the link up "
    "with `set interfaces eth1 enable true`, commit, and run "
    "`show interfaces` again once the carrier is detected";

}  // namespace

TEST(TableRender, PlainWideIncludesAllHeaders) {
  const Table t = MakeTunnelsTable();
  std::ostringstream oss;
  Render(t, oss, PlainCaps(120));
  const auto s = oss.str();
  EXPECT_NE(s.find("Tunnel"), std::string::npos);
  EXPECT_NE(s.find("Peer"), std::string::npos);
  EXPECT_NE(s.find("State"), std::string::npos);
  EXPECT_NE(s.find("Latency"), std::string::npos);
  EXPECT_NE(s.find("RX/TX"), std::string::npos);
  EXPECT_NE(s.find("munich"), std::string::npos);
  EXPECT_NE(s.find("[OK]"), std::string::npos);
  EXPECT_NE(s.find("[WARN]"), std::string::npos);
}

TEST(TableRender, DropsLowestPriorityWhenNarrow) {
  const Table t = MakeTunnelsTable();
  std::ostringstream oss;
  Render(t, oss, PlainCaps(55));
  const auto s = oss.str();
  EXPECT_EQ(s.find("RX/TX"), std::string::npos);
  EXPECT_NE(s.find("Tunnel"), std::string::npos);
}

TEST(TableRender, DropsMediumWhenVeryNarrow) {
  const Table t = MakeTunnelsTable();
  std::ostringstream oss;
  Render(t, oss, PlainCaps(40));
  const auto s = oss.str();
  EXPECT_EQ(s.find("RX/TX"), std::string::npos);
  EXPECT_EQ(s.find("Latency"), std::string::npos);
  EXPECT_NE(s.find("Tunnel"), std::string::npos);
  EXPECT_NE(s.find("State"), std::string::npos);
}

TEST(TableRender, ColorEmitsAnsiForSemanticGood) {
  const Table t = MakeTunnelsTable();
  std::ostringstream oss;
  Render(t, oss, ColorCaps(120));
  const auto s = oss.str();
  // Some form of green + yellow escape must be present.
  EXPECT_TRUE(s.find("\x1b[32m") != std::string::npos ||
              s.find("\x1b[92m") != std::string::npos);
  EXPECT_TRUE(s.find("\x1b[33m") != std::string::npos ||
              s.find("\x1b[93m") != std::string::npos);
}

TEST(TableRender, EmptyTableRendersNothing) {
  Table t;
  std::ostringstream oss;
  Render(t, oss, PlainCaps(80));
  EXPECT_EQ(oss.str(), "");
}

TEST(TableRender, UnicodeBordersWhenCapable) {
  const Table t = MakeTunnelsTable();
  std::ostringstream oss;
  Render(t, oss, ColorCaps(200));
  const auto s = oss.str();
  // At least one unicode box-drawing character is present.
  EXPECT_TRUE(s.find("\xe2\x94") != std::string::npos)
      << "expected unicode box chars";
}

TEST(TableRender, NoUnicodeWhenPlain) {
  const Table t = MakeTunnelsTable();
  std::ostringstream oss;
  Render(t, oss, PlainCaps(200));
  const auto s = oss.str();
  // Plain-mode output must not contain unicode box-drawing chars.
  EXPECT_EQ(s.find("\xe2\x94"), std::string::npos);
  EXPECT_FALSE(s.empty());
}

TEST(TableRender, PipedOutputHasNoEscapesAndNoCarriageReturns) {
  // FTXUI emits "\r\n" between rows and SGR for bold headers whatever
  // the caps say. Neither belongs in a pipe.
  const Table t = MakeTunnelsTable();
  for (const auto &caps : {PlainCaps(120), PipedUnicodeCaps(120)}) {
    std::ostringstream oss;
    Render(t, oss, caps);
    const auto s = oss.str();
    EXPECT_NE(s.find("Tunnel"), std::string::npos) << s;
    EXPECT_EQ(s.find('\x1b'), std::string::npos) << s;
    EXPECT_EQ(s.find('\r'), std::string::npos) << s;
  }
}

TEST(TableRender, ColourOnStillUsesPlainNewlines) {
  const Table t = MakeTunnelsTable();
  std::ostringstream oss;
  Render(t, oss, ColorCaps(120));
  EXPECT_EQ(oss.str().find('\r'), std::string::npos);
  EXPECT_NE(oss.str().find('\x1b'), std::string::npos);
}

// ── WrapText ────────────────────────────────────────────────────

TEST(WrapText, BreaksOnSpacesWithinTheWidth) {
  const auto lines = WrapText("the quick brown fox jumps", 10);
  const std::vector<std::string> want = {"the quick", "brown fox",
                                         "jumps"};
  EXPECT_EQ(lines, want);
}

TEST(WrapText, SplitsAWordWiderThanTheLine) {
  const auto lines = WrapText("see /var/lib/einheit/state", 8);
  const std::vector<std::string> want = {"see", "/var/lib", "/einheit",
                                         "/state"};
  EXPECT_EQ(lines, want);
}

TEST(WrapText, KeepsEmbeddedNewlinesAndCountsCodePoints) {
  // The em dash is three bytes and one column.
  const auto lines = WrapText("a \u2014 b\nc", 5);
  const std::vector<std::string> want = {"a \u2014 b", "c"};
  EXPECT_EQ(lines, want);
}

TEST(WrapText, EmptyIsOneEmptyLine) {
  EXPECT_EQ(WrapText("", 10), std::vector<std::string>{""});
}

// ── RenderError ─────────────────────────────────────────────────

TEST(RenderError, LongHintAppearsInFullAtDefaultWidth) {
  // The hint was cut at the 80th column: `...has no hardware ad│`.
  std::ostringstream oss;
  Renderer r(oss, PipedUnicodeCaps(80));
  RenderError("no_hwaddr", "eth1 cannot be shown", kLongHint, r);
  const auto s = oss.str();
  EXPECT_NE(Unboxed(s).find(kLongHint), std::string::npos) << s;
  EXPECT_LE(MaxLineColumns(s), 80u) << s;
}

TEST(RenderError, LongMessageWrapsToANarrowWidth) {
  const std::string msg(
      "the candidate configuration references interface eth7, which "
      "this box does not have");
  std::ostringstream oss;
  Renderer r(oss, PipedUnicodeCaps(40));
  RenderError("bad_ref", msg, "", r);
  const auto s = oss.str();
  EXPECT_NE(Unboxed(s).find(msg), std::string::npos) << s;
  EXPECT_LE(MaxLineColumns(s), 40u) << s;
  EXPECT_EQ(s.find("hint:"), std::string::npos) << s;
}

TEST(RenderError, RespectsAWideConfiguredWidth) {
  // `--width 220`: the whole hint fits on one line, so it gets one.
  std::ostringstream oss;
  Renderer r(oss, PipedUnicodeCaps(220));
  RenderError("no_hwaddr", "eth1 cannot be shown", kLongHint, r);
  const auto s = oss.str();
  EXPECT_NE(s.find(std::string("hint: ") + kLongHint), std::string::npos)
      << s;
  EXPECT_LE(MaxLineColumns(s), 220u) << s;
}

TEST(RenderError, PlainBoxCarriesNoEscapes) {
  std::ostringstream oss;
  Renderer r(oss, PipedUnicodeCaps(80));
  RenderError("e", "m", "h", r);
  EXPECT_EQ(oss.str().find('\x1b'), std::string::npos) << oss.str();
  EXPECT_EQ(oss.str().find('\r'), std::string::npos) << oss.str();
}

// -- width honesty ----------------------------------------------------
//
// FTXUI's `Dimension::Fit(element, extend_beyond_screen)` only lifts
// the *height* clamp; the width was always capped at the real
// terminal, which falls back to 80 columns whenever stdout is not a
// tty. So a redirected or piped table was cut mid-cell — and a MAC
// address clipped to sixteen characters still looks like a MAC
// address. Two properties hold that shut: the caller's width is the
// width, and when even that is not enough, the clipping is announced.

auto WideTable() -> Table {
  Table t;
  AddColumn(t, "MAC", Align::Left, Priority::High);
  AddColumn(t, "ADDRESS", Align::Left, Priority::High);
  AddColumn(t, "NOTE", Align::Left, Priority::High);
  AddRow(t, {Cell{"aa:bb:cc:dd:ee:01"}, Cell{"10.10.0.101"},
             Cell{"a description long enough to matter here"}});
  return t;
}

TEST(TableWidth, TheCallersWidthIsTheWidth) {
  std::ostringstream out;
  auto caps = PlainCaps(140);
  Render(WideTable(), out, caps);
  const auto text = out.str();
  EXPECT_NE(text.find("aa:bb:cc:dd:ee:01"), std::string::npos)
      << "the MAC was cut even though 140 columns were asked for:\n"
      << text;
  EXPECT_NE(text.find("a description long enough to matter here"),
            std::string::npos);
  EXPECT_EQ(text.find("clipped"), std::string::npos)
      << "nothing was clipped, so nothing should say so";
}

TEST(TableWidth, ClippingIsAnnouncedWhenItCannotBeAvoided) {
  std::ostringstream out;
  // Every column is High priority, so none can be dropped and the
  // content genuinely does not fit.
  auto caps = PlainCaps(30);
  Render(WideTable(), out, caps);
  const auto text = out.str();
  EXPECT_NE(text.find("clipped"), std::string::npos)
      << "silent truncation is indistinguishable from data:\n"
      << text;
  // The wording is the kept implementation's (the two branches fixed
  // this independently); the property is that the note exists.
  EXPECT_NE(text.find("values are clipped"), std::string::npos) << text;
}

TEST(TableWidth, TheClippingNoteFitsTheWidthItApologisesFor) {
  // The note was one line of about 85 columns, so on a 40-column
  // terminal the apology for clipping was itself the widest thing on
  // screen, and was clipped.
  std::ostringstream out;
  Render(WideTable(), out, PlainCaps(40));
  const auto text = out.str();
  EXPECT_NE(text.find("clipped"), std::string::npos) << text;
  std::istringstream lines(text);
  std::string line;
  while (std::getline(lines, line)) {
    if (line.find("note:") == std::string::npos &&
        line.find("Widen") == std::string::npos &&
        line.find("json") == std::string::npos) {
      continue;
    }
    EXPECT_LE(MaxLineColumns(line), 40u) << text;
  }
}

TEST(TableWidth, DroppingLowPriorityColumnsStillCountsAsFitting) {
  Table t;
  AddColumn(t, "MAC", Align::Left, Priority::High);
  AddColumn(t, "ADDRESS", Align::Left, Priority::High);
  AddColumn(t, "COMMENT", Align::Left, Priority::Low);
  AddRow(t, {Cell{"aa:bb:cc:dd:ee:01"}, Cell{"10.10.0.101"},
             Cell{"a long comment that has to go somewhere"}});
  std::ostringstream out;
  auto caps = PlainCaps(44);
  Render(t, out, caps);
  const auto text = out.str();
  EXPECT_EQ(text.find("COMMENT"), std::string::npos)
      << "the droppable column should have been dropped";
  EXPECT_NE(text.find("aa:bb:cc:dd:ee:01"), std::string::npos)
      << text;
  EXPECT_EQ(text.find("clipped"), std::string::npos)
      << "dropping a column is not clipping one:\n" << text;
}

// -- no terminal, no width ------------------------------------------
//
// `unbounded_width` is what DetectTerminal() reports when stdout is not
// a terminal and neither COLUMNS nor --width named a width. A script or a
// log has no edge to clip at, so it gets every value whole, every
// column, no apology, and no padding trailing the lines.

TEST(TableWidth, UnboundedRendersFullWidthWithNoNote) {
  Table t = WideTable();
  AddColumn(t, "COMMENT", Align::Left, Priority::Low);
  t.rows[0].push_back(
      Cell{"a low-priority comment that a narrow terminal would drop"});
  std::ostringstream out;
  Render(t, out, UnboundedCaps());
  const auto text = out.str();
  for (const char *whole :
       {"aa:bb:cc:dd:ee:01", "10.10.0.101",
        "a description long enough to matter here", "COMMENT",
        "a low-priority comment that a narrow terminal would drop"}) {
    EXPECT_NE(text.find(whole), std::string::npos)
        << "'" << whole << "' was cut:\n" << text;
  }
  EXPECT_EQ(text.find("note:"), std::string::npos) << text;
  EXPECT_EQ(text.find("clipped"), std::string::npos) << text;
  EXPECT_EQ(text.find("hidden"), std::string::npos) << text;
  EXPECT_GT(MaxLineColumns(text), 80u)
      << "the table should be wider than the old 80 fallback";
  std::istringstream lines(text);
  std::string line;
  while (std::getline(lines, line)) {
    EXPECT_TRUE(line.empty() || line.back() != ' ')
        << "trailing padding: '" << line << "'";
  }
}

TEST(TableWidth, UnboundedMatchesAWideEnoughTerminal) {
  // Natural width is exactly what a terminal wider than the table
  // would show; the only difference is the trailing padding, which a
  // terminal keeps and a file does not.
  std::ostringstream unbounded;
  std::ostringstream wide;
  Render(WideTable(), unbounded, UnboundedCaps());
  Render(WideTable(), wide, PipedUnicodeCaps(500));
  std::istringstream a(unbounded.str());
  std::istringstream b(wide.str());
  std::string la;
  std::string lb;
  std::size_t n = 0;
  while (std::getline(b, lb)) {
    ASSERT_TRUE(std::getline(a, la)) << unbounded.str();
    const auto e = lb.find_last_not_of(' ');
    EXPECT_EQ(la, e == std::string::npos ? "" : lb.substr(0, e + 1));
    ++n;
  }
  EXPECT_FALSE(std::getline(a, la));
  EXPECT_GE(n, 2u);
}

TEST(TableWidth, BoundedOutputIsUnchangedByTheTrim) {
  // A terminal's lines keep their padding: tty output is byte-for-byte
  // what it was.
  std::ostringstream out;
  Render(WideTable(), out, PipedUnicodeCaps(500));
  EXPECT_NE(out.str().find(" \n"), std::string::npos) << out.str();
}

TEST(TableWidth, ABoundedWidthStillClips) {
  // The tty path is unchanged: 80 columns still clip and say so.
  Table t = WideTable();
  t.rows[0][2] = Cell{std::string(120, 'x')};
  std::ostringstream out;
  Render(t, out, PipedUnicodeCaps(80));
  const auto text = out.str();
  EXPECT_NE(text.find("values are clipped"), std::string::npos) << text;
  EXPECT_EQ(text.find(std::string(120, 'x')), std::string::npos) << text;
}

TEST(ErrorBox, UnboundedWidthStillWraps) {
  // An error box is prose, wrapped rather than clipped; with no width
  // it keeps the 80-column wrap.
  std::ostringstream out;
  Renderer r(out, UnboundedCaps());
  RenderError("code", "message", kLongHint, r);
  const auto text = out.str();
  EXPECT_LE(MaxLineColumns(text), 80u) << text;
  EXPECT_NE(Unboxed(text).find("once the carrier is detected"),
            std::string::npos)
      << text;
}

// -- errors that fit ---------------------------------------------------
//
// The error box is where the words telling an operator what to do next
// live. It used to cut them at the terminal edge with nothing to
// signal that the rest existed, so a long hint arrived as half a
// sentence — worst of all on the anti-lockout path, where the hint is
// the recovery procedure.

TEST(ErrorBox, TheHintSurvivesANarrowTerminal) {
  const std::string hint =
      "start it (systemctl start f-confd), or use `apply system` and "
      "accept that a change which severs your access will not be "
      "rolled back";
  std::ostringstream out;
  auto caps = ColorCaps(78);
  Renderer r(out, caps);
  RenderError("no_confd", "the revert timer lives in f-confd", hint,
              r);
  const auto text = out.str();
  for (const char *word :
       {"systemctl", "severs", "rolled", "back"}) {
    EXPECT_NE(text.find(word), std::string::npos)
        << "'" << word << "' was cut off:\n"
        << text;
  }
}

TEST(ErrorBox, PlainModeWrapsToo) {
  std::ostringstream out;
  auto caps = PlainCaps(60);
  Renderer r(out, caps);
  RenderError(
      "code",
      "a message long enough that it cannot possibly fit inside "
      "sixty columns without being broken across lines",
      "and a hint that is also far too long for one line of a narrow "
      "terminal window",
      r);
  const auto text = out.str();
  EXPECT_NE(text.find("broken across lines"), std::string::npos)
      << text;
  EXPECT_NE(text.find("terminal window"), std::string::npos) << text;
}

}  // namespace einheit::cli::render
