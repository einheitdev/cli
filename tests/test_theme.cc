/// @file test_theme.cc
/// @brief Theme palette + YAML loading tests.
// Copyright (c) 2026 Einheit Networks

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <system_error>

#include <gtest/gtest.h>

#include "einheit/cli/render/terminal_caps.h"
#include "einheit/cli/render/theme.h"

namespace einheit::cli::render {
namespace {

class TmpDir {
 public:
  TmpDir() {
    path_ =
        std::filesystem::temp_directory_path() /
        std::format("einheit_theme_{}_{}",
                    static_cast<int>(::getpid()), counter_++);
    std::filesystem::create_directories(path_);
  }
  ~TmpDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  auto Path() const -> std::string { return path_.string(); }

 private:
  static inline int counter_ = 0;
  std::filesystem::path path_;
};

}  // namespace

TEST(Theme, PaletteFactoriesReturnValidThemes) {
  // Smoke: both factories return themes without throwing.
  (void)DefaultDarkTrueColor();
  (void)DefaultDarkAnsi();
  SUCCEED();
}

TEST(Theme, PickThemeByCaps) {
  TerminalCaps caps_true;
  caps_true.colors = ColorDepth::TrueColor;
  caps_true.unicode = true;
  caps_true.is_tty = true;
  (void)PickTheme(caps_true);

  TerminalCaps caps_ansi;
  caps_ansi.colors = ColorDepth::Ansi16;
  (void)PickTheme(caps_ansi);

  TerminalCaps caps_none;
  caps_none.colors = ColorDepth::None;
  caps_none.force_plain = true;
  (void)PickTheme(caps_none);
  SUCCEED();
}

TEST(Theme, ParseHexAndName) {
  const auto fallback = ftxui::Color::Red;
  // Hex literal.
  (void)ParseColor("#9ECE6A", fallback);
  // Enum name, multiple spellings.
  (void)ParseColor("GreenLight", fallback);
  (void)ParseColor("green-light", fallback);
  (void)ParseColor("green_light", fallback);
  // Unknown → fallback (not crashable).
  (void)ParseColor("not-a-color", fallback);
  SUCCEED();
}

TEST(Theme, LoadsFromYamlWithHexAndNames) {
  TmpDir d;
  {
    std::ofstream f(d.Path() + "/theme.yaml");
    f << "good: \"#9ECE6A\"\n"
         "warn: \"#E0AF68\"\n"
         "bad: \"RedLight\"\n";
  }
  auto t = LoadTheme(d.Path() + "/theme.yaml", DefaultDarkAnsi());
  ASSERT_TRUE(t.has_value()) << t.error().message;
  SUCCEED();
}

TEST(Theme, MutedIsAFixedGreyOrTheTerminalsOwnForeground) {
  EXPECT_EQ(MutedXterm(ColorDepth::TrueColor), kMutedXterm);
  EXPECT_EQ(MutedXterm(ColorDepth::Ansi256), kMutedXterm);
  EXPECT_FALSE(MutedXterm(ColorDepth::Ansi16).has_value());
  EXPECT_FALSE(MutedXterm(ColorDepth::None).has_value());

  EXPECT_EQ(MutedSgr(ColorDepth::Ansi256), "\x1b[38;5;244m");
  EXPECT_EQ(MutedSgr(ColorDepth::TrueColor), "\x1b[38;5;244m");
  // Not SGR 90 and not SGR 30: nothing at all.
  EXPECT_EQ(MutedSgr(ColorDepth::Ansi16), "");
  EXPECT_EQ(MutedSgr(ColorDepth::None), "");

  EXPECT_EQ(MutedColor(ColorDepth::Ansi16), ftxui::Color::Default);
  EXPECT_NE(MutedColor(ColorDepth::Ansi256), ftxui::Color::Default);
  EXPECT_NE(MutedColor(ColorDepth::Ansi256), ftxui::Color::GrayDark);
}

// Colours 0, 7, 8 and 15 look like whatever the terminal theme says,
// and each is the background of some theme in common use. A theme the
// framework picks by itself must not draw text in any of them.
TEST(Theme, NoDefaultThemeDrawsTextInAPaletteGrey) {
  const ftxui::Color greys[] = {
      ftxui::Color::Black, ftxui::Color::GrayLight,
      ftxui::Color::GrayDark, ftxui::Color::White};
  const Theme themes[] = {DefaultDarkTrueColor(), DefaultDarkAnsi(),
                          DefaultLightTrueColor(), DefaultLightAnsi()};
  for (const auto &t : themes) {
    for (const auto &grey : greys) {
      EXPECT_NE(t.dim, grey);
      EXPECT_NE(t.emphasis, grey);
      EXPECT_NE(t.border, grey);
      EXPECT_NE(t.prompt_at, grey);
    }
  }
}

TEST(Theme, AtSixteenColoursTheGreyRolesAreTheTerminalsForeground) {
  // A named theme is RGB, and at sixteen colours its greys would be
  // mapped onto the palette's.
  const auto safe = ForDepth(OceanTheme(), ColorDepth::Ansi16);
  EXPECT_EQ(safe.dim, ftxui::Color::Default);
  EXPECT_EQ(safe.border, ftxui::Color::Default);
  EXPECT_EQ(safe.emphasis, ftxui::Color::Default);
  EXPECT_EQ(safe.prompt_at, ftxui::Color::Default);
  // The hues are kept.
  EXPECT_EQ(safe.good, OceanTheme().good);
  EXPECT_EQ(safe.bad, OceanTheme().bad);

  // With 256 colours a theme is what it says it is.
  const auto same = ForDepth(OceanTheme(), ColorDepth::Ansi256);
  EXPECT_EQ(same.dim, OceanTheme().dim);
  EXPECT_EQ(same.emphasis, OceanTheme().emphasis);
}

TEST(Theme, EinheitTakesTheConsolesTokens) {
  // :root and [data-theme="light"] in einheit-ui's console.css.
  const auto dark = EinheitDarkTheme();
  EXPECT_EQ(dark.good, ftxui::Color::RGB(0x7F, 0xD6, 0xA8));
  EXPECT_EQ(dark.warn, ftxui::Color::RGB(0xE6, 0xC0, 0x7B));
  EXPECT_EQ(dark.bad, ftxui::Color::RGB(0xFF, 0x7A, 0x70));
  EXPECT_EQ(dark.info, ftxui::Color::RGB(0x7D, 0xB4, 0xFF));
  EXPECT_EQ(dark.dim, ftxui::Color::RGB(0x9A, 0x9D, 0xA3));
  const auto light = EinheitLightTheme();
  EXPECT_EQ(light.good, ftxui::Color::RGB(0x1A, 0x7F, 0x52));
  EXPECT_EQ(light.warn, ftxui::Color::RGB(0x8A, 0x5A, 0x00));
  EXPECT_EQ(light.bad, ftxui::Color::RGB(0xC9, 0x30, 0x2A));
  EXPECT_EQ(light.info, ftxui::Color::RGB(0x25, 0x63, 0xC9));
  EXPECT_EQ(light.dim, ftxui::Color::RGB(0x5A, 0x5A, 0x57));
  // Ink on paper: no hue for the logo, the prompt glyph or emphasis.
  for (const auto &t : {dark, light, EinheitAnsiTheme()}) {
    EXPECT_EQ(t.accent, ftxui::Color::Default);
    EXPECT_EQ(t.emphasis, ftxui::Color::Default);
  }
}

TEST(Theme, EinheitAnsiIsPlainIndicesTheTerminalPaints) {
  const auto t = EinheitAnsiTheme();
  EXPECT_EQ(FgAnsi(t.good), "\x1b[32m");
  EXPECT_EQ(FgAnsi(t.warn), "\x1b[33m");
  EXPECT_EQ(FgAnsi(t.bad), "\x1b[31m");
  EXPECT_EQ(FgAnsi(t.info), "\x1b[34m");
  EXPECT_EQ(FgAnsi(t.prompt_user), "\x1b[35m");
  EXPECT_EQ(FgAnsi(t.prompt_host), "\x1b[36m");
  EXPECT_EQ(FgAnsi(t.dim), "\x1b[90m");
  // The terminal's own foreground.
  EXPECT_EQ(FgAnsi(t.accent), "\x1b[39m");
  // At 256 colours ForDepth leaves it alone: colour 8 is the muted
  // grey of the terminal that chose this theme.
  EXPECT_EQ(ForDepth(t, ColorDepth::Ansi256).dim, ftxui::Color::GrayDark);
}

TEST(Theme, PickEinheitThemeSuitsTheTerminal) {
  TerminalCaps rgb;
  rgb.colors = ColorDepth::TrueColor;
  TerminalCaps cube;
  cube.colors = ColorDepth::Ansi256;
  TerminalCaps sixteen;
  sixteen.colors = ColorDepth::Ansi16;

  EXPECT_EQ(PickEinheitTheme(rgb, false).good, EinheitDarkTheme().good);
  EXPECT_EQ(PickEinheitTheme(cube, false).good, EinheitDarkTheme().good);
  EXPECT_EQ(PickEinheitTheme(rgb, true).good, EinheitLightTheme().good);
  // The console's own terminal: indices, whatever the depth or
  // background.
  for (const auto &caps : {rgb, cube, sixteen}) {
    for (const bool light : {false, true}) {
      const auto t = PickEinheitTheme(caps, light, true);
      EXPECT_EQ(t.good, ftxui::Color::Green);
      EXPECT_EQ(t.dim, ftxui::Color::GrayDark);
    }
  }
  // Sixteen colours of the terminal's own: indices, and no palette
  // grey for text.
  const auto own = PickEinheitTheme(sixteen, false);
  EXPECT_EQ(own.good, ftxui::Color::Green);
  EXPECT_EQ(own.dim, ftxui::Color::Default);
  EXPECT_EQ(own.border, ftxui::Color::Default);
  EXPECT_EQ(own.prompt_at, ftxui::Color::Default);
}

TEST(Theme, EinheitIsNamedAndListed) {
  for (const char *name : {"einheit", "EINHEIT", "einheit-dark"}) {
    const auto t = NamedTheme(name);
    ASSERT_TRUE(t.has_value()) << name;
    EXPECT_EQ(t->good, EinheitDarkTheme().good);
  }
  ASSERT_TRUE(NamedTheme("einheit-light").has_value());
  EXPECT_EQ(NamedTheme("einheit-light")->good, EinheitLightTheme().good);
  ASSERT_TRUE(NamedTheme("einheit-ansi").has_value());
  EXPECT_EQ(NamedTheme("einheit-ansi")->good, ftxui::Color::Green);
  // The others stay.
  ASSERT_TRUE(NamedTheme("psychotropic").has_value());
  EXPECT_EQ(NamedTheme("psychotropic")->good,
            DefaultDarkTrueColor().good);

  const auto list = NamedThemeList();
  EXPECT_TRUE(std::is_sorted(list.begin(), list.end()));
  for (const auto &name : list) {
    EXPECT_TRUE(NamedTheme(name).has_value()) << name;
  }
  for (const char *name : {"einheit", "einheit-light", "einheit-ansi",
                           "psychotropic"}) {
    EXPECT_NE(std::find(list.begin(), list.end(), name), list.end())
        << name;
  }
}

TEST(Theme, MissingFileReportsNotFound) {
  auto t = LoadTheme("/tmp/definitely-not-a-theme.yaml",
                     DefaultDarkAnsi());
  ASSERT_FALSE(t.has_value());
  EXPECT_EQ(t.error().code, ThemeError::NotFound);
}

}  // namespace einheit::cli::render
