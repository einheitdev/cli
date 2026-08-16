/// @file commit_reply.h
/// @brief The one place that knows how a commit id travels in a confd
/// reply — both halves of it.
///
/// The history journal records the commit a config command produced.
/// That id has exactly one legitimate source: the daemon's reply to
/// that very command. Anything else — counting commits, assuming the
/// newest, taking `id + 1` — is a consumer pairing records by its own
/// ordering, which is how this project has twice produced a confident
/// wrong answer.
///
/// So the writer and the reader of the wire form live here together,
/// and a test drives a real Runtime commit through both. Move the
/// format and one function changes; there is no second spelling of it
/// in a consumer to fall out of step.
// Copyright (c) 2026 Einheit Networks

#ifndef INCLUDE_EINHEIT_CLI_CONFD_COMMIT_REPLY_H_
#define INCLUDE_EINHEIT_CLI_CONFD_COMMIT_REPLY_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "einheit/cli/confd/config_backend.h"
#include "einheit/cli/protocol/envelope.h"

namespace einheit::cli::confd {

/// The `commit_id=<n>` token a commit reply leads with.
/// @param id Runtime-owned canonical revision.
/// @returns The wire token, without a trailing newline.
auto FormatCommitId(CommitId id) -> std::string;

/// Read a commit id out of a reply body. Tolerates the id appearing
/// after other text (`confirmed commit_id=4`) and followed by other
/// text (`commit_id=4 confirm_within_s=300`), because all three
/// shapes are already on the wire.
/// @param body Decoded reply body.
/// @returns The id, or nullopt when the body carries none.
auto ParseCommitIdFromBody(std::string_view body)
    -> std::optional<CommitId>;

/// Read a commit id out of a Response. An error response never
/// carries one — a commit that failed produced no commit, and saying
/// otherwise is the lie this whole header exists to prevent.
/// @param r Response as received.
/// @returns The id, or nullopt.
auto CommitIdOf(const protocol::Response &r) -> std::optional<CommitId>;

/// One line of the `show commits` listing.
struct CommitLine {
  /// Runtime-owned canonical revision.
  CommitId id = 0;
  /// Who committed it.
  std::string author;
  /// RFC 3339 timestamp confd recorded.
  std::string timestamp;
};

/// Format one line of the `show commits` listing, without its newline.
/// @param c The line to render.
auto FormatCommitLine(const CommitLine &c) -> std::string;

/// Parse a `show commits` body back into lines, IN THE ORDER THE
/// DAEMON SENT THEM. That order is the answer to "which commit came
/// before this one" and re-sorting it here — by id, by timestamp, by
/// anything — would replace the daemon's answer with our own.
/// @param body Decoded reply body.
/// @returns Lines in wire order; malformed lines are skipped.
auto ParseCommitList(std::string_view body) -> std::vector<CommitLine>;

}  // namespace einheit::cli::confd

#endif  // INCLUDE_EINHEIT_CLI_CONFD_COMMIT_REPLY_H_
