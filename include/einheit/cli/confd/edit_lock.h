/// @file edit_lock.h
/// @brief Durable configure-mode edit lock.
///
/// MANAGEMENT_PLANE.md requires that a second editor be refused
/// rather than allowed to clobber the candidate. An in-process flag
/// is not enough: a product like s5 embeds its confd Runtime in the
/// CLI binary, so two logged-in operators are two processes with two
/// Runtimes. The lock therefore lives in a file under the state
/// directory, where every process that shares the durable store can
/// see it.
///
/// "The lock dies with the session" is implemented as pid liveness:
/// a lock whose owning process is gone is stale and the next
/// `configure` reclaims it silently. A live holder can only be
/// displaced by an explicit `configure force` (admin).
///
/// WHOSE pid, though, is the whole question, and it has two answers
/// (docs/EDIT_LOCK.md, finding 1). A product that embeds the Runtime
/// in its CLI binary writes the OPERATOR's login process, and there
/// pid liveness is exact: the SSH connection drops, the process dies,
/// the lock is stale. A product with a standalone confd daemon writes
/// the DAEMON's pid, which is alive by definition whenever anybody can
/// read the lock — so the stale rule could never fire on the one
/// deployment where a client dying is the common failure. The client
/// therefore reports its own identity when it has one, and liveness is
/// asked of THAT process: pid plus process start time, because a pid
/// alone is recycled and a recycled pid makes a dead holder read as
/// live for the rest of the box's uptime.
// Copyright (c) 2026 Einheit Networks

#ifndef INCLUDE_EINHEIT_CLI_CONFD_EDIT_LOCK_H_
#define INCLUDE_EINHEIT_CLI_CONFD_EDIT_LOCK_H_

#include <cstdint>
#include <expected>
#include <optional>
#include <string>

#include "einheit/cli/error.h"

namespace einheit::cli::confd {

/// The process on the far end of a configure session — the operator's
/// own CLI, as opposed to whatever process is hosting the Runtime.
/// Empty/zero fields mean "not reported", which is what a client too
/// old to send it looks like.
struct ClientIdentity {
  /// Client process id on `host`; 0 when not reported.
  std::int64_t pid = 0;
  /// Client process start time in kernel ticks since boot. Guards
  /// against pid reuse: a pid that matches with a different start time
  /// is a DIFFERENT process, and treating it as the holder is how a
  /// dead session stays "live" forever.
  std::uint64_t start_ticks = 0;
  /// Machine identity of the client, so a pid is only ever probed when
  /// it is a pid on this box. Empty when not reported.
  std::string host;
};

/// Who currently holds configure mode.
struct EditLock {
  /// User who opened the configure session.
  std::string holder;
  /// Runtime-issued session id (unique across processes).
  std::string session_id;
  /// Process that owns the session; 0 when unknown. For an embedded
  /// Runtime this is the operator's CLI; for a daemon it is the daemon.
  std::int64_t pid = 0;
  /// RFC 3339 timestamp of acquisition.
  std::string acquired_at;
  /// The operator's own process, when the client reported it.
  ClientIdentity client;
  /// Editor command running against this candidate right now, empty
  /// when none. Recorded so `show status` can say why a lock has been
  /// silent for twenty minutes instead of leaving it to be guessed.
  std::string editor;
};

/// How sure we are that the holder is still there.
enum class HolderLiveness {
  /// The holder's process answered a liveness probe.
  kAlive,
  /// The holder's process is gone (or its pid was reused).
  kGone,
  /// Not probeable: a remote client, or a lock with no identity we
  /// can ask about. Refused like kAlive, reported unlike it.
  kUnknown,
};

/// Human word for a liveness verdict — one place, so the CLI, the
/// audit record and the tests cannot spell it three ways.
/// @param l Verdict.
/// @returns "alive", "gone" or "cannot tell".
auto HolderLivenessWord(HolderLiveness l) -> std::string;

/// Why an edit-lock operation failed.
enum class LockError {
  /// Another live session holds configure mode.
  Held,
  /// Could not write the lock file.
  WriteFailed,
  /// Could not read an existing lock file.
  ReadFailed,
  /// Lock file was present but malformed.
  ParseFailed,
};

/// What acquiring the lock displaced, if anything.
struct AcquireOutcome {
  /// Live holder displaced by `force`.
  std::optional<EditLock> stolen_from;
  /// Holder whose process had died, whose stale lock was reclaimed.
  std::optional<EditLock> reclaimed_from;
  /// Verdict on the displaced holder, so a caller can say whether it
  /// took the lock from a person or from a corpse.
  HolderLiveness displaced_liveness = HolderLiveness::kUnknown;
};

/// This box's identity, for `ClientIdentity::host`. `/etc/machine-id`
/// when readable, else the hostname, else empty.
/// @returns A stable-per-boot machine identifier.
auto LocalHostId() -> std::string;

/// Start time of `pid` in kernel ticks since boot, read from
/// `/proc/<pid>/stat` field 22.
/// @param pid Process to inspect.
/// @returns Start ticks, or nullopt when the process is gone or
///   /proc is unreadable.
auto ProcessStartTicks(std::int64_t pid) -> std::optional<std::uint64_t>;

/// The calling process's own identity, for a client to put on its
/// `configure` request.
/// @returns pid, start ticks and host of this process.
auto SelfClientIdentity() -> ClientIdentity;

/// How sure we are that `lock`'s holder is still there.
///
/// Prefers the client identity when the lock carries one and the
/// client is on this box; falls back to the host-process pid rule
/// otherwise, which is exact for an embedded Runtime and is the best
/// available answer for a lock written before clients reported
/// themselves.
/// @param lock Lock to test.
/// @returns kAlive, kGone or kUnknown.
auto EditLockHolderLiveness(const EditLock &lock) -> HolderLiveness;

/// True when the holder must not be displaced without `force`. Both
/// kAlive and kUnknown answer true: refusing is the safe answer when
/// we cannot tell.
/// @param lock Lock to test.
/// @returns Whether the holder counts as still around.
auto EditLockHolderAlive(const EditLock &lock) -> bool;

/// Read the current lock. A missing file is NOT an error — it returns
/// nullopt, meaning configure mode is free.
/// @param dir State directory.
/// @returns The lock, nullopt when free, or a LockError.
auto ReadEditLock(const std::string &dir)
    -> std::expected<std::optional<EditLock>, Error<LockError>>;

/// Take configure mode for `want`. Fails with LockError::Held when a
/// live holder has it and `force` is false; a stale lock (dead pid) is
/// reclaimed without force. Re-acquiring one's own session id is a
/// no-op refresh.
/// @param dir State directory.
/// @param want Identity to record as the new holder.
/// @param force Displace a live holder (`configure force`).
/// @returns What the acquisition displaced, or a LockError.
auto AcquireEditLock(const std::string &dir, const EditLock &want,
                     bool force)
    -> std::expected<AcquireOutcome, Error<LockError>>;

/// Record (or clear, with an empty name) the editor now running
/// against the candidate. A no-op when the lock is free or held by
/// another session.
///
/// This is what stops "held and silent for twenty minutes" from being
/// a thing anyone has to guess about: an external editor session sends
/// nothing while the operator types, and the lock is the only place
/// that can say the silence is expected.
/// @param dir State directory.
/// @param session_id Session whose lock to annotate.
/// @param editor Editor command, or empty to clear.
/// @returns void, or a LockError.
auto SetEditLockEditor(const std::string &dir,
                       const std::string &session_id,
                       const std::string &editor)
    -> std::expected<void, Error<LockError>>;

/// Drop the lock if `session_id` still holds it. A no-op when the lock
/// is free or held by someone else (a session that was force-stolen
/// must not release the thief's lock on its way out). Best-effort:
/// releasing never fails a caller.
/// @param dir State directory.
/// @param session_id Session releasing the lock.
auto ReleaseEditLock(const std::string &dir,
                     const std::string &session_id) -> void;

}  // namespace einheit::cli::confd

#endif  // INCLUDE_EINHEIT_CLI_CONFD_EDIT_LOCK_H_
