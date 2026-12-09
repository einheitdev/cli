/// @file test_hint_style.cc
/// @brief The colour of the completion hint, as a function of what
/// the terminal can show.
// Copyright (c) 2026 Einheit Networks

#include <gtest/gtest.h>

#include "einheit/cli/line_reader.h"
#include "einheit/cli/render/terminal_caps.h"
#include "einheit/cli/render/theme.h"

namespace einheit::cli {

using render::ColorDepth;

// The bug: the hint was ANSI colour 8 for every terminal, and colour
// 8 is the background of Solarized dark. What must hold is that no
// depth gets one of the sixteen palette colours, whose look is the
// terminal theme's to decide.
TEST(HintStyle, NeverOneOfTheSixteenPaletteColours) {
  for (const auto depth : {ColorDepth::None, ColorDepth::Ansi16,
                           ColorDepth::Ansi256, ColorDepth::TrueColor}) {
    const auto style = HintStyleFor(depth);
    if (style.xterm) {
      EXPECT_GE(*style.xterm, 16) << static_cast<int>(depth);
    }
  }
}

TEST(HintStyle, AFixedMidGreyWhereThereAre256Colours) {
  const HintStyle grey{.xterm = render::kMutedXterm, .underline = false};
  EXPECT_EQ(HintStyleFor(ColorDepth::Ansi256), grey);
  EXPECT_EQ(HintStyleFor(ColorDepth::TrueColor), grey);
  // In the grey ramp, and near its middle: far from black and from
  // white alike.
  EXPECT_GE(render::kMutedXterm, 240);
  EXPECT_LE(render::kMutedXterm, 247);
}

TEST(HintStyle, TheTerminalsOwnForegroundUnderlinedAtSixteen) {
  const auto style = HintStyleFor(ColorDepth::Ansi16);
  EXPECT_FALSE(style.xterm.has_value());
  // Without the underline the hint would read as typed text.
  EXPECT_TRUE(style.underline);
}

TEST(HintStyle, InTheThemesDimWhereThereAre256Colours) {
  // The console's terminal: colour 8, which it paints its muted grey.
  EXPECT_EQ(HintStyleFor(ColorDepth::Ansi256, render::EinheitAnsiTheme()),
            (HintStyle{.xterm = 8, .underline = false}));
  // RGB: the nearest index.
  const auto dark = render::EinheitDarkTheme();
  EXPECT_EQ(HintStyleFor(ColorDepth::TrueColor, dark).xterm,
            render::XtermIndex(dark.dim));
  // A dim that is the foreground keeps the fixed grey.
  auto plain = dark;
  plain.dim = ftxui::Color::Default;
  EXPECT_EQ(HintStyleFor(ColorDepth::Ansi256, plain),
            HintStyleFor(ColorDepth::Ansi256));
  // Below 256 colours the theme does not matter.
  EXPECT_EQ(HintStyleFor(ColorDepth::Ansi16, dark),
            HintStyleFor(ColorDepth::Ansi16));
}

TEST(HintStyle, PlainWithoutColour) {
  EXPECT_EQ(HintStyleFor(ColorDepth::None), HintStyle{});
}

}  // namespace einheit::cli
