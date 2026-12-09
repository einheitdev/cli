/// @file test_locked_policy.cc
/// @brief `--locked` refuses the shell's own commands that reach
/// outside the CLI, and nothing else.
// Copyright (c) 2026 Einheit Networks

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "einheit/cli/locked_policy.h"

namespace einheit::cli {
namespace {

TEST(LockedPolicy, RefusesWhatReachesTheHost) {
  EXPECT_TRUE(LockedRefusal("shell", {}).has_value());
  EXPECT_TRUE(LockedRefusal("alias", {"ll", "show", "rules"}).has_value());
  EXPECT_TRUE(LockedRefusal("alias", {"delete", "ll"}).has_value());
  for (const char* m : {"macro record", "macro run", "macro list",
                        "macro show", "macro delete", "macro end"}) {
    EXPECT_TRUE(LockedRefusal(m, {"../../etc/x"}).has_value()) << m;
  }
  EXPECT_TRUE(LockedRefusal("daemon start", {}).has_value());
  EXPECT_TRUE(LockedRefusal("daemon status", {}).has_value());
}

TEST(LockedPolicy, LeavesEverythingElseToTheCommandsOwnRole) {
  EXPECT_FALSE(LockedRefusal("alias", {}).has_value());
  for (const char* c : {"show status", "commit", "history", "theme use",
                        "statusbar", "help", "explain", "configure"}) {
    EXPECT_FALSE(LockedRefusal(c, {"x"}).has_value()) << c;
  }
}

// `$PAGER` is a program; the built-in pager and the pipes are not.
TEST(LockedPolicy, RefusesTheExternalPagerOnly) {
  const auto why = LockedRefusal("pager", {"external"});
  ASSERT_TRUE(why.has_value());
  EXPECT_NE(why->find("built-in pager"), std::string::npos) << *why;
  EXPECT_FALSE(LockedRefusal("pager", {}).has_value());
  EXPECT_FALSE(LockedRefusal("pager", {"builtin"}).has_value());
  EXPECT_FALSE(LockedRefusal("pager", {"off"}).has_value());
}

}  // namespace
}  // namespace einheit::cli
