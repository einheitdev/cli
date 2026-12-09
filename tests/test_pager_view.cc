/// @file test_pager_view.cc
/// @brief The built-in pager's model: scrolling, wrapping, searching
/// and keys, with no terminal.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/pager_view.h"

#include <gtest/gtest.h>

#include <string>

namespace einheit::cli::pager {
namespace {

// `n` numbered lines, "line 1" to "line n".
auto Numbered(std::size_t n) -> std::string {
  std::string out;
  for (std::size_t i = 1; i <= n; ++i) {
    out += "line " + std::to_string(i) + "\n";
  }
  return out;
}

auto Keys(PagerModel &m, std::initializer_list<const char *> keys) -> void {
  for (const auto *k : keys) HandleKey(m, k);
}

auto Type(PagerModel &m, std::string_view text) -> void {
  for (const char c : text) HandleKey(m, std::string(1, c));
}

TEST(PagerModel, LinesAndRows) {
  auto m = MakeModel("a\n\x1b[31mred\x1b[0m\n\nlast", 10, 5);
  ASSERT_EQ(m.lines.size(), 4u);
  EXPECT_EQ(m.plain[1], "red");
  EXPECT_EQ(m.plain[2], "");
  EXPECT_EQ(Rows(m).size(), 4u);
  EXPECT_EQ(PageRows(m), 4u);
  EXPECT_EQ(MaxTop(m), 0u);
  EXPECT_TRUE(AtEnd(m));
}

TEST(PagerModel, TabsBecomeSpaces) {
  auto m = MakeModel("a\tb\n", 80, 24);
  EXPECT_EQ(m.plain[0], "a       b");
}

TEST(PagerModel, ScrollingIsClamped) {
  auto m = MakeModel(Numbered(100), 80, 11);
  EXPECT_EQ(PageRows(m), 10u);
  EXPECT_EQ(MaxTop(m), 90u);
  ScrollBy(m, -5);
  EXPECT_EQ(m.top, 0u);
  ScrollBy(m, 1000);
  EXPECT_EQ(m.top, 90u);
  EXPECT_TRUE(AtEnd(m));
}

TEST(PagerModel, LongLinesWrapOrAreCut) {
  auto m = MakeModel(std::string(25, 'x') + "\nshort\n", 10, 5);
  auto rows = Rows(m);
  ASSERT_EQ(rows.size(), 4u);
  EXPECT_EQ(rows[0].begin, 0u);
  EXPECT_EQ(rows[0].end, 10u);
  EXPECT_EQ(rows[2].begin, 20u);
  EXPECT_EQ(rows[2].end, 25u);
  EXPECT_EQ(rows[3].line, 1u);
  ToggleChop(m);
  EXPECT_TRUE(m.chop);
  EXPECT_EQ(Rows(m).size(), 2u);
  // Sideways only when cut.
  HandleKey(m, "Right");
  EXPECT_EQ(m.left, 5u);
  HandleKey(m, "Left");
  EXPECT_EQ(m.left, 0u);
}

TEST(PagerModel, UnicodeIsCountedInCodePoints) {
  auto m = MakeModel("────\n", 2, 5);
  EXPECT_EQ(Rows(m).size(), 2u);
}

TEST(PagerModel, ToggleAndResizeKeepTheTopLine) {
  auto m = MakeModel(std::string(30, 'x') + "\n" + Numbered(50), 10, 6);
  m.top = 3;
  // Row 3 is "line 1" (the long line takes rows 0 to 2).
  ASSERT_EQ(Rows(m)[m.top].line, 1u);
  ToggleChop(m);
  EXPECT_EQ(Rows(m)[m.top].line, 1u);
  Resize(m, 5, 6);
  EXPECT_EQ(Rows(m)[m.top].line, 1u);
}

TEST(PagerKeys, Movement) {
  auto m = MakeModel(Numbered(100), 80, 11);
  Keys(m, {"j", "Down", "Return"});
  EXPECT_EQ(m.top, 3u);
  Keys(m, {"k"});
  EXPECT_EQ(m.top, 2u);
  Keys(m, {" "});
  EXPECT_EQ(m.top, 12u);
  Keys(m, {"b"});
  EXPECT_EQ(m.top, 2u);
  Keys(m, {"d"});
  EXPECT_EQ(m.top, 7u);
  Keys(m, {"u"});
  EXPECT_EQ(m.top, 2u);
  Keys(m, {"G"});
  EXPECT_EQ(m.top, 90u);
  Keys(m, {"g"});
  EXPECT_EQ(m.top, 0u);
  Keys(m, {"End"});
  EXPECT_EQ(m.top, 90u);
  Keys(m, {"Home", "PageDown"});
  EXPECT_EQ(m.top, 10u);
  EXPECT_FALSE(m.quit);
}

TEST(PagerKeys, QuitAndCtrlC) {
  for (const char *k : {"q", "Q", "CtrlC", "Escape"}) {
    auto m = MakeModel(Numbered(5), 80, 24);
    HandleKey(m, k);
    EXPECT_TRUE(m.quit) << k;
  }
}

TEST(PagerKeys, MoreLeavesAtTheEndLessDoesNot) {
  auto less = MakeModel(Numbered(30), 80, 11);
  Keys(less, {" ", " ", " ", " "});
  EXPECT_TRUE(AtEnd(less));
  EXPECT_FALSE(less.quit);

  auto more = MakeModel(Numbered(30), 80, 11);
  more.quit_at_end = true;
  Keys(more, {" ", " "});
  EXPECT_TRUE(AtEnd(more));
  EXPECT_FALSE(more.quit);
  Keys(more, {" "});
  EXPECT_TRUE(more.quit);
}

TEST(PagerKeys, DashSTogglesWrapping) {
  auto m = MakeModel(Numbered(3), 80, 24);
  Keys(m, {"-"});
  EXPECT_EQ(m.input, Input::Option);
  EXPECT_EQ(StatusLine(m), "-");
  Keys(m, {"S"});
  EXPECT_TRUE(m.chop);
  EXPECT_EQ(m.input, Input::Normal);
  Keys(m, {"-", "x"});
  EXPECT_TRUE(m.chop);
  EXPECT_NE(m.status.find("no option -x"), std::string::npos);
}

TEST(PagerSearch, ForwardNextPreviousAndBack) {
  auto m = MakeModel(Numbered(100), 80, 11);
  HandleKey(m, "/");
  EXPECT_EQ(m.input, Input::SearchForward);
  Type(m, "line 5");
  EXPECT_EQ(StatusLine(m), "/line 5");
  HandleKey(m, "Return");
  EXPECT_EQ(m.input, Input::Normal);
  // line 5 is index 4, and the screen goes to it.
  ASSERT_TRUE(m.match_line.has_value());
  EXPECT_EQ(*m.match_line, 4u);
  EXPECT_EQ(m.top, 4u);
  HandleKey(m, "n");
  EXPECT_EQ(*m.match_line, 49u);
  HandleKey(m, "n");
  // "line 50" .. "line 59": the next one is line 50 (index 49) then 50.
  EXPECT_EQ(*m.match_line, 50u);
  HandleKey(m, "N");
  EXPECT_EQ(*m.match_line, 49u);

  HandleKey(m, "G");
  HandleKey(m, "?");
  Type(m, "line 1$");
  HandleKey(m, "Return");
  EXPECT_EQ(*m.match_line, 0u);
  EXPECT_EQ(m.top, 0u);
}

TEST(PagerSearch, MatchColumnsAndSmartCase) {
  auto m = MakeModel("Eth0 eth1 │ eth2\n", 80, 24);
  ASSERT_TRUE(Search(m, "eth", false));
  const auto cols = MatchColumns(m, 0);
  ASSERT_EQ(cols.size(), 3u);
  EXPECT_EQ(cols[0], (std::pair<std::size_t, std::size_t>{0, 3}));
  // After the box-drawing character, columns are code points.
  EXPECT_EQ(cols[2], (std::pair<std::size_t, std::size_t>{12, 15}));
  ASSERT_TRUE(Search(m, "Eth", false));
  EXPECT_EQ(MatchColumns(m, 0).size(), 1u);
}

TEST(PagerSearch, NothingFoundAndBadPatterns) {
  auto m = MakeModel(Numbered(10), 80, 24);
  EXPECT_TRUE(Search(m, "nothing", false));
  EXPECT_NE(m.status.find("not found"), std::string::npos);
  EXPECT_FALSE(m.match_line.has_value());
  EXPECT_FALSE(Search(m, "(", false));
  EXPECT_NE(m.status.find("not a pattern"), std::string::npos);
  auto fresh = MakeModel(Numbered(10), 80, 24);
  HandleKey(fresh, "n");
  EXPECT_NE(fresh.status.find("no pattern"), std::string::npos);
  ASSERT_TRUE(Search(fresh, "line 9", false));
  HandleKey(fresh, "n");
  EXPECT_NE(fresh.status.find("no more matches below"), std::string::npos);
}

TEST(PagerSearch, TypingCanBeEditedAndAbandoned) {
  auto m = MakeModel(Numbered(10), 80, 24);
  HandleKey(m, "/");
  Type(m, "lx");
  HandleKey(m, "Backspace");
  Type(m, "ine 3");
  HandleKey(m, "Return");
  EXPECT_EQ(m.pattern, "line 3");
  HandleKey(m, "/");
  Type(m, "zzz");
  HandleKey(m, "Escape");
  EXPECT_EQ(m.input, Input::Normal);
  EXPECT_EQ(m.pattern, "line 3");
  EXPECT_FALSE(m.quit);
  HandleKey(m, "/");
  HandleKey(m, "CtrlC");
  EXPECT_FALSE(m.quit);
  EXPECT_EQ(m.input, Input::Normal);
}

TEST(PagerSearch, ACutLineScrollsSidewaysToTheMatch) {
  auto m = MakeModel(std::string(100, '.') + "needle\n", 20, 5);
  m.chop = true;
  ASSERT_TRUE(Search(m, "needle", false));
  EXPECT_LE(m.left, 100u);
  EXPECT_GE(m.left + m.width, 106u);
}

TEST(PagerStatus, SaysWhereAndHow) {
  auto m = MakeModel(Numbered(100), 80, 11);
  EXPECT_EQ(StatusLine(m).rfind("lines 1-10 of 100  10%", 0), 0u)
      << StatusLine(m);
  HandleKey(m, "G");
  EXPECT_NE(StatusLine(m).find("(END)"), std::string::npos);
  HandleKey(m, "h");
  EXPECT_NE(StatusLine(m).find("j k line"), std::string::npos);
  HandleKey(m, "k");
  EXPECT_EQ(StatusLine(m).find("j k line"), std::string::npos);
  auto narrow = MakeModel(Numbered(100), 12, 11);
  EXPECT_LE(StatusLine(narrow).size(), 12u);
}

TEST(PagerSgr, StylesAreRead) {
  const auto spans = ParseSgr(
      "a\x1b[1;31mb\x1b[38;5;200mc\x1b[38;2;1;2;3;7md\x1b[0me\x1b]8;;u"
      "\x1b\\f");
  ASSERT_EQ(spans.size(), 5u);
  EXPECT_EQ(spans[0].text, "a");
  EXPECT_EQ(spans[0].fg, -1);
  EXPECT_EQ(spans[1].text, "b");
  EXPECT_TRUE(spans[1].bold);
  EXPECT_EQ(spans[1].fg, 1);
  EXPECT_EQ(spans[2].fg, 200);
  EXPECT_FALSE(spans[2].fg_rgb);
  EXPECT_TRUE(spans[3].fg_rgb);
  EXPECT_EQ(spans[3].fg, 0x010203);
  EXPECT_TRUE(spans[3].inverse);
  EXPECT_EQ(spans[4].text, "ef");
  EXPECT_FALSE(spans[4].bold);
  EXPECT_EQ(spans[4].fg, -1);
}

TEST(PagerModes, Words) {
  EXPECT_EQ(ParsePagerMode("off"), PagerMode::Off);
  EXPECT_EQ(ParsePagerMode("on"), PagerMode::Builtin);
  EXPECT_EQ(ParsePagerMode("builtin"), PagerMode::Builtin);
  EXPECT_EQ(ParsePagerMode("external"), PagerMode::External);
  EXPECT_FALSE(ParsePagerMode("less").has_value());
  EXPECT_EQ(PagerModeName(PagerMode::Builtin), "builtin");
}

TEST(PagerModes, OnlyATerminalCanPage) {
  render::TerminalCaps tty;
  tty.is_tty = true;
  EXPECT_TRUE(CanPage(tty, "xterm-256color", true));
  EXPECT_FALSE(CanPage(tty, "dumb", true));
  EXPECT_FALSE(CanPage(tty, nullptr, true));
  EXPECT_FALSE(CanPage(tty, "", true));
  EXPECT_FALSE(CanPage(tty, "xterm", false));
  render::TerminalCaps piped;
  EXPECT_FALSE(CanPage(piped, "xterm", true));
  // No colour is no reason not to page.
  tty.colors = render::ColorDepth::None;
  tty.force_plain = true;
  EXPECT_TRUE(CanPage(tty, "xterm", true));
}

}  // namespace
}  // namespace einheit::cli::pager
