/// @file redact.h
/// @brief Secret-argument redaction, applied at CAPTURE time.
///
/// History on an audited industrial box must never contain a
/// password. That is a statement about the bytes on the disk, not
/// about what a viewer chooses to draw: redacting at display time
/// means the secret IS stored and merely hidden, and every later
/// reader of that file — a support bundle, a backup, an operator with
/// `cat` — gets it back. So the replacement happens before the
/// history record is built, and the raw token is never handed to the
/// journal at all.
///
/// Three rules decide what is secret, and they are deliberately not
/// one rule:
///
///  1. **The neighbour rule.** A token whose name says "secret"
///     (`password`, `--psk`, `token=`) makes the token after it — or
///     the value half of its own `name=value` — secret. This runs
///     first and needs nothing to resolve, which is the whole point:
///     a mistyped verb, an unregistered command, an alias expanded to
///     something the tree has never seen, all still get redacted.
///  2. **The declared-argument rule.** `ArgSpec::secret` on the
///     matched command. This is the contract a product writes against.
///  3. **The schema rule.** For `set <path> <value>`, a schema node
///     carrying `secret: true` redacts the value — the case where the
///     command is generic and only the PATH knows it is handling a
///     credential.
///
/// Rule 1 is a net, not the contract. It will over-redact
/// occasionally (an argument called `token` that is a lexer token) and
/// that is the direction to err in: an over-redacted history line is
/// an inconvenience, an under-redacted one is a disclosed credential.
// Copyright (c) 2026 Einheit Networks

#ifndef INCLUDE_EINHEIT_CLI_REDACT_H_
#define INCLUDE_EINHEIT_CLI_REDACT_H_

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "einheit/cli/command_tree.h"
#include "einheit/cli/schema.h"

namespace einheit::cli {

/// Why a token was replaced. Reported so a test can assert WHICH rule
/// fired: a redaction that happens for the wrong reason is a
/// redaction that stops happening as soon as that reason moves.
enum class RedactReason {
  /// Followed (or was attached to) a secret-sounding name.
  NeighbourName,
  /// The matched command declared this argument secret.
  DeclaredArgument,
  /// The schema node at the `set` path declares `secret: true`.
  SchemaPath,
};

/// One replaced token.
struct RedactedToken {
  /// Index into the token vector that was handed in.
  std::size_t index = 0;
  /// Which rule fired.
  RedactReason reason = RedactReason::NeighbourName;
};

/// Outcome of redacting one command line.
struct Redaction {
  /// The tokens as they may now be recorded. Secret ones hold the
  /// marker; everything else is byte-identical to the input.
  std::vector<std::string> tokens;
  /// `tokens` joined with single spaces — what goes in the journal.
  std::string line;
  /// True when anything was replaced.
  bool redacted = false;
  /// Every replacement, in token order.
  std::vector<RedactedToken> replaced;
};

/// Whether an identifier names something whose VALUE is a secret.
/// Case-insensitive; tolerates a `--` prefix, a `=`/`:` suffix, dashes
/// for underscores, and dotted paths (the last segment is tested, so
/// `wifi.psk` matches).
/// @param name Token or path segment.
/// @returns true iff the name is in the secret vocabulary.
auto IsSecretName(std::string_view name) -> bool;

/// Redact one accepted command line.
///
/// Deliberately takes tokens rather than a parsed command: it must
/// work on input that did NOT parse, which is precisely when an
/// operator has fumbled a credential onto the wrong verb.
/// @param tree Registered commands, used for rule 2.
/// @param schema Product schema, used for rule 3.
/// @param tokens The tokenised command line.
/// @returns The (possibly rewritten) tokens plus what was replaced.
auto RedactTokens(const CommandTree &tree, const schema::Schema &schema,
                  const std::vector<std::string> &tokens) -> Redaction;

}  // namespace einheit::cli

#endif  // INCLUDE_EINHEIT_CLI_REDACT_H_
