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

}  // namespace einheit::cli::render
