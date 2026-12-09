/// @file test_theme_roles.cc
/// @brief Where the theme's roles are drawn: a product's colour on
/// the banner, and `dim` on JSON punctuation.
// Copyright (c) 2026 Einheit Networks

#include <sstream>
#include <string>

#include <gtest/gtest.h>

#include "einheit/cli/render/banner.h"
#include "einheit/cli/render/table.h"
#include "einheit/cli/render/terminal_caps.h"
#include "einheit/cli/render/theme.h"

namespace einheit::cli::render {
namespace {

auto Caps() -> TerminalCaps {
  TerminalCaps c;
  c.width = 100;
  c.colors = ColorDepth::Ansi256;
  c.unicode = true;
  c.is_tty = true;
  return c;
}

// The first character printed at or after `at`, past any SGR.
auto TextAt(const std::string &s, std::size_t at) -> char {
  while (at < s.size() && s[at] == '\x1b') {
    at = s.find('m', at) + 1;
  }
  return at < s.size() ? s[at] : '\0';
}

// Whether the text at `at` is drawn in the terminal's foreground: no
// foreground set before it, or the last one set is 39.
auto IsDefaultFg(const std::string &s, std::size_t at) -> bool {
  const auto last = s.rfind("\x1b[3", at);
  return last == std::string::npos || s.substr(last, 4) == "\x1b[39";
}

auto Info() -> BannerInfo {
  BannerInfo info;
  info.product_name = "f firewall";
  info.adapter_name = "f";
  info.version = "1.0";
  return info;
}

TEST(ThemeRoles, TheBannerDrawsTheProductsLetterInItsColour) {
  auto theme = EinheitAnsiTheme();
  // Without one, nothing is bright red.
  EXPECT_EQ(Banner(Info(), Caps(), theme).find("91m"), std::string::npos);
  theme.brand = ftxui::Color::RedLight;
  const auto out = Banner(Info(), Caps(), theme);
  const auto red = out.find("91m");
  ASSERT_NE(red, std::string::npos);
  // The red is on the "f", and "firewall" follows in the foreground.
  EXPECT_EQ(TextAt(out, red + 3), 'f');
  EXPECT_NE(out.find("firewall", red), std::string::npos);
  EXPECT_EQ(out.find("91m", red + 3), std::string::npos);
}

TEST(ThemeRoles, PlainCellsAreTheForegroundNotTheRulesColour) {
  // The bug: FTXUI's colour decorator is transparent for Default, so
  // a plain cell took the border colour the table's rules are
  // stained with, and headers too.
  Table t;
  AddColumn(t, "name", Align::Left, Priority::High);
  AddColumn(t, "state", Align::Left, Priority::High);
  AddRow(t, {Cell{"eth0"}, Cell{"up", Semantic::Good}});
  std::ostringstream out;
  auto theme = EinheitAnsiTheme();
  // Rules in colour 0.
  Renderer r(out, Caps(), OutputFormat::Table, theme);
  RenderFormatted(t, r);
  const auto s = out.str();
  for (const char *word : {"name", "eth0"}) {
    const auto at = s.find(word);
    ASSERT_NE(at, std::string::npos) << word;
    EXPECT_TRUE(IsDefaultFg(s, at)) << word;
  }
  // The rules are still colour 0 and `up` is green.
  EXPECT_NE(s.find("\x1b[30m"), std::string::npos);
  EXPECT_NE(s.find("\x1b[32m"), std::string::npos);
}

TEST(ThemeRoles, TheLogoIsTheForegroundNotTheFramesColour) {
  const auto out = Banner(Info(), Caps(), EinheitAnsiTheme());
  // The logo's first line has "_" in it; whatever colour came last
  // before it is the default foreground, not colour 0.
  const auto at = out.find("_");
  ASSERT_NE(at, std::string::npos);
  // Something before it was colour 0: the frame.
  EXPECT_NE(out.rfind("\x1b[30m", at), std::string::npos);
  EXPECT_TRUE(IsDefaultFg(out, at));
}

TEST(ThemeRoles, JsonPunctuationIsTheThemesDim) {
  Table t;
  AddColumn(t, "name", Align::Left, Priority::High);
  AddRow(t, {Cell{"eth0"}});
  std::ostringstream out;
  Renderer r(out, Caps(), OutputFormat::Json, EinheitAnsiTheme());
  RenderFormatted(t, r);
  // Colour 8, which the console's terminal paints its muted grey; not
  // the fixed xterm 244.
  EXPECT_NE(out.str().find("\x1b[90m["), std::string::npos);
  EXPECT_EQ(out.str().find("38;5;244"), std::string::npos);
}

}  // namespace
}  // namespace einheit::cli::render
