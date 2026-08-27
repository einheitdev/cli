/// @file auth.cc
/// @brief Client-side auth resolution (local UID -> einheit user).
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/auth.h"

#include <grp.h>
#include <pwd.h>
#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace einheit::cli::auth {

namespace {

/// Groups that carry a role. Membership is the claim; the socket
/// mode on the daemon side is what enforces it.
constexpr const char* kAdminGroup = "f-admin";
constexpr const char* kOperatorGroup = "f-operator";

auto InGroup(const char* name) -> bool {
  std::vector<char> buf(4096);
  struct group grp{};
  struct group* found = nullptr;
  if (getgrnam_r(name, &grp, buf.data(), buf.size(), &found) != 0 ||
      found == nullptr) {
    return false;
  }
  const gid_t want = found->gr_gid;
  if (::getgid() == want || ::getegid() == want) return true;

  int n = ::getgroups(0, nullptr);
  if (n <= 0) return false;
  std::vector<gid_t> gids(static_cast<size_t>(n));
  n = ::getgroups(n, gids.data());
  if (n < 0) return false;
  gids.resize(static_cast<size_t>(n));
  return std::find(gids.begin(), gids.end(), want) != gids.end();
}

/// The role this caller actually holds, from the OS.
///
/// Was `getenv("EINHEIT_ROLE")`, which meant `EINHEIT_ROLE=admin`
/// made you an admin. That is not a check; it is a question the
/// caller answers about themselves.
auto RoleFromSystem() -> RoleGate {
  if (::geteuid() == 0) return RoleGate::AdminOnly;
  if (InGroup(kAdminGroup)) return RoleGate::AdminOnly;
  if (InGroup(kOperatorGroup)) return RoleGate::OperatorOrAdmin;
  return RoleGate::AnyAuthenticated;
}

auto RoleRank(RoleGate r) -> int {
  switch (r) {
    case RoleGate::AdminOnly:       return 2;
    case RoleGate::OperatorOrAdmin: return 1;
    case RoleGate::AnyAuthenticated:
    default:                        return 0;
  }
}

/// Apply EINHEIT_ROLE, which may only ever LOWER the role.
///
/// Kept because dropping privileges for a session is genuinely
/// useful -- running a script as read-only when you happen to be
/// admin. Raising is refused: an environment variable is under the
/// caller's control, so it can express restraint and never
/// authority.
auto ApplyRoleDowngrade(RoleGate held) -> RoleGate {
  const char* v = std::getenv("EINHEIT_ROLE");
  if (!v || !*v) return held;
  std::string_view s{v};
  RoleGate asked = RoleGate::AnyAuthenticated;
  if (s == "admin") {
    asked = RoleGate::AdminOnly;
  } else if (s == "operator") {
    asked = RoleGate::OperatorOrAdmin;
  }
  return RoleRank(asked) < RoleRank(held) ? asked : held;
}

}  // namespace

auto ResolveLocal()
    -> std::expected<CallerIdentity, Error<AuthError>> {
  CallerIdentity id;
  const uid_t uid = ::getuid();
  struct passwd* pw = ::getpwuid(uid);
  if (!pw) {
    return std::unexpected(Error<AuthError>{
        AuthError::UnknownUser, "getpwuid failed"});
  }
  id.user = pw->pw_name;

  // EINHEIT_USER lets a trusted launcher (einheit-shell-launcher)
  // preserve the operator's identity after dropping privileges to a
  // sandbox uid; without it every request would be stamped with the
  // sandbox uid and the audit chain would lose the real caller.
  //
  // Honoured only for root. It used to be honoured for anyone, which
  // let any user write any name into the audit trail -- and an audit
  // trail recording a name the caller chose is not evidence of who
  // did something, it is a record of what they wished to be called.
  if (const char* forced = std::getenv("EINHEIT_USER");
      forced && *forced) {
    if (::geteuid() == 0) {
      id.user = forced;
    }
  }

  id.role = ApplyRoleDowngrade(RoleFromSystem());
  id.transport = ::isatty(STDIN_FILENO) ? "tty" : "pipe";
  return id;
}

}  // namespace einheit::cli::auth
