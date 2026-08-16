/// @file history_explorer.h
/// @brief Full-screen history browser: what I did, and what it changed.
///
/// A shell's history answers "what did I type". This answers "what did
/// I type, and which commit did it produce, and what did that commit
/// change, and how do I get back to before it" — four questions a
/// shell cannot join because it has no config daemon behind it and
/// confd does.
///
/// **The join is confd's, not ours.** An entry carries a commit id
/// only because the daemon's reply to that very command carried one
/// (history.h, CommitJoin). The commit BEFORE it is whatever confd's
/// own `show commits` listing puts before it — never `id - 1`, never
/// the entry above it in the history file. Two earlier features in
/// this project shipped a consumer that paired records by its own
/// ordering and both produced confident wrong answers; the ordering
/// question here is asked of the process that owns the order.
///
/// The browser is split the way `f`'s UI views are split: every
/// decision (what is visible, where the cursor is, which commit a
/// rollback would target, which lines a replay would send) lives in
/// pure functions over ExplorerModel and is unit-tested, and the FTXUI
/// layer only draws the answers. A decision taken inside a render
/// callback is a decision no test can reach.
// Copyright (c) 2026 Einheit Networks

#ifndef INCLUDE_EINHEIT_CLI_HISTORY_EXPLORER_H_
#define INCLUDE_EINHEIT_CLI_HISTORY_EXPLORER_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "einheit/cli/history.h"

namespace einheit::cli::explorer {

/// One commit as confd listed it, in confd's order.
struct CommitSummary {
  /// Runtime-owned canonical revision id.
  std::uint64_t id = 0;
  /// Who committed it.
  std::string author;
  /// RFC 3339 timestamp confd recorded.
  std::string timestamp;
};

/// How a product's daemon answers the three questions a history
/// browser has to put to it: list the commits, show one commit's
/// diff, and go back to a recorded revision.
///
/// It is declared by the adapter rather than assumed by the framework
/// because the verbs genuinely differ. `f` opts out of the confd
/// config globals entirely — it has `show commits` and
/// `rollback system <rev>`, and no per-commit diff verb at all — so a
/// browser that sent `show_commit` there would be sending a verb the
/// daemon has never heard of and rendering its rejection as a diff.
/// An empty verb means "this product cannot answer that", and the
/// browser says so in words instead.
struct CommitSurface {
  /// Command path + wire verb that lists commits in the daemon's
  /// own order. Empty disables the commit join entirely.
  std::string list_path = "show commits";
  std::string list_wire = "show_commits";
  /// Command path + wire verb for one commit's diff. Empty means the
  /// product exposes none.
  std::string diff_path = "show commit";
  std::string diff_wire = "show_commit";
  /// Command path + wire verb that re-applies a recorded revision.
  /// Empty means the product exposes none.
  std::string rollback_path = "rollback to";
  std::string rollback_wire = "rollback_to";
  /// Read the listing out of the reply body, IN THE ORDER THE DAEMON
  /// SENT IT. Empty means confd's own line form, which is the
  /// default and what every product that does not reshape the answer
  /// gets. A product whose adapter wraps confd's reply in its own
  /// document supplies the reader for that document here — one
  /// reader per shape, declared beside the shape.
  std::function<std::vector<CommitSummary>(std::string_view)>
      parse_list;
};

/// Which slice of the history is on screen.
enum class Filter {
  /// Everything, operational and configure alike.
  All,
  /// Configure-mode commands only — "what did I change".
  ConfigureOnly,
  /// Only commands that produced a commit.
  CommitsOnly,
};

/// Everything the explorer can ask the box. Injected as std::function
/// so the model is testable with no daemon, no transport and no
/// terminal, and so the explorer cannot reach past this seam and read
/// something it should be asking for.
struct Backend {
  /// confd's `show commits` — the authoritative commit ORDER.
  std::function<std::vector<CommitSummary>()> commits;
  /// confd's `show commit <id>` — the diff text, rendered by confd.
  std::function<std::string(std::uint64_t)> diff;
  /// `rollback to <id>`; returns the outcome sentence to display.
  std::function<std::string(std::uint64_t)> rollback_to;
  /// Send a run of recorded command lines into a fresh candidate.
  /// Returns the outcome sentence to display.
  std::function<std::string(const std::vector<std::string> &)> replay;
};

/// The browser's whole state. Plain data; every transition below is a
/// free function over it.
struct ExplorerModel {
  /// Every entry, oldest first — the unfiltered corpus.
  std::vector<HistoryEntry> entries;
  /// confd's commit listing, in confd's order. Empty when the daemon
  /// could not be asked, which is a different screen from "no
  /// commits" and is kept different.
  std::vector<CommitSummary> commits;
  /// True when `commits` is empty because the daemon did not answer,
  /// rather than because there are none.
  bool commits_unavailable = false;
  /// Active slice.
  Filter filter = Filter::All;
  /// Case-insensitive substring filter typed by the operator.
  std::string search;
  /// Cursor position within the VISIBLE rows.
  std::size_t cursor = 0;
  /// Anchor of a marked run, when one is being marked.
  std::optional<std::size_t> mark_anchor;
  /// Detail pane content (a commit diff, or a message).
  std::string detail;
  /// Status line — the outcome of the last action.
  std::string status;
};

/// Rows currently visible, oldest first. Pointers into `entries`.
/// @param m Model.
/// @returns Visible entries in display order.
auto Visible(const ExplorerModel &m) -> std::vector<const HistoryEntry *>;

/// The entry under the cursor, or nullptr when nothing is visible.
/// @param m Model.
auto Selected(const ExplorerModel &m) -> const HistoryEntry *;

/// Move the cursor by `delta` rows, clamped to the visible range.
/// @param m Model to mutate.
/// @param delta Signed row delta.
auto MoveCursor(ExplorerModel &m, int delta) -> void;

/// Switch slice, keeping the cursor on the same ENTRY when that entry
/// survives the new filter. A filter change that silently moves the
/// selection to a different command is how an operator rolls back the
/// wrong one.
/// @param m Model to mutate.
/// @param f New filter.
auto SetFilter(ExplorerModel &m, Filter f) -> void;

/// Replace the search string and re-clamp the cursor.
/// @param m Model to mutate.
/// @param needle Case-insensitive substring; empty clears.
auto SetSearch(ExplorerModel &m, std::string needle) -> void;

/// Why a rollback target could not be named. Four reasons, kept four:
/// an explorer that renders one sentence for "this command never
/// committed" and for "this was the first commit there has ever been"
/// has told the operator the same thing about two different boxes.
enum class RollbackAvailability {
  /// A target exists and is named.
  Available,
  /// The selected entry produced no commit, so there is no "before".
  NoCommit,
  /// The commit is the first in confd's history — nothing precedes it.
  FirstCommit,
  /// confd could not be asked for its commit order.
  OrderUnknown,
  /// The entry names a commit confd's listing does not contain (an
  /// old history file against a reset state directory).
  CommitUnknown,
};

/// What `rollback to` would target for the selected entry, decided
/// from confd's own commit listing.
struct RollbackTarget {
  /// Why there is or is not a target.
  RollbackAvailability availability = RollbackAvailability::NoCommit;
  /// The commit to roll back to, when availability == Available.
  std::optional<std::uint64_t> commit_id;
};

/// The commit immediately preceding `id` in confd's listing.
///
/// Takes the listing rather than the id arithmetic on purpose: confd
/// assigns ids and confd owns their order, and a consumer that
/// computed `id - 1` would be right until the day the runtime skips
/// or reuses one.
/// @param commits confd's `show commits` listing, in confd's order.
/// @param id The commit to find the predecessor of.
/// @returns The preceding id, or nullopt when `id` is first or absent.
auto PredecessorOf(const std::vector<CommitSummary> &commits,
                   std::uint64_t id) -> std::optional<std::uint64_t>;

/// Decide the rollback target for the current selection.
/// @param m Model.
auto TargetForRollback(const ExplorerModel &m) -> RollbackTarget;

/// A one-line human sentence for a rollback availability. Distinct per
/// state; never empty.
/// @param a Availability.
auto RollbackWord(RollbackAvailability a) -> std::string;

/// Start (or move) a marked run at the cursor. Marking twice on the
/// same row clears the mark.
/// @param m Model to mutate.
auto ToggleMark(ExplorerModel &m) -> void;

/// The command lines a replay would send: the marked run if one is
/// open, otherwise just the selected entry. Redacted entries are
/// EXCLUDED — replaying `<redacted>` as a literal would write the
/// marker into the candidate as if it were the password.
/// @param m Model.
/// @returns Lines in chronological order, and the count skipped.
struct ReplaySelection {
  /// Lines to send, oldest first.
  std::vector<std::string> lines;
  /// Entries dropped because they hold a redaction marker.
  std::size_t skipped_redacted = 0;
};
auto SelectionForReplay(const ExplorerModel &m) -> ReplaySelection;

/// Load the selected entry's commit diff into the detail pane, or the
/// reason there is none.
/// @param m Model to mutate.
/// @param b Backend to ask.
auto ShowDiff(ExplorerModel &m, const Backend &b) -> void;

/// Ask the backend to roll back to the point before the selected
/// entry. Refuses, with a sentence, when there is no target.
/// @param m Model to mutate.
/// @param b Backend to ask.
auto DoRollback(ExplorerModel &m, const Backend &b) -> void;

/// Ask the backend to replay the current selection.
/// @param m Model to mutate.
/// @param b Backend to ask.
auto DoReplay(ExplorerModel &m, const Backend &b) -> void;

/// One rendered row, as the browser will draw it. Exposed so a test
/// can assert what reaches the screen — a model that keeps four
/// commit-join states apart and a renderer that draws them as one
/// blank column is still a blank column.
struct Row {
  /// Sequence number as text.
  std::string seq;
  /// Timestamp, trimmed to seconds for width.
  std::string when;
  /// "op" or "cfg".
  std::string mode;
  /// The commit id, or the word for why there is none.
  std::string commit;
  /// The stored (already redacted) command line.
  std::string command;
  /// True when this row is inside the marked run.
  bool marked = false;
};

/// Build the rows for the visible entries.
/// @param m Model.
/// @returns Rows in display order.
auto BuildRows(const ExplorerModel &m) -> std::vector<Row>;

/// Run the full-screen browser until the operator quits. Requires a
/// terminal; callers that are not on one must not call it.
/// @param m Model to drive (mutated as the operator navigates).
/// @param b Backend for diffs, rollback and replay.
auto RunExplorer(ExplorerModel &m, const Backend &b) -> void;

}  // namespace einheit::cli::explorer

#endif  // INCLUDE_EINHEIT_CLI_HISTORY_EXPLORER_H_
