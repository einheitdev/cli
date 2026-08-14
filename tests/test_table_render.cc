/// @file test_table_render.cc
/// @brief Tests for the FTXUI-backed table renderer. Because FTXUI's
/// exact byte output depends on the library version, we assert on
/// structural properties — presence of headers, ANSI codes for
/// semantics, column-drop behaviour — rather than exact strings.
// Copyright (c) 2026 Einheit Networks

#include <cstdint>
#include <sstream>
#include <string>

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
  EXPECT_NE(text.find("30 available"), std::string::npos) << text;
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
