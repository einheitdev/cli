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
