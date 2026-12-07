/// @file test_theme.cc
/// @brief Theme palette + YAML loading tests.
// Copyright (c) 2026 Einheit Networks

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

TEST(Theme, MissingFileReportsNotFound) {
  auto t = LoadTheme("/tmp/definitely-not-a-theme.yaml",
                     DefaultDarkAnsi());
  ASSERT_FALSE(t.has_value());
  EXPECT_EQ(t.error().code, ThemeError::NotFound);
}

}  // namespace einheit::cli::render
