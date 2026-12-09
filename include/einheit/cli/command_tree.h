/// @file command_tree.h
/// @brief Command registry + dispatch. Adapters publish CommandSpecs;
/// the shell walks the registry to parse, complete, and dispatch.
// Copyright (c) 2026 Einheit Networks

#ifndef INCLUDE_EINHEIT_CLI_COMMAND_TREE_H_
#define INCLUDE_EINHEIT_CLI_COMMAND_TREE_H_

#include <cstdint>
#include <expected>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "einheit/cli/error.h"
#include "einheit/cli/render/table.h"

namespace einheit::cli {

namespace schema { struct Schema; }

/// Errors raised by command registration or dispatch.
enum class CommandTreeError {
  /// Spec conflicts with an existing registration.
  DuplicateRegistration,
  /// Input did not match any registered spec.
  UnknownCommand,
  /// Required argument missing.
  MissingArgument,
  /// Argument failed its type / range check.
  InvalidArgument,
  /// Caller's role is not authorised for this command.
  NotAuthorised,
};

/// Role gate on a command. Matches the three roles in the spec.
enum class RoleGate {
  /// Anyone authenticated may run the command.
  AnyAuthenticated,
  /// Requires operator or admin role.
  OperatorOrAdmin,
  /// Requires admin role only.
  AdminOnly,
};

/// One positional argument in a CommandSpec.
struct ArgSpec {
  /// Argument display name ("tunnel_name").
  std::string name;
  /// Human-readable help shown by `?`.
  std::string help;
  /// Whether the argument is required at parse time.
  bool required = true;
  /// Optional schema type reference for validation/completion. Empty
  /// means free-form string.
  std::string type_ref;
  /// This argument carries a secret. The framework replaces it with
  /// the redaction marker BEFORE the command line is recorded, so the
  /// history file never holds it (see redact.h). Declaring it here is
  /// the contract; the redactor's name heuristic is only the net that
  /// catches a product which forgot.
  bool secret = false;
  /// The values Tab offers for this argument (`info`, `warning`,
  /// `err`). Completion only: a value not in the list is still the
  /// command's to accept or refuse. Values that depend on the box (a
  /// unit, an interface) come from ProductAdapter::CompleteArg.
  std::vector<std::string> choices;
};

/// Declarative description of one verb/noun command.
struct CommandSpec {
  /// Space-separated path, e.g. "show tunnels" or "test tunnel".
  /// First token is the verb; subsequent tokens are nouns.
  std::string path;
  /// Positional arguments after the path.
  std::vector<ArgSpec> args;
  /// Named flags (--format, --color, --target). Values are free-form.
  std::vector<std::string> flags;
  /// Role required to invoke this command.
  RoleGate role = RoleGate::AnyAuthenticated;
  /// Wire command string carried in Request::command.
  std::string wire_command;
  /// Help paragraph for `help <command>`.
  std::string help;
  /// True iff this command needs a candidate-config session.
  bool requires_session = false;
  /// True iff a successful run of this command can produce a config
  /// commit, and its reply therefore carries the id.
  ///
  /// The history journal reads the id out of that reply and records
  /// it against the command (see history.h). The flag is what makes
  /// the join declarative rather than a list of verb names inside the
  /// shell: a product whose apply verb is spelled `apply system`
  /// rather than `commit` sets this and gets the join, and a verb
  /// that merely MENTIONS a commit — `confirm`, which names the one
  /// it is confirming — leaves it false and is not credited with a
  /// commit it did not make.
  bool produces_commit = false;
  /// True iff the last declared argument absorbs everything after it.
  ///
  /// Surplus tokens are normally operator error (see the arity check
  /// in `Resolve`), and that stays the default: `commit 5` must not
  /// silently commit while dropping the 5. A command whose tail is a
  /// genuine phrase — `set rule lan allow tcp 443 from 10.0.0.0/8` —
  /// says so here rather than declaring a row of optional arguments
  /// that mean nothing individually.
  bool variadic = false;
  /// Which group of `help` this command is listed under: the `id` of
  /// one of the groups the adapter returns from `HelpGroups()`. Empty
  /// means none, and such a command is listed under "Other".
  std::string group;
  /// Where this command stands in `help` with no argument. 0 keeps it
  /// out of that overview; otherwise the commands of a group are
  /// shown lowest first. The overview is one screen, so a product
  /// marks the dozen or so commands an operator reaches for and
  /// leaves the rest to `help <word>`.
  int overview = 0;
  /// One short line for lists (the overview, `help <word>`, `?`).
  /// Empty means the first sentence of `help`.
  std::string brief;
  /// The usage line, where the generated one (the path, then every
  /// argument by name) would hide a grammar: `set rule <zone>
  /// allow|drop [tcp|udp] [<port>...]`. Empty means generated.
  std::string usage;
  /// Whole command lines that work, shown by `help <command>`.
  std::vector<std::string> examples;
  /// True iff the command takes the terminal over (a full-screen
  /// browser, an editor, a shell, a live watch) rather than printing
  /// an answer. Its output cannot go through a pipe (pipes.h), and the
  /// shell says so instead of drawing a screen into a buffer nobody
  /// sees while the keyboard goes to it.
  bool interactive = false;
};

/// Registry of all commands known to this CLI invocation. Populated
/// at startup: framework adds global verbs, adapter adds product
/// verbs.
struct CommandTree {
  /// All registered specs keyed by their path.
  std::unordered_map<std::string, CommandSpec> by_path;
};

/// Result of a successful parse: which spec matched plus the
/// extracted positional args and flags. Ready for wire encoding.
struct ParsedCommand {
  /// The spec that matched the input.
  const CommandSpec *spec = nullptr;
  /// Positional values in the order declared on the spec.
  std::vector<std::string> args;
  /// Flag values keyed by flag name (no leading dashes).
  std::unordered_map<std::string, std::string> flags;
};

/// Register one command. Called during startup by framework + adapter.
/// @param tree Registry being built.
/// @param spec Command to register. Copied.
/// @returns void on success or CommandTreeError on duplicate.
auto Register(CommandTree &tree, CommandSpec spec)
    -> std::expected<void, Error<CommandTreeError>>;

/// Whether a caller holding `caller` role satisfies a command's
/// required `role` gate. The single source of truth for role
/// authorisation, shared by `Parse` (early UX rejection) and the
/// execution engine (the authoritative gate) so both honour a
/// command's declared role identically — one gating rule, not two
/// (gap #8).
/// @param caller Role the caller holds.
/// @param required Role the command demands.
/// @returns true iff the caller is authorised.
auto RoleAllows(RoleGate caller, RoleGate required) -> bool;

/// Parse a whitespace-split command line into a ParsedCommand. Does
/// not validate schema-typed args; does check presence + role.
/// @param tree Registered commands.
/// @param tokens Input tokens (whitespace-split, no leading verb
/// normalisation).
/// @param caller_role Role of the user running the command.
/// @returns ParsedCommand on success, CommandTreeError otherwise.
auto Parse(const CommandTree &tree,
           const std::vector<std::string> &tokens,
           RoleGate caller_role)
    -> std::expected<ParsedCommand, Error<CommandTreeError>>;

/// Suggest completions for the current token given preceding tokens.
/// Pure command-tree view: walks the registered paths.
/// @param tree Registered commands.
/// @param preceding Tokens already accepted.
/// @param partial The partial token currently being typed.
/// @returns Completion candidates; may be empty.
auto SuggestCompletions(const CommandTree &tree,
                        const std::vector<std::string> &preceding,
                        const std::string &partial)
    -> std::vector<std::string>;

/// Asks a product for the values an argument can take, at the moment
/// Tab is pressed: the command, the words typed after its path, and
/// the word being typed. See ProductAdapter::CompleteArg.
using ArgCompleter = std::function<std::vector<std::string>(
    const CommandSpec &spec, const std::vector<std::string> &args,
    std::string_view partial)>;

/// Candidates for an argument's value. The longest registered path
/// that `preceding` starts with is the command; the words after it are
/// its arguments so far. The candidates are the `choices` of the
/// argument at that position (the last one again for a variadic
/// command), and whatever `product` adds, filtered to those that start
/// with `partial`, sorted, without duplicates.
/// @param tree Registered commands.
/// @param preceding Tokens already accepted.
/// @param partial The partial token currently being typed.
/// @param product The product's own completer; may be empty.
/// @returns Candidates; empty when `preceding` names no command.
auto ArgCompletions(const CommandTree &tree,
                    const std::vector<std::string> &preceding,
                    std::string_view partial,
                    const ArgCompleter &product = {})
    -> std::vector<std::string>;

/// Schema-aware overload. When the user is typing the argument to
/// `set <path>` or `delete <path>`, candidates come from the schema
/// field tree rather than the command registry. Falls back to the
/// pure-tree behaviour for anything else.
/// @param tree Registered commands.
/// @param schema Loaded schema for the active adapter.
/// @param preceding Tokens already accepted.
/// @param partial The partial token currently being typed.
/// @returns Completion candidates; may be empty.
auto SuggestCompletions(const CommandTree &tree,
                        const schema::Schema &schema,
                        const std::vector<std::string> &preceding,
                        const std::string &partial)
    -> std::vector<std::string>;

/// Render the index of every command in the tree, one line per spec
/// sorted by path. Used by bare `help` / `?`. Returns a plain-text
/// representation suitable for environments that don't have FTXUI
/// handy (tests, documentation generation). For the interactive
/// shell use BuildHelpIndex() + RenderFormatted().
/// @param tree Registered commands.
/// @returns Multi-line string ending with a trailing newline.
auto FormatHelpIndex(const CommandTree &tree) -> std::string;

/// Render help for a single command: path, role, argument list,
/// flags, and free-text description.
/// @param spec The spec to render.
/// @returns Formatted help string.
auto FormatCommandHelp(const CommandSpec &spec) -> std::string;

/// Build a Table representing the command index: every path with
/// its role and one-line description, sorted by path. Intended for
/// the shell's `help` handler — pipe it through RenderFormatted to
/// pick up colours, borders, and format switching (json/yaml/set).
/// @param tree Registered commands.
/// @returns Table with columns `command`, `role`, `description`.
auto BuildHelpIndex(const CommandTree &tree) -> render::Table;

/// Build a Table for a single CommandSpec — header block showing
/// path + role + session requirement, followed by one row per arg
/// and one row per flag. Used by the shell's `help <path>` handler.
/// @param spec Command spec to describe.
/// @returns Multi-row Table covering the whole spec.
auto BuildCommandHelp(const CommandSpec &spec) -> render::Table;

}  // namespace einheit::cli

#endif  // INCLUDE_EINHEIT_CLI_COMMAND_TREE_H_
