/// @file history.h
/// @brief Per-user persistent command history — an append-only,
/// power-cut-durable journal of what the operator did and what it
/// changed.
///
/// Three things separate this from a shell's history file, and each
/// of them is the reason it is not one:
///
///  1. **Durability.** Every record is appended and fsynced through
///     confd::AppendLineDurably, the append-shaped sibling of the
///     primitive the config store already uses. A history that a
///     power cut can revert is a history that lies about what was
///     run — the same defect class the Phase 0 power-cut soak found
///     in the config store (see confd/durable_write.h).
///  2. **The commit join.** A config-mode command that produced a
///     commit carries THAT commit's id, taken from the daemon's own
///     reply and from nowhere else. The id is not known until the
///     command has run, so it arrives as a separate AMEND record
///     appended after the fact. Folding an amend onto its entry is a
///     lookup by sequence number; nothing anywhere pairs a command
///     with a commit by position or by ordering.
///  3. **Redaction at capture.** A secret argument is replaced BEFORE
///     the record is built, so the file never holds it. Redaction at
///     display time is not redaction (see redact.h).
///
/// The file is a journal rather than a rewritten list because both
/// halves have to survive independently: an entry written before the
/// command runs is still there when the command wedges the box, and
/// the commit id it never got is honestly absent rather than guessed.
// Copyright (c) 2026 Einheit Networks

#ifndef INCLUDE_EINHEIT_CLI_HISTORY_H_
#define INCLUDE_EINHEIT_CLI_HISTORY_H_

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <vector>

#include "einheit/cli/error.h"

namespace einheit::cli {

/// Errors raised by the history module.
enum class HistoryError {
  /// Target directory did not exist or was not writable.
  NotAccessible,
  /// Corrupt or truncated history file.
  Corrupt,
  /// Filesystem operation failed.
  IoFailed,
};

/// Which mode the shell was in when the command was accepted.
/// The distinction is the explorer's primary filter: "show me what I
/// CHANGED" is a different question from "show me what I looked at".
enum class HistoryMode {
  /// Operational mode — show/ping/reload; nothing enters a candidate.
  Operational,
  /// Inside `configure` — set/delete/commit/rollback.
  Configure,
};

/// Why an entry has no commit id. Absence has more than one cause and
/// collapsing them is how a history browser comes to imply that a
/// command changed nothing when in fact nobody asked.
enum class CommitJoin {
  /// The command is not one that can produce a commit.
  NotApplicable,
  /// It could have, and the daemon's reply carried an id.
  Recorded,
  /// It could have, but the command failed or was rejected.
  NoCommitProduced,
  /// It could have, and the daemon's reply carried no id. The CLI
  /// does NOT guess one — a product whose commit verb answers without
  /// an id lands here and says so.
  DaemonGaveNone,
};

/// One recorded command.
struct HistoryEntry {
  /// 1-based position in the file, assigned on append. Amend records
  /// address entries by this and by nothing else.
  std::uint64_t seq = 0;
  /// RFC 3339 timestamp with millisecond precision (audit::NowTimestamp).
  std::string timestamp;
  /// Shell session id — one per interactive process, so two operators
  /// (or one operator's two windows) stay distinguishable in the file.
  std::string session;
  /// Operational or configure at the moment the line was accepted.
  HistoryMode mode = HistoryMode::Operational;
  /// The command line AS STORED: already redacted, never the raw input.
  std::string command;
  /// True when at least one argument was replaced by the redaction
  /// marker. Kept so the explorer can say "this line had a secret in
  /// it" rather than leaving the operator to wonder what `<redacted>`
  /// was doing there.
  bool redacted = false;
  /// The commit this command produced, when the daemon said so.
  std::optional<std::uint64_t> commit_id;
  /// Why commit_id is or is not set.
  CommitJoin join = CommitJoin::NotApplicable;
};

/// The on-disk + in-memory shape of a user's history.
struct History {
  /// Absolute path to the backing file.
  std::string path;
  /// In-memory entries, oldest first, amendments already folded in.
  std::vector<HistoryEntry> entries;
  /// Max number of entries retained in memory; older entries rotate
  /// out of the vector. The FILE is not rewritten by rotation — see
  /// Compact().
  std::uint32_t max_entries = 1000;
  /// Next sequence number to assign.
  std::uint64_t next_seq = 1;
  /// Collapse a run of identical commands when the history is used
  /// for NAVIGATION — the line editor's seed, the arrow keys, the
  /// browser's rows. It deliberately does not apply to the journal
  /// itself: an audit record that drops repeats cannot answer "how
  /// many times did you retry that", and on a box where the answer is
  /// "eleven" that is the interesting fact. Rotation and Compact are
  /// what bound the file, not silence about what happened.
  bool dedup_consecutive = true;
  /// Records the loader could not parse. Non-zero is not fatal (a
  /// torn tail after a power cut is expected) but it is reported
  /// rather than swallowed.
  std::uint32_t malformed_records = 0;
  /// True when the journal ended in a record with no terminator —
  /// i.e. the box died mid-append. Surfaced by `history` so the
  /// operator learns the box lost power rather than silently missing
  /// their last command.
  bool truncated_tail = false;
  /// True when a load found no writable backing file and the history
  /// is memory-only for this session (locked mode, read-only /var).
  bool memory_only = false;
};

/// The token a redacted argument is replaced with. Distinctive on
/// purpose: greppable, obviously not a value, and impossible to
/// mistake for a password that happens to be asterisks.
inline constexpr const char *kRedactedMarker = "<redacted>";

/// Default base directory for per-user history files.
inline constexpr const char *kDefaultHistoryBase =
    "/var/lib/einheit/users";

/// Load (or initialise) a user's history file.
///
/// A missing file is not an error: it is a first login. A malformed
/// record is skipped and counted, never fatal — refusing to start a
/// shell because of a corrupt history file would be a worse outcome
/// than losing a line of it.
/// @param user einheit user name.
/// @param base_path Directory prefix; the backing file lives at
/// `<base_path>/<user>/history`.
/// @returns Populated History or HistoryError.
auto Load(const std::string &user,
          const std::string &base_path = kDefaultHistoryBase)
    -> std::expected<History, Error<HistoryError>>;

/// Append one already-redacted command and flush it to stable storage.
///
/// Call this BEFORE dispatching the command, not after: an entry that
/// is only written once the command returns is exactly the entry that
/// goes missing when the command is the one that took the box down.
/// @param h History handle.
/// @param entry Entry to record; `seq` and `timestamp` are assigned
///   here and any caller-set value is overwritten.
/// @returns The assigned sequence number, or a HistoryError.
auto AppendEntry(History &h, HistoryEntry entry)
    -> std::expected<std::uint64_t, Error<HistoryError>>;

/// Record the outcome of the command at `seq` — the commit it
/// produced, or the reason there is none. Appends an amend record and
/// folds it into the in-memory entry.
///
/// `commit_id` must come from the daemon's own reply. There is
/// deliberately no overload that infers one.
/// @param h History handle.
/// @param seq Sequence number returned by AppendEntry (0 is a no-op,
///   which is what a suppressed duplicate returns).
/// @param join Why the id is or is not present.
/// @param commit_id The daemon-issued id, when join == Recorded.
auto AmendOutcome(History &h, std::uint64_t seq, CommitJoin join,
                  std::optional<std::uint64_t> commit_id)
    -> std::expected<void, Error<HistoryError>>;

/// Convenience: append a bare operational command line. Kept for
/// callers with nothing to say beyond the text.
/// @param h History handle.
/// @param entry Command line, already redacted.
auto Append(History &h, const std::string &entry)
    -> std::expected<void, Error<HistoryError>>;

/// Rewrite the file to contain exactly the entries currently in
/// memory, amendments already folded in. The one operation that
/// shrinks the journal; done durably (write temp, fsync, rename,
/// fsync dir) rather than by truncating in place, because a history
/// file half-way through being trimmed is a history file.
/// @param h History handle.
auto Compact(History &h) -> std::expected<void, Error<HistoryError>>;

/// The command lines, oldest first, with consecutive duplicates
/// collapsed — what the line editor is seeded with so Ctrl-R and the
/// prefix-filtered arrows see previous sessions.
/// @param h History handle.
/// @returns Command lines in order.
auto CommandLines(const History &h) -> std::vector<std::string>;

/// Entries in configure mode only — the explorer's "what did I
/// change" filter.
/// @param h History handle.
/// @returns Copies of the matching entries, oldest first.
auto ConfigureEntries(const History &h) -> std::vector<HistoryEntry>;

/// Stringify a mode for display and for the file.
auto ModeWord(HistoryMode m) -> std::string;

/// Stringify why a commit id is or is not present. Four words, kept
/// four: a browser that renders "no commit" for a rejected commit and
/// for a product that never returns ids has told the operator the same
/// thing about two different boxes.
auto JoinWord(CommitJoin j) -> std::string;

}  // namespace einheit::cli

#endif  // INCLUDE_EINHEIT_CLI_HISTORY_H_
