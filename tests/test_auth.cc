/// @file test_auth.cc
/// @brief Auth resolution: what the caller may claim about themselves.
///
/// These assertions hold whether the suite runs as root or not. The
/// role the system grants differs; the property under test is that
/// nothing the caller controls can raise it.

#include <gtest/gtest.h>

#include <unistd.h>

#include <cstdlib>
#include <string>

#include "einheit/cli/auth.h"

namespace einheit::cli::auth {
namespace {

auto Rank(RoleGate r) -> int {
  switch (r) {
    case RoleGate::AdminOnly:       return 2;
    case RoleGate::OperatorOrAdmin: return 1;
    default:                        return 0;
  }
}

/// RAII for one environment variable, so a failing assertion cannot
/// leave EINHEIT_ROLE set for every test that runs after it.
class ScopedEnv {
 public:
  ScopedEnv(const char* key, const char* value) : key_(key) {
    if (const char* old = ::getenv(key)) {
      had_ = true;
      old_ = old;
    }
    ::setenv(key, value, 1);
  }
  ~ScopedEnv() {
    if (had_) {
      ::setenv(key_.c_str(), old_.c_str(), 1);
    } else {
      ::unsetenv(key_.c_str());
    }
  }
  ScopedEnv(const ScopedEnv&) = delete;
  auto operator=(const ScopedEnv&) -> ScopedEnv& = delete;

 private:
  std::string key_;
  std::string old_;
  bool had_ = false;
};

auto Baseline() -> RoleGate {
  ::unsetenv("EINHEIT_ROLE");
  auto id = ResolveLocal();
  EXPECT_TRUE(id.has_value());
  return id ? id->role : RoleGate::AnyAuthenticated;
}

// The defect this file exists for. EINHEIT_ROLE=admin used to make
// the caller an admin -- an environment variable, under the control
// of the person it was gating, answering the question of whether
// they were allowed.
TEST(AuthTest, EnvironmentCannotRaiseTheRole) {
  const RoleGate baseline = Baseline();
  for (const char* claim : {"admin", "operator"}) {
    ScopedEnv env("EINHEIT_ROLE", claim);
    auto id = ResolveLocal();
    ASSERT_TRUE(id.has_value());
    EXPECT_LE(Rank(id->role), Rank(baseline))
        << "EINHEIT_ROLE=" << claim << " raised the role";
  }
}

TEST(AuthTest, EnvironmentMayStillLowerTheRole) {
  // Kept deliberately: dropping to read-only for a session is
  // useful, and it is safe precisely because it is a restriction.
  const RoleGate baseline = Baseline();
  if (Rank(baseline) == 0) {
    GTEST_SKIP() << "already at the lowest role; nothing to lower";
  }
  ScopedEnv env("EINHEIT_ROLE", "none");
  auto id = ResolveLocal();
  ASSERT_TRUE(id.has_value());
  EXPECT_LT(Rank(id->role), Rank(baseline));
}

TEST(AuthTest, GarbageInTheRoleVariableIsNotAPromotion) {
  const RoleGate baseline = Baseline();
  ScopedEnv env("EINHEIT_ROLE", "root");
  auto id = ResolveLocal();
  ASSERT_TRUE(id.has_value());
  EXPECT_LE(Rank(id->role), Rank(baseline));
}

// An audit trail that records a name the caller chose is not
// evidence of who did something.
TEST(AuthTest, ANonRootCallerCannotRenameThemselves) {
  if (::geteuid() == 0) {
    GTEST_SKIP() << "root may set EINHEIT_USER; that is the point";
  }
  ::unsetenv("EINHEIT_ROLE");
  auto before = ResolveLocal();
  ASSERT_TRUE(before.has_value());
  ScopedEnv env("EINHEIT_USER", "somebody-else");
  auto after = ResolveLocal();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->user, before->user);
  EXPECT_NE(after->user, "somebody-else");
}

}  // namespace
}  // namespace einheit::cli::auth
