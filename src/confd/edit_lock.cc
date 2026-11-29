/// @file edit_lock.cc
/// @brief Durable configure-mode edit lock implementation.
///
/// One `configure.lock` file next to the confd state, written with the
/// same `TAG value` line shape as the store so it is inspectable. The
/// uncontended acquire is a single O_CREAT|O_EXCL create, which is the
/// atomic step that makes two processes racing for configure mode
/// resolve to exactly one winner.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/confd/edit_lock.h"

#include <fcntl.h>
#include <signal.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace einheit::cli::confd {
namespace {

namespace fs = std::filesystem;

auto LockFile(const std::string &dir) -> fs::path {
  return fs::path(dir) / "configure.lock";
}

auto MakeError(LockError code, std::string message) -> Error<LockError> {
  return Error<LockError>{code, std::move(message)};
}

auto ParseI64(const std::string &s) -> std::optional<std::int64_t> {
  if (s.empty()) return std::nullopt;
  std::int64_t out = 0;
  for (const char c : s) {
    if (c < '0' || c > '9') return std::nullopt;
    out = out * 10 + static_cast<std::int64_t>(c - '0');
  }
  return out;
}

auto ParseU64(const std::string &s) -> std::optional<std::uint64_t> {
  if (s.empty()) return std::nullopt;
  std::uint64_t out = 0;
  for (const char c : s) {
    if (c < '0' || c > '9') return std::nullopt;
    out = out * 10 + static_cast<std::uint64_t>(c - '0');
  }
  return out;
}

auto Serialize(const EditLock &lock) -> std::string {
  // A holder / session / timestamp is a single token by construction
  // (user names and confd session ids never contain spaces), so the
  // line format needs no quoting.
  std::string out = std::format(
      "HOLDER {}\nSESSION {}\nPID {}\nAT {}\n",
      lock.holder.empty() ? "-" : lock.holder,
      lock.session_id.empty() ? "-" : lock.session_id, lock.pid,
      lock.acquired_at.empty() ? "-" : lock.acquired_at);
  // Client identity is written only when it was reported, so a lock
  // file from an embedded product stays exactly the four lines it
  // always was and `CLIENTPID 0` never has to mean two things.
  if (lock.client.pid > 0) {
    out += std::format("CLIENTPID {}\nCLIENTSTART {}\n", lock.client.pid,
                       lock.client.start_ticks);
  }
  if (!lock.client.host.empty()) {
    out += std::format("CLIENTHOST {}\n", lock.client.host);
  }
  if (!lock.editor.empty()) {
    out += std::format("EDITOR {}\n", lock.editor);
  }
  return out;
}

auto Deserialize(std::istream &in)
    -> std::expected<EditLock, Error<LockError>> {
  EditLock lock;
  bool saw_session = false;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty()) continue;
    std::istringstream iss(line);
    std::string tag;
    std::string value;
    iss >> tag >> value;
    if (tag == "HOLDER") {
      lock.holder = value == "-" ? std::string() : value;
    } else if (tag == "SESSION") {
      lock.session_id = value == "-" ? std::string() : value;
      saw_session = true;
    } else if (tag == "PID") {
      const auto pid = ParseI64(value);
      if (!pid) {
        return std::unexpected(
            MakeError(LockError::ParseFailed, "bad PID in lock file"));
      }
      lock.pid = *pid;
    } else if (tag == "AT") {
      lock.acquired_at = value == "-" ? std::string() : value;
    } else if (tag == "CLIENTPID") {
      const auto pid = ParseI64(value);
      if (!pid) {
        return std::unexpected(MakeError(LockError::ParseFailed,
                                         "bad CLIENTPID in lock file"));
      }
      lock.client.pid = *pid;
    } else if (tag == "CLIENTSTART") {
      const auto ticks = ParseU64(value);
      if (!ticks) {
        return std::unexpected(MakeError(LockError::ParseFailed,
                                         "bad CLIENTSTART in lock file"));
      }
      lock.client.start_ticks = *ticks;
    } else if (tag == "CLIENTHOST") {
      lock.client.host = value == "-" ? std::string() : value;
    } else if (tag == "EDITOR") {
      lock.editor = value == "-" ? std::string() : value;
    }
    // Unknown tags are ignored for forward-compatibility.
  }
  if (!saw_session) {
    return std::unexpected(
        MakeError(LockError::ParseFailed, "lock file has no SESSION"));
  }
  return lock;
}

// Replace the lock file's contents atomically (write temp + rename).
// Used when displacing a stale or force-stolen holder — the create
// race is already lost at that point, so exclusivity comes from the
// caller's decision, not from O_EXCL.
auto Overwrite(const fs::path &path, const EditLock &lock)
    -> std::expected<void, Error<LockError>> {
  const fs::path tmp = std::format(
      "{}.tmp.{}", path.string(),
      static_cast<std::int64_t>(::getpid()));
  {
    std::ofstream f(tmp, std::ios::trunc);
    if (!f.is_open()) {
      return std::unexpected(MakeError(LockError::WriteFailed,
                                       "cannot open temp lock file"));
    }
    f << Serialize(lock);
    f.flush();
    if (!f) {
      return std::unexpected(MakeError(LockError::WriteFailed,
                                       "write to temp lock failed"));
    }
  }
  std::error_code ec;
  fs::rename(tmp, path, ec);
  if (ec) {
    fs::remove(tmp, ec);
    return std::unexpected(MakeError(
        LockError::WriteFailed,
        std::format("lock rename failed: {}", ec.message())));
  }
  return {};
}

// Kept short on purpose: the CLI gives an error message one line and
// truncates the rest, and pid / acquisition time are already available
// from `show status`. The holder and the session are what the operator
// needs to see here.
// Only kAlive and kUnknown ever reach a refusal — a kGone holder is
// reclaimed rather than refused — and the difference is exactly what
// the operator deciding whether to force needs to know.
auto HeldMessage(const EditLock &lock, HolderLiveness liveness)
    -> std::string {
  return std::format(
      "configure mode is held by {} (session {}, {})",
      lock.holder.empty() ? "another session" : lock.holder,
      lock.session_id,
      liveness == HolderLiveness::kAlive
          ? "their session is still running"
          : "whether their session is still running cannot be told "
            "from here");
}

// The state letter from /proc/<pid>/stat (R, S, Z, ...), or 0.
auto ProcessStateLetter(std::int64_t pid) -> char {
  std::ifstream f(std::format("/proc/{}/stat", pid));
  std::string line;
  if (!f.is_open() || !std::getline(f, line)) return 0;
  // The name in field 2 may contain ')', so split at the LAST one.
  const auto close = line.rfind(')');
  if (close == std::string::npos || close + 2 >= line.size()) return 0;
  return line[close + 2];
}

// Does a pid exist at all, without regard to who owns it?
//
// A zombie does not count. kill(pid, 0) succeeds on one, so a holder
// that was killed but not yet reaped read as alive -- forever, in a
// container whose pid 1 never reaps (`tail -f /dev/null`, which is what
// a GitHub job container runs). A zombie holds no session and no
// candidate; the lock it names is free.
auto PidExists(std::int64_t pid) -> bool {
  if (pid <= 0) return false;
  if (pid == static_cast<std::int64_t>(::getpid())) return true;
  if (::kill(static_cast<pid_t>(pid), 0) != 0 && errno != EPERM) {
    return false;
  }
  // EPERM means the process exists but belongs to another user.
  const char state = ProcessStateLetter(pid);
  return state != 'Z' && state != 'X';
}

}  // namespace

auto HolderLivenessWord(HolderLiveness l) -> std::string {
  switch (l) {
    case HolderLiveness::kAlive:
      return "alive";
    case HolderLiveness::kGone:
      return "gone";
    case HolderLiveness::kUnknown:
      break;
  }
  return "cannot tell";
}

auto LocalHostId() -> std::string {
  // machine-id first: it is stable across reboots and identifies the
  // box rather than whatever the operator most recently renamed it to.
  for (const char *path : {"/etc/machine-id", "/var/lib/dbus/machine-id"}) {
    std::ifstream f(path);
    if (!f.is_open()) continue;
    std::string id;
    if (std::getline(f, id) && !id.empty()) return id;
  }
  std::vector<char> buf(256, '\0');
  if (::gethostname(buf.data(), buf.size() - 1) == 0 && buf[0] != '\0') {
    return std::string(buf.data());
  }
  return {};
}

auto ProcessStartTicks(std::int64_t pid) -> std::optional<std::uint64_t> {
  if (pid <= 0) return std::nullopt;
  std::ifstream f(std::format("/proc/{}/stat", pid));
  if (!f.is_open()) return std::nullopt;
  std::string line;
  if (!std::getline(f, line)) return std::nullopt;
  // Field 2 is the executable name in parentheses and may itself
  // contain spaces and parentheses, so the only safe split point is
  // the LAST ')': everything after it is space-separated and fixed.
  const auto close = line.rfind(')');
  if (close == std::string::npos) return std::nullopt;
  std::istringstream rest(line.substr(close + 1));
  // Field 3 (state) is the first token after ')', so starttime —
  // field 22 — is the 20th token from here.
  std::string tok;
  for (int i = 0; i < 20; ++i) {
    if (!(rest >> tok)) return std::nullopt;
  }
  return ParseU64(tok);
}

auto SelfClientIdentity() -> ClientIdentity {
  ClientIdentity me;
  me.pid = static_cast<std::int64_t>(::getpid());
  me.start_ticks = ProcessStartTicks(me.pid).value_or(0);
  me.host = LocalHostId();
  return me;
}

auto EditLockHolderLiveness(const EditLock &lock) -> HolderLiveness {
  // A client that reported itself is the process the operator is
  // actually sitting at, and is the only one worth probing on a
  // daemon-hosted confd — where `lock.pid` is the daemon's own and is
  // therefore alive whenever anybody can read this file at all.
  if (lock.client.pid > 0) {
    const auto here = LocalHostId();
    if (!lock.client.host.empty() && !here.empty() &&
        lock.client.host != here) {
      // Another machine's pid is not a pid we can ask about.
      return HolderLiveness::kUnknown;
    }
    if (!PidExists(lock.client.pid)) return HolderLiveness::kGone;
    if (lock.client.start_ticks != 0) {
      const auto now = ProcessStartTicks(lock.client.pid);
      // A live pid with a different start time is a DIFFERENT process
      // wearing a recycled number. Without this check a dead holder
      // reads as alive for the rest of the box's uptime.
      if (now && *now != lock.client.start_ticks) {
        return HolderLiveness::kGone;
      }
      if (!now) return HolderLiveness::kUnknown;
    }
    return HolderLiveness::kAlive;
  }
  // No client identity: fall back to the host-process rule. Exact for
  // an embedded Runtime, and the best available answer for a lock
  // written before clients reported themselves.
  if (lock.pid <= 0) return HolderLiveness::kUnknown;
  return PidExists(lock.pid) ? HolderLiveness::kAlive
                             : HolderLiveness::kGone;
}

auto EditLockHolderAlive(const EditLock &lock) -> bool {
  return EditLockHolderLiveness(lock) != HolderLiveness::kGone;
}

auto ReadEditLock(const std::string &dir)
    -> std::expected<std::optional<EditLock>, Error<LockError>> {
  const auto path = LockFile(dir);
  std::error_code ec;
  if (!fs::exists(path, ec)) return std::nullopt;
  std::ifstream f(path);
  if (!f.is_open()) {
    return std::unexpected(MakeError(
        LockError::ReadFailed,
        std::format("cannot open lock file: {}", path.string())));
  }
  auto lock = Deserialize(f);
  if (!lock) return std::unexpected(lock.error());
  return *lock;
}

auto AcquireEditLock(const std::string &dir, const EditLock &want,
                     bool force)
    -> std::expected<AcquireOutcome, Error<LockError>> {
  std::error_code ec;
  fs::create_directories(dir, ec);
  if (ec) {
    return std::unexpected(MakeError(
        LockError::WriteFailed,
        std::format("cannot create state dir: {}", ec.message())));
  }

  const auto path = LockFile(dir);
  AcquireOutcome out;

  // Uncontended path: whoever wins this create owns configure mode.
  const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
  if (fd >= 0) {
    const auto body = Serialize(want);
    const auto written =
        ::write(fd, body.data(), static_cast<std::size_t>(body.size()));
    ::close(fd);
    if (written != static_cast<ssize_t>(body.size())) {
      fs::remove(path, ec);
      return std::unexpected(
          MakeError(LockError::WriteFailed, "short write to lock file"));
    }
    return out;
  }
  if (errno != EEXIST) {
    return std::unexpected(MakeError(
        LockError::WriteFailed,
        std::format("cannot create lock file: {}", path.string())));
  }

  // Contended: decide whether the existing holder may be displaced. A
  // lock file we cannot parse is treated as stale rather than as a
  // permanent lockout — it is a cache of who is editing, not a
  // security boundary.
  auto existing = ReadEditLock(dir);
  if (!existing || !existing->has_value()) {
    if (auto w = Overwrite(path, want); !w) {
      return std::unexpected(w.error());
    }
    return out;
  }
  const EditLock &held = **existing;

  if (held.session_id == want.session_id) {
    // Our own session refreshing itself.
    if (auto w = Overwrite(path, want); !w) {
      return std::unexpected(w.error());
    }
    return out;
  }
  const auto liveness = EditLockHolderLiveness(held);
  out.displaced_liveness = liveness;
  const bool alive = liveness != HolderLiveness::kGone;
  if (alive && !force) {
    return std::unexpected(
        MakeError(LockError::Held, HeldMessage(held, liveness)));
  }
  if (alive) {
    out.stolen_from = held;
  } else {
    out.reclaimed_from = held;
  }
  if (auto w = Overwrite(path, want); !w) {
    return std::unexpected(w.error());
  }
  return out;
}

auto SetEditLockEditor(const std::string &dir,
                       const std::string &session_id,
                       const std::string &editor)
    -> std::expected<void, Error<LockError>> {
  auto held = ReadEditLock(dir);
  if (!held) return std::unexpected(held.error());
  if (!held->has_value()) return {};
  EditLock lock = **held;
  if (lock.session_id != session_id) return {};
  lock.editor = editor;
  return Overwrite(LockFile(dir), lock);
}

auto ReleaseEditLock(const std::string &dir,
                     const std::string &session_id) -> void {
  auto held = ReadEditLock(dir);
  if (!held || !held->has_value()) return;
  if ((*held)->session_id != session_id) return;
  std::error_code ec;
  fs::remove(LockFile(dir), ec);
}

}  // namespace einheit::cli::confd
