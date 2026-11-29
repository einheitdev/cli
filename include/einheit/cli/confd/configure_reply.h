// Copyright (c) 2026 Einheit Networks
/// @file configure_reply.h
/// @brief The one place that knows how a `configure` reply travels —
/// both halves of it.
///
/// A configure reply used to be a session id and nothing else, so
/// every consumer read the whole blob and called it the id. A forced
/// takeover has more to say than that: whose session it displaced, and
/// the name their candidate was stashed under, because force must
/// never silently discard someone's edits (docs/EDIT_LOCK.md finding
/// 3). The moment the reply grew a second line, "the blob is the id"
/// became a defect that threads `confd-1-2\n!stashed=…` into every
/// subsequent request as the session id and gets all of them refused.
///
/// So the writer and the reader live here together, the way
/// commit_reply.h holds the commit id's two halves, and a test drives
/// a real Runtime takeover through both rather than asserting the
/// parser agrees with the test.

#ifndef INCLUDE_EINHEIT_CLI_CONFD_CONFIGURE_REPLY_H_
#define INCLUDE_EINHEIT_CLI_CONFD_CONFIGURE_REPLY_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace einheit::cli::confd {

/// What a `configure` / `configure force` reply carries.
struct ConfigureReply {
  /// Daemon-issued session id. Always the first line.
  std::string session_id;
  /// User whose session was displaced by a forced takeover; empty when
  /// nothing was displaced.
  std::string displaced_holder;
  /// Session id that was displaced; empty when nothing was.
  std::string displaced_session;
  /// How it ended: "taken over" for a `configure force`, "reclaimed"
  /// for a holder whose process was gone. Not the same event and not
  /// the same news — one ends a colleague's session, the other cleans
  /// up after a dropped connection.
  std::string displaced_state;
  /// Name the displaced candidate was saved under, empty when nothing
  /// was displaced. A displacement that saved nothing carries the
  /// reason instead — never an empty string, because "no stash" and
  /// "did not look" must not render the same.
  std::string stash;
};

/// Render a configure reply body.
/// @param reply What to send.
/// @returns The wire body.
auto FormatConfigureReply(const ConfigureReply &reply) -> std::string;

/// Read a configure reply body back.
/// @param body Decoded reply body.
/// @returns The parsed reply; a body with no newline parses as a bare
///   session id, which is what every pre-takeover reply is.
auto ParseConfigureReply(std::string_view body) -> ConfigureReply;

/// The session id out of a configure reply body — the FIRST LINE, and
/// nothing after it.
/// @param bytes Decoded reply data.
/// @returns The session id, empty when the body is empty.
auto SessionIdOf(const std::vector<std::uint8_t> &bytes) -> std::string;

}  // namespace einheit::cli::confd

#endif  // INCLUDE_EINHEIT_CLI_CONFD_CONFIGURE_REPLY_H_
