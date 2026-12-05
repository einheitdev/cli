/// @file test_terminal_caps.cc
/// @brief Tests for ApplyOverrides; detection itself is environment-
/// sensitive and covered separately.
// Copyright (c) 2026 Einheit Networks

#include <cstdlib>
#include <optional>
#include <string>

#include <gtest/gtest.h>

#include "einheit/cli/render/terminal_caps.h"

namespace einheit::cli::render {

TEST(TerminalCaps, ForceColorNever) {
  TerminalCaps base;
  base.colors = ColorDepth::TrueColor;
  CapOverrides ov;
  ov.color = 0;
  auto out = ApplyOverrides(base, ov);
  EXPECT_EQ(out.colors, ColorDepth::None);
  EXPECT_TRUE(out.force_plain);
}

TEST(TerminalCaps, ForceColorAlways) {
  TerminalCaps base;
  base.colors = ColorDepth::None;
  base.force_plain = true;
  CapOverrides ov;
  ov.color = 1;
  auto out = ApplyOverrides(base, ov);
  EXPECT_FALSE(out.force_plain);
  EXPECT_NE(out.colors, ColorDepth::None);
}

TEST(TerminalCaps, OverrideWidth) {
  TerminalCaps base;
  base.width = 80;
  CapOverrides ov;
  ov.width = 120;
  auto out = ApplyOverrides(base, ov);
  EXPECT_EQ(out.width, 120);
}

TEST(TerminalCaps, ForceAscii) {
  TerminalCaps base;
  base.unicode = true;
  CapOverrides ov;
  ov.force_ascii = true;
  auto out = ApplyOverrides(base, ov);
  EXPECT_FALSE(out.unicode);
}

// -- width resolution --------------------------------------------------
//
// With no window size (a pipe, a redirect, `docker exec` without -t)
// the width used to stay at 80 even with COLUMNS=120 set, so every
// scripted `show` clipped values and apologised for it.

TEST(ResolveWidth, TtyWidthWins) {
  EXPECT_EQ(ResolveWidth(132, true, "200"), 132);
  EXPECT_EQ(ResolveWidth(132, false, "200"), 132);
}

TEST(ResolveWidth, TtyWithoutColumnsIsUnchanged) {
  EXPECT_EQ(ResolveWidth(100, true, nullptr), 100);
  // A terminal that will not report its size keeps the 80 guess.
  EXPECT_EQ(ResolveWidth(0, true, nullptr), 80);
}

TEST(ResolveWidth, ColumnsUsedWhenNoTtyWidth) {
  EXPECT_EQ(ResolveWidth(0, false, "120"), 120);
  EXPECT_EQ(ResolveWidth(0, true, "120"), 120);
  EXPECT_EQ(ResolveWidth(0, false, "65535"), 65535);
}

TEST(ResolveWidth, InvalidColumnsIgnored) {
  for (const char *bad : {"", "0", "-5", "abc", "120abc", " 120",
                          "12.5", "+120", "65536", "99999999999"}) {
    EXPECT_EQ(ResolveWidth(0, false, bad), 0) << "COLUMNS=" << bad;
    EXPECT_EQ(ResolveWidth(0, true, bad), 80) << "COLUMNS=" << bad;
  }
}

TEST(ResolveWidth, NonTtyWithoutColumnsIsUnbounded) {
  EXPECT_EQ(ResolveWidth(0, false, nullptr), 0);
}

// Restores an environment variable when the test ends.
class ScopedEnv {
 public:
  ScopedEnv(const char *name, const char *value) : name_(name) {
    if (const char *old = std::getenv(name)) old_ = old;
    if (value != nullptr) {
      ::setenv(name, value, 1);
    } else {
      ::unsetenv(name);
    }
  }
  ~ScopedEnv() {
    if (old_) {
      ::setenv(name_.c_str(), old_->c_str(), 1);
    } else {
      ::unsetenv(name_.c_str());
    }
  }
  ScopedEnv(const ScopedEnv &) = delete;
  auto operator=(const ScopedEnv &) -> ScopedEnv & = delete;

 private:
  std::string name_;
  std::optional<std::string> old_;
};

// DetectTerminal() itself, on whatever stdout ctest gave us. Only
// meaningful when that is not a terminal, which under ctest it is not.
TEST(DetectTerminal, PipedStdoutTakesColumns) {
  ScopedEnv columns("COLUMNS", "120");
  const auto caps = DetectTerminal();
  if (caps.is_tty) GTEST_SKIP() << "stdout is a terminal";
  EXPECT_EQ(caps.width, 120);
  EXPECT_FALSE(caps.unbounded_width);
}

TEST(DetectTerminal, PipedStdoutWithoutColumnsIsUnbounded) {
  ScopedEnv columns("COLUMNS", nullptr);
  const auto caps = DetectTerminal();
  if (caps.is_tty) GTEST_SKIP() << "stdout is a terminal";
  EXPECT_TRUE(caps.unbounded_width);
  // Code that wraps prose to `width` still gets a sane number.
  EXPECT_EQ(caps.width, 80);
}

TEST(DetectTerminal, PipedStdoutIgnoresInvalidColumns) {
  ScopedEnv columns("COLUMNS", "wide");
  const auto caps = DetectTerminal();
  if (caps.is_tty) GTEST_SKIP() << "stdout is a terminal";
  EXPECT_TRUE(caps.unbounded_width);
  EXPECT_EQ(caps.width, 80);
}

TEST(DetectTerminal, ExplicitWidthBeatsEverything) {
  ScopedEnv columns("COLUMNS", "120");
  CapOverrides ov;
  ov.width = 44;
  EXPECT_EQ(ApplyOverrides(DetectTerminal(), ov).width, 44);
  TerminalCaps unbounded;
  unbounded.unbounded_width = true;
  const auto out = ApplyOverrides(unbounded, ov);
  EXPECT_EQ(out.width, 44);
  EXPECT_FALSE(out.unbounded_width);
}

TEST(TerminalCaps, NoWidthOverrideKeepsUnbounded) {
  TerminalCaps base;
  base.unbounded_width = true;
  EXPECT_TRUE(ApplyOverrides(base, CapOverrides{}).unbounded_width);
}

}  // namespace einheit::cli::render
