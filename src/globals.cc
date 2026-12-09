/// @file globals.cc
/// @brief Framework-owned global command registration.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/globals.h"

#include <format>
#include <string>
#include <utility>
#include <vector>

#include "einheit/cli/help.h"

namespace einheit::cli {
namespace {

auto Make(std::string path, std::string wire, std::string help,
          RoleGate role = RoleGate::AnyAuthenticated,
          bool requires_session = false) -> CommandSpec {
  CommandSpec s;
  s.path = std::move(path);
  s.wire_command = std::move(wire);
  s.help = std::move(help);
  s.role = role;
  s.requires_session = requires_session;
  return s;
}

// Mark a verb as one whose successful reply carries a commit id, so
// the history journal records the commit it produced.
auto MakesCommit(CommandSpec s) -> CommandSpec {
  s.produces_commit = true;
  return s;
}

// A verb whose trailing arguments are a phrase of unknown length. Only
// for verbs that carry another grammar inside their own — `commit auto
// 5 counter wan_total increasing` is one command, and the check is
// three words this tree has no business counting.
auto Variadic(CommandSpec s) -> CommandSpec {
  s.variadic = true;
  return s;
}

// A verb that takes the terminal over, so its output cannot be piped.
auto Interactive(CommandSpec s) -> CommandSpec {
  s.interactive = true;
  return s;
}

auto WithArg(CommandSpec s, std::string name, std::string help,
             bool required = true, std::vector<std::string> choices = {})
    -> CommandSpec {
  ArgSpec a;
  a.name = std::move(name);
  a.help = std::move(help);
  a.required = required;
  a.choices = std::move(choices);
  s.args.push_back(std::move(a));
  return s;
}

// `help` and `?`: one grammar, said once.
auto HelpSpec(std::string path, std::string help) -> CommandSpec {
  CommandSpec s = Make(std::move(path), "", std::move(help));
  s.usage = std::format("{0} | {0} <word>... | {0} all", s.path);
  s.examples = {
      s.path,
      std::format("{} show", s.path),
      std::format("{} show schema", s.path),
      std::format("{} all", s.path),
  };
  return s;
}

}  // namespace

auto RegisterCoreGlobals(CommandTree &tree)
    -> std::expected<void, Error<CommandTreeError>> {
  // Always-on utility verbs. None depend on a candidate config, so a
  // product can never lose `help`/`exit` by opting out of config
  // (gap #6). Framework-local verbs carry an empty wire_command; the
  // shell intercepts them before dispatch.
  const CommandSpec core[] = {
      Make("show env", "",
           "Show terminal caps, active theme, aliases, target, "
           "session"),
      Make("doctor", "",
           "Run framework health checks (transport, schema, theme, "
           "keys)"),
      Make("explain", "",
           "Show the wire representation + role + session "
           "requirement for a command"),
      Make("theme list", "", "List shipped named themes"),
      Make("theme use", "",
           "Switch to a named theme for the remainder of this "
           "session"),
      Make("statusbar", "",
           "Toggle the status chips line above the prompt: "
           "`statusbar on|off`"),
      Make("macro record", "",
           "Start recording a macro; `macro end` stops"),
      Make("macro end", "", "Stop recording the current macro"),
      Make("macro run", "", "Replay a saved macro by name"),
      Make("macro list", "", "List saved macros"),
      Make("macro show", "", "Show the commands in a saved macro"),
      Make("macro delete", "", "Remove a saved macro"),
      // Framework-local: describes the adapter's schema without
      // contacting the daemon. Core rather than config: it is
      // read-only introspection, and every product has a schema (the
      // framework guarantees a non-null one) whether or not it can
      // hold a candidate. It used to travel with the candidate verbs,
      // so a product that opted out of `set`/`commit` also lost the
      // one command that says what its own keys are.
      Make("show schema", "",
           "List every configurable path with type + help"),
      HelpSpec("help",
               "Where to start, the commands that start with a word, "
               "or one command with its arguments and an example"),
      // `?` is what an operator types first, and the shell used to
      // answer "no matching command" — the one answer that reads as
      // "you are using this wrong" at the exact moment they are
      // asking what the right way is.
      HelpSpec("?",
               "The same as `help`. Typed in the middle of a line it "
               "shows what can come next"),
      Make("exit", "", "Exit the shell"),
      Make("quit", "", "Exit the shell"),
      WithArg(Make("history", "",
                   "Show this user's command history: when, mode, "
                   "and the commit each config command produced"),
              "count", "Show only the last <count> entries",
              /*required=*/false),
      // Full-screen browser. Separate path rather than a flag on
      // `history` so `?` and TAB show it to an operator who does not
      // already know it exists — the deployment rehearsal found that
      // a surface nobody can discover is a surface nobody uses.
      Interactive(Make("history explore", "",
                       "Browse history full-screen: filter to config "
                       "commands, jump to a commit's diff, roll back to "
                       "before it")),
      WithArg(WithArg(Make("history replay", "",
                           "Re-send a run of recorded commands into "
                           "a fresh candidate (nothing is committed)",
                           RoleGate::AdminOnly),
                      "from", "First history id to replay"),
              "to", "Last history id (defaults to <from>)",
              /*required=*/false),
      Make("alias", "",
           "List aliases; `alias <name> <expansion...>` to define, "
           "`alias delete <name>` to remove. Persists to "
           "~/.einheit/aliases.yaml."),
      Interactive(Make("watch", "", "Re-run a show command on event")),
      Make("logs", "", "Print daemon logs; use `logs --follow`"),
      Interactive(Make("shell", "", "Drop to a POSIX shell (audit-logged)",
                       RoleGate::AdminOnly)),
      WithArg(Make("pager", "",
                   "Say or set how output longer than the screen is "
                   "shown: `pager builtin`, `pager external` ($PAGER), "
                   "`pager off`. `help pipes` for `| less`"),
              "mode", "builtin, external or off", /*required=*/false,
              {"builtin", "external", "off"}),
      // Local-only counterparts to the daemon-owned
      // `daemon restart` / `daemon stop`. Start can't be
      // a wire verb (the daemon is stopped by definition
      // when you'd need it); status is cheap enough to
      // answer from `systemctl --user` without a wire
      // round-trip.
      Make("daemon start", "",
           "Start the daemon via systemd (local only)",
           RoleGate::AdminOnly),
      Make("daemon status", "",
           "Show the service's systemd status (local only)"),
  };

  for (auto g : core) {
    // `help show` lists these apart from the product's own.
    g.group = help::kShellGroup;
    if (auto r = Register(tree, std::move(g)); !r) {
      return std::unexpected(r.error());
    }
  }
  return {};
}

auto RegisterConfigGlobals(CommandTree &tree)
    -> std::expected<void, Error<CommandTreeError>> {
  // Candidate-config lifecycle + config-introspection verbs. Opt-in:
  // only meaningful when the product can actually hold and apply a
  // candidate.
  const CommandSpec config[] = {
      WithArg(Make("show config", "show_config",
                   "Show running configuration (optional prefix)"),
              "prefix", "Filter to paths under this prefix",
              /*required=*/false),
      Make("show diff", "show_diff",
           "Show uncommitted candidate changes vs running "
           "(Junos: show | compare)"),
      Make("show commits", "show_commits", "List commit history"),
      // NOTE: `show status` is deliberately NOT here. The confd runtime
      // serves show_status (commit-confirmed countdown, open session,
      // edit-lock holder), but products already declare their own
      // `show status` verb with product-specific help and rendering, so
      // registering it here would collide with theirs. Each adapter
      // declares it — see s5's switch_adapter.cc.
      WithArg(Make("show commit", "show_commit",
                   "Show a single commit by id"),
              "id", "Commit id from `show commits`"),
      Make("configure", "configure",
           "Enter configure mode and open a candidate session",
           RoleGate::AdminOnly),
      // Edit-lock escape hatch. Distinct wire verb so `force` survives
      // path-token stripping, and admin-only because it ends another
      // operator's session.
      Make("configure force", "configure_force",
           "Take configure mode from another session; their candidate "
           "is stashed, never discarded",
           RoleGate::AdminOnly),
      // Free configure mode WITHOUT taking it. `configure force` is
      // the wrong verb for the common case, which is an operator whose
      // SSH connection dropped wanting the box back — and who is very
      // often the same person whose dead session holds the lock. Their
      // candidate is stashed either way, so getting back in never
      // costs them their own work.
      WithArg(Make("clear lock", "clear_lock",
                   "Release configure mode without taking it; a holder "
                   "that is still running needs `force`",
                   RoleGate::AdminOnly),
              "force", "Release even a holder that is still running",
              /*required=*/false),
      MakesCommit(Make("commit", "commit",
                       "Apply the candidate configuration",
                       RoleGate::AdminOnly, true)),
      // commit-confirmed: apply AND arm a server-side auto-revert timer.
      // The anti-lockout feature — if `confirm` doesn't arrive within
      // the window, confd rolls back automatically.
      WithArg(MakesCommit(Make(
                  "commit confirmed", "commit_confirmed",
                  "Apply, then auto-revert unless confirmed in time",
                  RoleGate::AdminOnly, true)),
              "minutes", "Minutes to wait for `confirm`"),
      // Health-gated commit: the same window, with a second source of
      // confirmation — the box itself. Only a HEALTHY verdict confirms;
      // a check that fails, hangs, crashes or cannot be run leaves the
      // deadline exactly where `commit confirmed` would have left it,
      // and the timer does the rollback. The operator override stays in
      // both directions: `confirm` early, `rollback` now.
      Variadic(WithArg(
          WithArg(MakesCommit(Make(
                      "commit auto", "commit_auto",
                      "Apply, then let a health check confirm — or "
                      "auto-revert if it never says the box is healthy",
                      RoleGate::AdminOnly, true)),
                  "minutes", "Minutes to wait for a healthy verdict"),
          "check",
          "The health check, e.g. `counter wan_total increasing` or "
          "`script /usr/local/bin/healthy.sh`")),
      // Confirm an outstanding commit-confirmed window. No session
      // required — you reconnect after being locked out and confirm.
      Make("confirm", "confirm",
           "Confirm a pending commit-confirmed (cancel auto-revert)",
           RoleGate::AdminOnly),
      Make("rollback candidate", "rollback",
           "Discard the candidate session", RoleGate::AdminOnly,
           true),
      // Distinct wire verb so the daemon can tell `rollback
      // previous` apart from `rollback candidate` — the shell
      // strips path tokens that don't correspond to argument
      // slots, so otherwise both arrive as `rollback` with
      // empty args.
      MakesCommit(Make("rollback previous", "rollback_previous",
                       "Roll back to the previous commit",
                       RoleGate::AdminOnly)),
      // Rescue config (Junos parity). Applies immediately like the
      // other rollback verbs rather than staging a candidate — it is
      // the verb an operator reaches for when the box is broken.
      // `save rescue` writes the slot; "rescue" is a reserved config
      // name, not a separate save verb.
      MakesCommit(Make(
          "rollback rescue", "rollback_rescue",
          "Restore the saved rescue configuration and commit it",
          RoleGate::AdminOnly)),
      // Roll back to a specific committed revision by id. Distinct wire
      // verb so the id survives path-token stripping.
      WithArg(MakesCommit(Make("rollback to", "rollback_to",
                               "Re-apply a specific committed "
                               "revision",
                               RoleGate::AdminOnly)),
              "id", "Commit id from `show commits`"),
      WithArg(WithArg(Make("set", "set",
                           "Set a candidate-config value at a "
                           "schema path",
                           RoleGate::AdminOnly, true),
                      "path", "Dotted schema path"),
              "value", "New value for the path"),
      WithArg(Make("delete", "delete",
                   "Remove a candidate-config value at a schema "
                   "path",
                   RoleGate::AdminOnly, true),
              "path", "Dotted schema path"),
      // Config-file surface: backup, restore, factory reset. `load`
      // lands in the candidate, never straight on the box, so a
      // restored file still goes through commit / show diff /
      // rollback. Each mode is its own wire verb so the mode token
      // survives path-token stripping.
      WithArg(Make("save", "save",
                   "Save the running configuration to a named file",
                   RoleGate::AdminOnly),
              "name",
              "Config name, or `rescue` for the rescue slot"),
      Make("show configs", "show_configs",
           "List saved configuration files"),
      WithArg(Make("load merge", "load_merge",
                   "Merge a saved configuration into the candidate",
                   RoleGate::AdminOnly, true),
              "name", "Config name from `show configs`"),
      WithArg(Make("load replace", "load_replace",
                   "Replace the candidate with a saved configuration",
                   RoleGate::AdminOnly, true),
              "name", "Config name from `show configs`"),
      Make("load factory", "load_factory",
           "Load the shipped factory defaults into the candidate "
           "(commit to complete a factory reset)",
           RoleGate::AdminOnly, true),
      // Service control wire verbs (`daemon restart`,
      // `daemon stop`) are no longer declared here — the
      // daemon advertises them through its `describe`
      // handshake, and the CLI picks them up at startup.
  };

  for (const auto &g : config) {
    if (auto r = Register(tree, g); !r) {
      return std::unexpected(r.error());
    }
  }
  return {};
}

auto RegisterGlobals(CommandTree &tree, const GlobalsOptions &opts)
    -> std::expected<void, Error<CommandTreeError>> {
  if (auto r = RegisterCoreGlobals(tree); !r) return r;
  if (opts.config_verbs) {
    if (auto r = RegisterConfigGlobals(tree); !r) return r;
  }
  return {};
}

auto RegisterGlobals(CommandTree &tree)
    -> std::expected<void, Error<CommandTreeError>> {
  return RegisterGlobals(tree, GlobalsOptions{});
}

}  // namespace einheit::cli
