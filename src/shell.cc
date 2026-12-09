/// @file shell.cc
/// @brief Interactive REPL + dispatch.
///
/// The REPL loop reads a line, parses it against the CommandTree,
/// and hands the result to Dispatch(). Dispatch handles framework-
/// local verbs in-process (exit/help/history/alias/watch) and
/// otherwise sends a wire Request, threading session state across
/// the configure → set → commit / rollback lifecycle.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/shell.h"

#include <csignal>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <ranges>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>


#include "einheit/cli/aliases.h"
#include "einheit/cli/audit.h"
#include "einheit/cli/auth.h"
#include "einheit/cli/confd/commit_reply.h"
#include "einheit/cli/engine.h"
#include "einheit/cli/help.h"
#include "einheit/cli/history.h"
#include "einheit/cli/history_explorer.h"
#include "einheit/cli/line_reader.h"
#include "einheit/cli/locked_policy.h"
#include "einheit/cli/pager_view.h"
#include "einheit/cli/pipes.h"
#include "einheit/cli/redact.h"
#include "einheit/cli/protocol/envelope.h"
#include "einheit/cli/render/banner.h"
#include "einheit/cli/render/confirm.h"
#include "einheit/cli/render/line_marks.h"
#include "einheit/cli/render/pager.h"
#include "einheit/cli/render/table.h"
#include "einheit/cli/schema.h"
#include "einheit/cli/signals.h"
#include "einheit/cli/watch.h"
#include "einheit/cli/workstation_state.h"

namespace einheit::cli::shell {
namespace {

auto Tokenize(const std::string &line) -> std::vector<std::string> {
  std::istringstream iss(line);
  std::vector<std::string> out;
  for (std::string t; iss >> t;) out.push_back(std::move(t));
  return out;
}

auto MakeError(ShellError code, std::string message)
    -> Error<ShellError> {
  return Error<ShellError>{code, std::move(message)};
}

// Identifies one interactive shell process in the history journal, so
// two windows open at the same console stay tellable apart after the
// fact. pid alone recycles across a reboot; the start time does not.
auto NewSessionId() -> std::string {
  const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                       std::chrono::system_clock::now()
                           .time_since_epoch())
                       .count();
  return std::format("{}@{}", static_cast<long>(::getpid()), now);
}

// Send one synthesised wire command and hand back the reply. Used by
// the history explorer, which needs `show commits` / `show commit` /
// `rollback to` without those verbs having been typed.
auto WireCall(Shell &s, std::string path, std::string wire,
              RoleGate role, std::vector<std::string> args)
    -> std::optional<protocol::Response> {
  CommandSpec spec;
  spec.path = std::move(path);
  spec.wire_command = std::move(wire);
  spec.role = role;
  ParsedCommand pc;
  pc.spec = &spec;
  pc.args = std::move(args);
  auto r = Dispatch(s, pc);
  if (!r || !r->response) return std::nullopt;
  return r->response;
}

auto ResponseBody(const protocol::Response &r) -> std::string {
  return std::string(r.data.begin(), r.data.end());
}

// Lifecycle verbs a replay must never re-run. Replaying a `commit`
// would apply a candidate the operator has not looked at yet, which
// is the one thing "replay into a FRESH CANDIDATE" exists to prevent;
// replaying `exit` would close the shell in the middle of the replay.
auto IsLifecycleVerb(const std::string &wire) -> bool {
  return wire == "commit" || wire == "commit_confirmed" ||
         wire == "confirm" || wire == "configure" ||
         wire == "configure_force" || wire == "rollback" ||
         wire == "rollback_to" || wire == "rollback_previous" ||
         wire == "rollback_rescue";
}

// Replay recorded command lines into a fresh candidate. Opens
// `configure`, sends each line, and LEAVES THE CANDIDATE OPEN: the
// point of a replay is that the operator reads `show diff` and
// decides, not that a macro commits on their behalf.
auto ReplayIntoCandidate(Shell &s,
                         const std::vector<std::string> &lines)
    -> std::string {
  if (s.session.in_configure) {
    return "replay refused: a candidate session is already open — "
           "commit it or `rollback candidate` first, so the replayed "
           "commands land somewhere you can read whole";
  }
  auto opened = WireCall(s, "configure", "configure",
                         RoleGate::AdminOnly, {});
  if (!opened || opened->status == protocol::ResponseStatus::Error) {
    return std::format(
        "replay refused: could not open a candidate ({})",
        opened && opened->error ? opened->error->message
                                : std::string("no answer"));
  }
  std::size_t sent = 0;
  for (const auto &l : lines) {
    auto tokens = Tokenize(l);
    if (tokens.empty()) continue;
    auto parsed = Parse(s.tree, tokens, s.caller.role);
    if (!parsed) {
      return std::format(
          "replay stopped at `{}`: {} — {} line(s) are in the "
          "candidate; `show diff` then commit or rollback",
          l, parsed.error().message, sent);
    }
    if (IsLifecycleVerb(parsed->spec->wire_command)) {
      return std::format(
          "replay stopped at `{}`: a replay may not re-run a commit "
          "or rollback — {} line(s) are in the candidate; `show diff` "
          "then commit or rollback",
          l, sent);
    }
    auto r = Dispatch(s, *parsed);
    if (!r || (r->response && r->response->status ==
                                  protocol::ResponseStatus::Error)) {
      const std::string why =
          !r ? r.error().message
             : (r->response->error ? r->response->error->message
                                   : std::string("refused"));
      return std::format(
          "replay stopped at `{}`: {} — {} line(s) are in the "
          "candidate; `show diff` then commit or rollback",
          l, why, sent);
    }
    sent += 1;
  }
  return std::format(
      "replayed {} line(s) into a fresh candidate — `show diff` to "
      "read it, then commit or `rollback candidate`",
      sent);
}

// -- `history`, `history explore`, `history replay` ------------------
//
// Lifted out of the REPL loop rather than left inline: RunShell is
// already far past the size a reviewer can hold, and a decision taken
// inside it is a decision no test can call.

/// Render the journal as the table an operator reads. Every column is
/// a fact the journal recorded; nothing here is inferred from
/// position.
auto ShowHistoryTable(const History &history,
                      const ParsedCommand &parsed,
                      render::Renderer &renderer) -> void {
  // The table an operator reads. Every column is a fact the
  // journal recorded; nothing here is inferred from position.
  std::size_t take = history.entries.size();
  if (!parsed.args.empty()) {
    try {
      take = std::min<std::size_t>(
          std::stoul(parsed.args[0]), history.entries.size());
    } catch (...) {
      render::RenderError(
          "history", "usage: history [<count>]", "", renderer);
      return;
    }
  }
  render::Table t;
  render::AddColumn(t, "id", render::Align::Right,
                    render::Priority::High);
  render::AddColumn(t, "when", render::Align::Left,
                    render::Priority::Medium);
  render::AddColumn(t, "mode", render::Align::Left,
                    render::Priority::Medium);
  render::AddColumn(t, "commit", render::Align::Left,
                    render::Priority::High);
  render::AddColumn(t, "command", render::Align::Left,
                    render::Priority::High);
  const auto first = history.entries.size() - take;
  for (std::size_t i = first; i < history.entries.size(); ++i) {
    const auto &e = history.entries[i];
    std::string commit = "-";
    render::Semantic commit_sem = render::Semantic::Dim;
    if (e.commit_id) {
      commit = std::format("#{}", *e.commit_id);
      commit_sem = render::Semantic::Emphasis;
    } else if (e.join == CommitJoin::NoCommitProduced) {
      commit = "no commit";
    } else if (e.join == CommitJoin::DaemonGaveNone) {
      commit = "id not given";
    }
    render::AddRow(
        t, {
               render::Cell{std::to_string(e.seq),
                            render::Semantic::Dim},
               render::Cell{e.timestamp, render::Semantic::Dim},
               render::Cell{ModeWord(e.mode),
                            e.mode == HistoryMode::Configure
                                ? render::Semantic::Emphasis
                                : render::Semantic::Info},
               render::Cell{commit, commit_sem},
               render::Cell{e.command,
                            e.redacted
                                ? render::Semantic::Warn
                                : render::Semantic::Info},
           });
  }
  if (history.entries.empty()) {
    std::cout << "  (no history yet)\n";
  } else {
    render::RenderFormatted(t, renderer);
  }
  if (history.memory_only) {
    std::cout << "  history is in memory only for this "
                 "session — nothing is being written\n";
  }
}

/// Open the full-screen browser against this product's commit
/// surface.
auto OpenHistoryExplorer(Shell &s, const History &history,
                         render::Renderer &renderer) -> void {
  // A full-screen browser needs cursor addressing. `dumb` and
  // an unset TERM have none, and drawing anyway paints escape
  // sequences into the operator's scrollback — which is how a
  // serial console session gets ruined by a read-only command.
  // NO_COLOR is deliberately NOT a reason to refuse: the
  // browser draws fine without colour.
  const char *term = std::getenv("TERM");
  const bool addressable =
      term != nullptr && *term != '\0' &&
      std::string_view(term) != "dumb";
  if (!s.caps.is_tty || !addressable) {
    render::RenderError(
        "history",
        "the explorer needs a terminal",
        "pipe-friendly alternatives: `history`, "
        "`show commits`, `show commit <id>`",
        renderer);
    return;
  }
  // Which verbs this product answers with is the ADAPTER's to
  // say. `f` renames all three and has no per-commit diff at
  // all; sending the framework's spelling there would put a
  // daemon's "unknown command" on screen where a diff belongs.
  const auto surface = s.adapter->GetCommitSurface();
  explorer::ExplorerModel model;
  model.entries = history.entries;
  // The commit ORDER is asked of the process that owns it.
  // Nothing here derives it from the history file's own order,
  // which is the order of COMMANDS and not of commits — an
  // operator with two sessions open interleaves the first and
  // not the second.
  if (surface.list_wire.empty()) {
    model.commits_unavailable = true;
  } else if (auto r = WireCall(s, surface.list_path,
                               surface.list_wire,
                               RoleGate::AnyAuthenticated, {});
             r && r->status == protocol::ResponseStatus::Ok) {
    const auto body = ResponseBody(*r);
    if (surface.parse_list) {
      model.commits = surface.parse_list(body);
    } else {
      for (const auto &c : confd::ParseCommitList(body)) {
        model.commits.push_back(explorer::CommitSummary{
            c.id, c.author, c.timestamp});
      }
    }
  } else {
    model.commits_unavailable = true;
  }
  explorer::Backend backend;
  backend.diff = [&s, surface](std::uint64_t id) -> std::string {
    if (surface.diff_wire.empty()) {
      return "this product exposes no per-commit diff verb — "
             "the commit is recorded and its contents are not "
             "something the daemon can be asked for";
    }
    auto r = WireCall(s, surface.diff_path, surface.diff_wire,
                      RoleGate::AnyAuthenticated,
                      {std::to_string(id)});
    if (!r) return "the daemon did not answer";
    if (r->status == protocol::ResponseStatus::Error) {
      return r->error ? r->error->message
                      : std::string("the daemon refused");
    }
    return ResponseBody(*r);
  };
  backend.rollback_to =
      [&s, surface](std::uint64_t id) -> std::string {
    if (surface.rollback_wire.empty()) {
      return "rollback refused: this product exposes no verb "
             "for re-applying a recorded revision";
    }
    auto r = WireCall(s, surface.rollback_path,
                      surface.rollback_wire, RoleGate::AdminOnly,
                      {std::to_string(id)});
    if (!r) return "rollback: the daemon did not answer";
    if (r->status == protocol::ResponseStatus::Error) {
      return std::format("rollback refused: {}",
                         r->error ? r->error->message
                                  : std::string("unknown"));
    }
    return std::format("rolled back to commit #{}", id);
  };
  backend.replay =
      [&s](const std::vector<std::string> &lines) -> std::string {
    return ReplayIntoCandidate(s, lines);
  };
  explorer::RunExplorer(model, backend);
  if (!model.status.empty()) {
    std::cout << "  " << model.status << '\n';
  }
}

/// Re-send a run of recorded lines into a fresh candidate. The
/// scriptable half of the browser's `R`, sharing its code path so a
/// replay tested here is the replay the browser runs.
auto ReplayHistoryRange(Shell &s, const History &history,
                        const ParsedCommand &parsed,
                        render::Renderer &renderer) -> void {
  // The scriptable half of the explorer's `R`. Same code path,
  // so a replay tested here is the replay the browser runs.
  if (parsed.args.empty()) {
    render::RenderError(
        "history", "usage: history replay <from-id> [<to-id>]",
        "ids are the `id` column of `history`", renderer);
    return;
  }
  std::uint64_t from = 0;
  std::uint64_t to = 0;
  try {
    from = std::stoull(parsed.args[0]);
    to = parsed.args.size() > 1 ? std::stoull(parsed.args[1])
                                 : from;
  } catch (...) {
    render::RenderError("history", "ids must be numbers", "",
                        renderer);
    return;
  }
  if (to < from) std::swap(from, to);
  std::vector<std::string> lines;
  std::size_t skipped = 0;
  for (const auto &e : history.entries) {
    if (e.seq < from || e.seq > to) continue;
    if (e.redacted) {
      skipped += 1;
      continue;
    }
    lines.push_back(e.command);
  }
  if (lines.empty()) {
    render::RenderError(
        "history",
        skipped > 0
            ? std::format("all {} entries in {}..{} hold a "
                          "redacted argument",
                          skipped, from, to)
            : std::format("no entries in {}..{}", from, to),
        skipped > 0 ? "the marker is not the value — retype "
                      "those commands"
                    : "",
        renderer);
    return;
  }
  std::cout << "  " << ReplayIntoCandidate(s, lines) << '\n';
  if (skipped > 0) {
    std::cout << std::format(
        "  {} line(s) skipped: a redacted argument cannot be "
        "replayed\n",
        skipped);
  }
}

// Borrow the shell's transport, session, and identity into an engine
// context. The engine threads the session and does the wire work; the
// shell keeps front-end concerns (health, stats, rendering).
auto MakeEngineContext(Shell &s) -> engine::Context {
  engine::Context ctx;
  ctx.tx = s.tx.get();
  ctx.session = &s.session;
  ctx.caller = s.caller;
  return ctx;
}

auto StatusBar(const Shell &s, const render::Theme &theme)
    -> std::string {
  const bool color_ok =
      !s.caps.force_plain &&
      s.caps.colors != render::ColorDepth::None;
  constexpr const char *kReset = "\x1b[0m";
  const auto dim = color_ok ? render::FgAnsi(theme.dim)
                             : std::string();
  const auto good = color_ok ? render::FgAnsi(theme.good)
                              : std::string();
  const auto warn = color_ok ? render::FgAnsi(theme.warn)
                              : std::string();
  const auto bad = color_ok ? render::FgAnsi(theme.bad)
                             : std::string();
  const auto c = [&](const std::string &ansi,
                     const std::string &t) {
    return color_ok ? std::format("{}{}{}", ansi, t, kReset) : t;
  };

  std::vector<std::string> chips;
  // Health chip: green ● when the last round-trip was fast, yellow
  // when slow, red on timeout/failure, dim grey until the first
  // exchange lands.
  if (!s.health.has_response) {
    chips.push_back(c(dim, "◌ waiting"));
  } else if (s.health.status == Shell::Health::Status::Timeout) {
    chips.push_back(c(bad, "⏱ timed out"));
  } else if (s.health.status == Shell::Health::Status::Failed) {
    chips.push_back(c(bad, "✗ transport"));
  } else {
    const auto ms = s.health.last_rtt.count();
    const auto &chip_color =
        ms > 200 ? warn : (ms > 50 ? dim : good);
    chips.push_back(
        c(chip_color, std::format("◉ {}ms", ms)));
  }
  chips.push_back(
      c(dim, std::format("● {} cmds", s.stats.commands)));
  if (s.stats.commits > 0) {
    chips.push_back(
        c(good, std::format("✓ {} commits", s.stats.commits)));
  }
  if (s.stats.errors > 0) {
    chips.push_back(
        c(bad, std::format("✗ {} errors", s.stats.errors)));
  }
  if (s.session.in_configure) {
    chips.push_back(c(warn, "◆ configure"));
  }
  if (s.session.confirm_deadline) {
    chips.push_back(c(warn, "⏱ commit-confirm pending"));
  }

  std::string out;
  for (std::size_t i = 0; i < chips.size(); ++i) {
    if (i > 0) out += c(dim, " · ");
    out += chips[i];
  }
  return out.empty() ? std::string{} : out + "\n";
}

auto PromptFor(const Shell &s, const ProductMetadata &meta,
               const render::Theme &theme) -> std::string {
  const bool color_ok =
      !s.caps.force_plain &&
      s.caps.colors != render::ColorDepth::None;
  const std::string host = s.target_name.empty()
                               ? meta.prompt
                               : s.target_name;
  const char glyph = s.session.in_configure ? '#' : '>';

  if (!color_ok) {
    const std::string prefix =
        s.caller.user.empty()
            ? host
            : std::format("{}@{}", s.caller.user, host);
    return std::format("{}{} ", prefix, glyph);
  }

  // replxx parses ANSI colour escapes in the prompt natively and
  // accounts for them correctly when measuring cursor width, so
  // we emit the raw escapes directly. (Readline needed \x01..\x02
  // wrapping; replxx would render those bytes as printable glyphs
  // and miscount width.)
  constexpr const char *reset = "\x1b[0m";
  const auto user_color = render::FgAnsi(theme.prompt_user);
  const auto at_color = render::FgAnsi(theme.prompt_at);
  const auto host_color = render::FgAnsi(theme.prompt_host);
  // The glyph is the product's colour, bold, when the theme carries
  // one; configure mode is always `warn`.
  const auto mode_color =
      s.session.in_configure ? render::FgAnsi(theme.warn)
      : theme.brand          ? "\x1b[1m" + render::FgAnsi(*theme.brand)
                             : render::FgAnsi(theme.accent);

  std::string prefix;
  if (s.caller.user.empty()) {
    prefix = std::format("{}{}{}", host_color, host, reset);
  } else {
    prefix = std::format("{}{}{}{}@{}{}{}{}", user_color,
                         s.caller.user, reset, at_color, reset,
                         host_color, host, reset);
  }
  return std::format("{} {}{}{} ", prefix, mode_color, glyph,
                     reset);
}

}  // namespace

auto Dispatch(Shell &s, const ParsedCommand &parsed)
    -> std::expected<DispatchResult, Error<ShellError>> {
  DispatchResult out;
  const auto &spec = *parsed.spec;

  if (s.pre_dispatch && s.pre_dispatch(s, parsed)) {
    out.handled_locally = true;
    return out;
  }

  // Framework-local verbs never cross the wire.
  if (spec.wire_command.empty()) {
    out.handled_locally = true;
    if (spec.path == "exit" || spec.path == "quit") {
      // Junos-style two-level exit: inside configure we drop the
      // candidate session and return to operational; the second
      // exit from operational closes the shell.
      if (s.session.in_configure) {
        // Ask the daemon to drop the candidate server-side too, via
        // the same engine path a `rollback candidate` would take.
        // Clear locally regardless of the wire result so exit always
        // leaves operational mode.
        ParsedCommand rb;
        CommandSpec rb_spec;
        rb_spec.path = "rollback candidate";
        rb_spec.wire_command = "rollback";
        rb_spec.requires_session = true;
        rb_spec.role = RoleGate::AdminOnly;
        rb.spec = &rb_spec;
        rb.args = {"candidate"};
        using namespace std::chrono_literals;
        auto ctx = MakeEngineContext(s);
        ctx.timeout = 2s;
        (void)engine::Execute(ctx, rb);
        ClearSession(s.session);
      } else {
        out.exit_shell = true;
      }
      return out;
    }
    // Service control on the local host. Works even when
    // the daemon is unreachable, which is the point —
    // the wire-verb `daemon restart` / `daemon stop`
    // pair can't cover the stopped-daemon case.
    if (spec.path == "daemon start" || spec.path == "daemon status") {
      if (s.locked) {
        return std::unexpected(MakeError(
            ShellError::LoopFailed,
            std::format("`{}` runs systemctl on the host — "
                        "disabled by --locked",
                        spec.path)));
      }
      if (spec.path == "daemon start") {
        int rc = std::system(
            "systemctl --user start hyper-derp");
        std::cout << std::format(
            "  systemctl exited with {}\n",
            WIFEXITED(rc) ? WEXITSTATUS(rc) : -1);
      } else {
        (void)std::system(
            "systemctl --user status hyper-derp "
            "--no-pager");
      }
      return out;
    }
    return out;
  }

  // A near-miss like `set ip` — where `ip` isn't a schema path —
  // otherwise falls through to the generic `set` and gets rejected by
  // the session gate as "requires configure session", hiding the real
  // problem (gap #6). Validate the target path against the schema up
  // front, independent of session state, so the user sees "no such
  // config path" and a pointer to `show schema`.
  if ((spec.wire_command == "set" || spec.wire_command == "delete") &&
      !parsed.args.empty()) {
    const auto &schema = s.adapter->GetSchema();
    // Only enforce when the adapter actually declares a schema. An
    // empty schema means paths aren't known client-side (a minimal
    // adapter, or one whose daemon owns the namespace) — defer to the
    // daemon rather than reject a legitimate path.
    if (!schema.root.fields.empty() &&
        !schema::HasPath(schema, parsed.args[0])) {
      return std::unexpected(MakeError(
          ShellError::LoopFailed,
          std::format("no such config path: {} — see `show schema`",
                      parsed.args[0])));
    }
  }

  // Everything from here — session gating, wire send, and session
  // threading — is the engine's job. The shell only translates the
  // outcome into transport-health chips and its DispatchResult.
  auto ctx = MakeEngineContext(s);
  using namespace std::chrono_literals;
  ctx.timeout = 30s;
  auto outcome = engine::Execute(ctx, parsed);
  if (!outcome) {
    // Pre-wire rejection (session required / no transport); health
    // unchanged since nothing crossed the wire.
    return std::unexpected(
        MakeError(ShellError::LoopFailed, outcome.error().message));
  }

  s.health.last_rtt = outcome->rtt;
  if (outcome->wire == engine::WireStatus::Timeout) {
    s.health.status = Shell::Health::Status::Timeout;
    return std::unexpected(
        MakeError(ShellError::LoopFailed, outcome->error_message));
  }
  if (outcome->wire == engine::WireStatus::Failed) {
    s.health.status = Shell::Health::Status::Failed;
    return std::unexpected(
        MakeError(ShellError::LoopFailed, outcome->error_message));
  }
  s.health.has_response = true;
  s.health.status = Shell::Health::Status::Ok;

  out.response = std::move(outcome->response);
  return out;
}

// -- Capability handshake ----------------------------------

namespace {

// Strip leading whitespace, return the suffix after the
// first `=`. Returns nullopt if no `=` present.
auto SplitKv(const std::string &line)
    -> std::optional<std::pair<std::string, std::string>> {
  auto eq = line.find('=');
  if (eq == std::string::npos) return std::nullopt;
  return std::make_pair(line.substr(0, eq),
                        line.substr(eq + 1));
}

// Pull the whole body (UTF-8 key=value lines) into a
// map keyed by the fully-dotted key.
auto ParseKv(const std::vector<std::uint8_t> &body)
    -> std::unordered_map<std::string, std::string> {
  std::unordered_map<std::string, std::string> m;
  std::string acc;
  auto commit = [&]() {
    if (acc.empty()) return;
    if (auto p = SplitKv(acc)) {
      m.emplace(std::move(p->first), std::move(p->second));
    }
    acc.clear();
  };
  for (auto c : body) {
    if (c == '\n') { commit(); continue; }
    acc.push_back(static_cast<char>(c));
  }
  commit();
  return m;
}

auto RoleFromString(const std::string &s) -> RoleGate {
  if (s == "admin") return RoleGate::AdminOnly;
  if (s == "operator") return RoleGate::OperatorOrAdmin;
  return RoleGate::AnyAuthenticated;
}

// Build CommandSpecs out of the key=value catalog the
// daemon returned. Commands whose `path` collides with a
// locally-registered spec are skipped so framework verbs
// and adapter-local rendering stay authoritative.
auto MergeCatalog(CommandTree &tree,
                   const std::unordered_map<std::string,
                                             std::string>
                       &kv) -> int {
  auto get = [&](const std::string &k) -> std::string {
    auto it = kv.find(k);
    return it == kv.end() ? std::string() : it->second;
  };
  int count = 0;
  try {
    count = std::stoi(get("count"));
  } catch (...) {
    return 0;
  }
  int merged = 0;
  for (int i = 0; i < count; ++i) {
    const auto prefix = std::format("cmd.{}.", i);
    CommandSpec spec;
    spec.path = get(prefix + "path");
    spec.wire_command = get(prefix + "wire");
    spec.help = get(prefix + "help");
    spec.role = RoleFromString(get(prefix + "role"));
    spec.requires_session =
        get(prefix + "requires_session") == "true";
    if (spec.path.empty()) continue;
    if (tree.by_path.contains(spec.path)) continue;

    int arg_count = 0;
    try {
      arg_count = std::stoi(get(prefix + "arg_count"));
    } catch (...) {
      arg_count = 0;
    }
    for (int a = 0; a < arg_count; ++a) {
      const auto ap = std::format(
          "{}arg.{}.", prefix, a);
      ArgSpec arg;
      arg.name = get(ap + "name");
      arg.help = get(ap + "help");
      arg.required = get(ap + "required") == "true";
      spec.args.push_back(std::move(arg));
    }
    (void)Register(tree, spec);
    merged++;
  }
  return merged;
}

// Ask the daemon for its catalog and register anything
// unknown. Silent-fail: an older daemon that doesn't
// implement `describe` just means the tree stays as it
// came from globals + adapter.
auto HandshakeCatalog(Shell &s) -> int {
  if (!s.tx) return 0;
  protocol::Request req;
  req.id = engine::NewRequestId();
  req.command = "describe";
  audit::StampIdentity(s.caller, req.user, req.role);
  auto resp = s.tx->SendRequest(req, std::chrono::seconds(2));
  if (!resp) return 0;
  if (resp->status != protocol::ResponseStatus::Ok) return 0;
  return MergeCatalog(s.tree, ParseKv(resp->data));
}

// The theme a session renders with: the one the user picked, else
// one chosen for the terminal. Shared by the interactive and one-shot
// paths so the two cannot drift apart.
//
// Whichever it is goes through ForDepth: a named theme or a theme
// file is RGB, and on a sixteen-colour terminal its greys come out as
// ANSI colour 8, which half the terminal themes in use draw in the
// background colour.
auto SessionTheme(const Shell &s) -> render::Theme {
  return render::ForDepth(
      s.theme.value_or(
          render::PickTheme(s.caps, render::DetectLightTerminal())),
      s.caps.colors);
}

// Every renderer in a session carries the session's format and theme.
// One-shot once built its own with neither, so `--format json` printed
// a table to the script that asked for JSON.
auto SessionRenderer(const Shell &s, std::ostream &out)
    -> render::Renderer {
  return render::Renderer(
      out, s.caps, s.format.value_or(render::OutputFormat::Table),
      SessionTheme(s));
}

// -- output -----------------------------------------------------------

/// How output longer than the screen is shown in this session.
auto EffectivePager(const Shell &s) -> pager::PagerMode {
  auto mode = s.pager;
  if (!mode) {
    if (const char *env = std::getenv("EINHEIT_PAGER"); env != nullptr) {
      mode = pager::ParsePagerMode(env);
    }
  }
  if (!mode) {
    mode = s.locked ? pager::PagerMode::Builtin : pager::PagerMode::External;
  }
  // $PAGER is a program, and a locked shell runs none.
  if (s.locked && *mode == pager::PagerMode::External) {
    return pager::PagerMode::Builtin;
  }
  return *mode;
}

/// Whether the built-in pager can draw: a terminal both ways, and one
/// that can move its cursor.
auto PagerCanDraw(const Shell &s) -> bool {
  return pager::CanPage(s.caps, std::getenv("TERM"),
                        ::isatty(STDIN_FILENO) != 0);
}

/// Show a command's finished output: in the pager a pipe asked for,
/// else the way `mode` says long output is shown.
auto ShowOutput(const Shell &s, const std::string &text,
                pager::PagerMode mode, const pipes::Filter *asked)
    -> void {
  if (asked != nullptr) {
    // `more` with less than a screen prints it, as more does; `less`
    // opens whatever it is given, as less does.
    const bool more_fits = asked->kind == pipes::FilterKind::More &&
                           !render::ShouldPage(text, s.caps);
    if (PagerCanDraw(s) && !more_fits) {
      std::cout << std::flush;
      pager::RunPager(text, s.caps, SessionTheme(s), asked->chop,
                      asked->kind == pipes::FilterKind::More);
    } else {
      std::cout << text << std::flush;
    }
    return;
  }
  switch (mode) {
    case pager::PagerMode::External:
      render::Flush(text, s.caps, /*allow_pager=*/!s.locked);
      return;
    case pager::PagerMode::Builtin:
      if (render::ShouldPage(text, s.caps) && PagerCanDraw(s)) {
        std::cout << std::flush;
        pager::RunPager(text, s.caps, SessionTheme(s), /*chop=*/false,
                        /*quit_at_end=*/false);
        return;
      }
      std::cout << text;
      return;
    case pager::PagerMode::Off:
    default:
      std::cout << text;
      return;
  }
}

/// What Tab offers before any `|`: the next command word or schema
/// path, and the values the command's argument can take (its
/// `choices`, and what the product adds through CompleteArg).
auto Completions(const Shell &s, const std::vector<std::string> &preceding,
                 const std::string &partial) -> std::vector<std::string> {
  auto out = SuggestCompletions(s.tree, s.adapter->GetSchema(), preceding,
                                partial);
  const ProductAdapter *adapter = s.adapter.get();
  auto values = ArgCompletions(
      s.tree, preceding, partial,
      [adapter](const CommandSpec &spec,
                const std::vector<std::string> &args,
                std::string_view word) {
        return adapter->CompleteArg(spec, args, word);
      });
  out.insert(out.end(), values.begin(), values.end());
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

/// How grep marks what it matched: reversed, in the theme's `warn`.
auto MatchHighlight(const Shell &s) -> pipes::Highlight {
  if (s.caps.force_plain || s.caps.colors == render::ColorDepth::None) {
    return {};
  }
  return {render::FgAnsi(SessionTheme(s).warn) + "\x1b[7m", "\x1b[0m"};
}

/// Everything a command prints while this is alive goes to a buffer,
/// with its structural lines marked (render/line_marks.h). When it
/// goes, the buffer is put through the filters and shown.
///
/// Scoped rather than called, because the shell's loop leaves a
/// command by `continue` from a dozen places, and every one of them
/// has to show what the pipe caught, an error included.
class PipeCapture {
 public:
  PipeCapture(const Shell &s, std::vector<pipes::Filter> filters,
              pager::PagerMode auto_pager)
      : s_(s),
        filters_(std::move(filters)),
        auto_pager_(auto_pager),
        previous_(std::cout.rdbuf(buf_.rdbuf())),
        marks_(render::SetLineMarks(true)) {}
  ~PipeCapture() {
    Suspend();
    try {
      auto lines = pipes::SplitOutput(buf_.str());
      const auto highlight = MatchHighlight(s_);
      for (const auto &f : filters_) {
        lines = pipes::Apply(f, std::move(lines), highlight);
      }
      ShowOutput(s_, pipes::JoinOutput(lines), auto_pager_,
                 pipes::PagerStage(filters_));
    } catch (const std::exception &e) {
      std::cerr << std::format("pipe: {}\n", e.what());
    } catch (...) {
      std::cerr << "pipe: the output was lost\n";
    }
  }
  PipeCapture(const PipeCapture &) = delete;
  auto operator=(const PipeCapture &) -> PipeCapture & = delete;

  /// Give the terminal back for a question the operator has to see
  /// and answer (the shell's retry prompt), not the pipe.
  auto Suspend() -> void {
    std::cout.flush();
    std::cout.rdbuf(previous_);
    render::SetLineMarks(marks_);
  }
  /// Capture again after Suspend().
  auto Resume() -> void {
    std::cout.flush();
    std::cout.rdbuf(buf_.rdbuf());
    render::SetLineMarks(true);
  }

 private:
  const Shell &s_;
  std::vector<pipes::Filter> filters_;
  pager::PagerMode auto_pager_;
  std::ostringstream buf_;
  std::streambuf *previous_;
  bool marks_;
};

/// Why a command's output cannot be piped, or nullopt.
auto PipeRefusal(const CommandSpec &spec) -> std::optional<std::string> {
  if (!spec.interactive) return std::nullopt;
  return std::format(
      "`{}` takes the whole terminal, so there is no output to "
      "filter; run it without the |",
      spec.path);
}

// -- help -------------------------------------------------------------

/// What help text is laid out for in this session.
auto HelpLayout(const Shell &s) -> help::Layout {
  help::Layout layout;
  layout.width = s.caps.width > 0 ? s.caps.width : 80;
  layout.unicode = s.caps.unicode;
  layout.caller = s.caller.role;
  return layout;
}

/// Why `help` had nothing to show.
struct HelpRefusal {
  std::string message;
  std::string hint;
};

/// Run `help <words>` into `renderer`. Shared by the interactive
/// shell and one-shot, because it is pure output: `einheit help set`
/// from a script or over ssh is as good a question as at the prompt.
///
/// A machine format (`--format json`) gets rows, not prose: the index
/// of every command for `help` and `help all`, and of the commands
/// the words matched otherwise.
/// @returns The refusal when nothing starts with the words.
auto RunHelp(const Shell &s, const std::vector<std::string> &words,
             render::Renderer &renderer) -> std::optional<HelpRefusal> {
  const auto groups = s.adapter ? s.adapter->HelpGroups()
                                : std::vector<help::Group>{};
  const auto answer = help::Resolve(s.tree, groups, words, HelpLayout(s));
  if (answer.kind == help::Kind::NoMatch) {
    return HelpRefusal{answer.message, answer.hint};
  }
  if (renderer.Format() != render::OutputFormat::Table) {
    if (answer.matches.empty()) {
      render::RenderFormatted(BuildHelpIndex(s.tree), renderer);
      return std::nullopt;
    }
    CommandTree matched;
    for (const auto *spec : answer.matches) {
      (void)Register(matched, *spec);
    }
    render::RenderFormatted(BuildHelpIndex(matched), renderer);
    return std::nullopt;
  }
  if (answer.kind == help::Kind::Index) {
    render::RenderFormatted(BuildHelpIndex(s.tree), renderer);
    return std::nullopt;
  }
  renderer.Out() << help::Paint(answer.lines, renderer.GetTheme(),
                                renderer.Caps());
  return std::nullopt;
}

// -- watch ------------------------------------------------------------
//
// `watch` had two lies in it. It printed "Ctrl-C to abort early" while
// the interactive shell's SIGINT shield swallowed the signal, so the
// only way out was to sit through the window; and the window was ten
// seconds, which is shorter than the time between plugging a board in
// and its first DHCP request. Both are fixed here: Ctrl-C is routed to
// a stop flag for the duration of the watch, and the window is the
// caller's to choose.

/// Where a watch-scoped SIGINT lands. A pointer rather than a flag so
/// nothing outside an active watch is disturbed.
std::atomic<bool> *g_watch_stop = nullptr;

/// Route SIGINT to the running watch loop's stop flag, and put the
/// previous disposition back afterwards. Storing to a lock-free
/// atomic is async-signal-safe.
class ScopedWatchInterrupt {
 public:
  explicit ScopedWatchInterrupt(std::atomic<bool> *stop) {
    g_watch_stop = stop;
    struct sigaction act {};
    act.sa_handler = [](int) {
      if (g_watch_stop != nullptr) g_watch_stop->store(true);
    };
    // Deliberately no SA_RESTART: the handler should also break a
    // blocking read rather than have it resume.
    act.sa_flags = 0;
    ::sigaction(SIGINT, &act, &prev_);
  }
  ~ScopedWatchInterrupt() {
    ::sigaction(SIGINT, &prev_, nullptr);
    g_watch_stop = nullptr;
  }
  ScopedWatchInterrupt(const ScopedWatchInterrupt &) = delete;
  auto operator=(const ScopedWatchInterrupt &)
      -> ScopedWatchInterrupt & = delete;

 private:
  struct sigaction prev_ {};
};

/// Parse `30s`, `5m`, `2h` or a bare number of seconds. `0` means "no
/// limit", which is what an operator waiting for hardware wants.
auto ParseWatchWindow(const std::string &tok)
    -> std::optional<std::chrono::milliseconds> {
  if (tok.empty()) return std::nullopt;
  std::size_t digits = 0;
  while (digits < tok.size() &&
         std::isdigit(static_cast<unsigned char>(tok[digits])) != 0) {
    ++digits;
  }
  if (digits == 0) return std::nullopt;
  const auto suffix = tok.substr(digits);
  long long mult = 1;
  if (suffix.empty() || suffix == "s") {
    mult = 1;
  } else if (suffix == "m") {
    mult = 60;
  } else if (suffix == "h") {
    mult = 3600;
  } else {
    return std::nullopt;
  }
  long long value = 0;
  try {
    value = std::stoll(tok.substr(0, digits));
  } catch (const std::exception &) {
    return std::nullopt;
  }
  return std::chrono::milliseconds(value * mult * 1000);
}

/// Run `watch <command...> [window]`. Shared by the interactive shell
/// and one-shot invocations so `einheit-f watch show leases` over SSH
/// behaves the same as typing it at the prompt.
auto RunWatchCommand(Shell &s, const std::vector<std::string> &args,
                     render::Renderer &renderer)
    -> std::expected<void, std::string> {
  if (args.empty()) {
    return std::unexpected(
        "usage: watch <command...> [window] — e.g. "
        "`watch show leases 5m`");
  }
  auto tokens = args;
  // A trailing duration is the window; anything else is part of the
  // command. `watch show log 20` is ambiguous by construction, so the
  // duration is only taken when what is left still names a command.
  std::optional<std::chrono::milliseconds> window;
  if (tokens.size() > 1) {
    if (auto parsed = ParseWatchWindow(tokens.back()); parsed) {
      std::string shorter;
      for (std::size_t i = 0; i + 1 < tokens.size(); ++i) {
        if (i > 0) shorter += ' ';
        shorter += tokens[i];
      }
      if (s.tree.by_path.count(shorter) != 0) {
        window = *parsed;
        tokens.pop_back();
      }
    }
  }

  std::string inner_path;
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    if (i > 0) inner_path += ' ';
    inner_path += tokens[i];
  }
  auto it = s.tree.by_path.find(inner_path);
  if (it == s.tree.by_path.end()) {
    return std::unexpected(
        std::format("no such command '{}'", inner_path));
  }

  // No window given: run until interrupted when there is somebody at
  // the terminal to interrupt it, and a bounded one otherwise so a
  // scripted `watch` cannot hang a pipeline forever.
  const auto effective =
      window.value_or(s.caps.is_tty ? std::chrono::milliseconds(0)
                                    : std::chrono::milliseconds(30'000));

  watch::WatchContext wctx;
  wctx.tx = s.tx.get();
  wctx.adapter = s.adapter.get();
  wctx.spec = &it->second;
  wctx.renderer = &renderer;
  std::atomic<bool> stop{false};
  ScopedWatchInterrupt interrupt(&stop);
  std::cerr << std::format(
      "watching `{}` — {}. Ctrl-C to stop.\n", inner_path,
      effective.count() == 0
          ? std::string("no time limit")
          : std::format("{}s window", effective.count() / 1000));
  auto r = watch::RunWatch(wctx, stop, effective);
  if (!r) return std::unexpected(r.error().message);
  std::cerr << std::format("  watch ended — {} events\n", *r);
  return {};
}

}  // namespace

// Interactive-shell SIGINT semantics (bash-like), scoped RAII:
// Ctrl-C during a running command must interrupt the command's
// children, never the shell itself. A no-op HANDLER (not SIG_IGN)
// is deliberate: handlers reset to default across exec, so spawned
// children (ping, pager, shell escape) stay interruptible while
// this process survives. Restored on destruction for oneshot /
// embedding callers.
class ScopedSigintShield {
 public:
  ScopedSigintShield() {
    struct sigaction act {};
    act.sa_handler = [](int) {};
    act.sa_flags = SA_RESTART;
    ::sigaction(SIGINT, &act, &prev_);
  }
  ~ScopedSigintShield() { ::sigaction(SIGINT, &prev_, nullptr); }
  ScopedSigintShield(const ScopedSigintShield &) = delete;
  auto operator=(const ScopedSigintShield &)
      -> ScopedSigintShield & = delete;

 private:
  struct sigaction prev_ {};
};

auto RunShell(Shell &s) -> std::expected<void, Error<ShellError>> {
  if (!s.tx || !s.adapter) {
    return std::unexpected(MakeError(
        ShellError::TransportUnavailable, "shell not initialised"));
  }
  ScopedSigintShield sigint_shield;
  if (s.caller.user.empty()) {
    auto caller = auth::ResolveLocal();
    if (!caller) {
      return std::unexpected(
          MakeError(ShellError::LoopFailed, caller.error().message));
    }
    s.caller = *caller;
  }

  // Pull the daemon's command catalog. Anything not
  // already registered by the framework or the adapter
  // gets added to the tree so a daemon that learned a
  // new verb is immediately visible.
  const int merged = HandshakeCatalog(s);
  if (std::getenv("EINHEIT_HANDSHAKE_VERBOSE")) {
    std::cerr << std::format(
        "  handshake: merged {} new commands from daemon "
        "catalog\n",
        merged);
  }

  const auto meta = s.adapter->Metadata();

  render::BannerInfo binfo;
  binfo.product_name = meta.display_name.empty() ? meta.id
                                                 : meta.display_name;
  binfo.adapter_name = meta.id;
  binfo.version = meta.version;
  binfo.learning_mode = s.learning_mode;
  binfo.locked = s.locked;
  binfo.target_name = s.target_name;
  binfo.tip = render::PickTip();
  const auto theme = SessionTheme(s);
  std::cout << render::Banner(binfo, s.caps, theme);

  // The single most-reported "broken CLI" is no CLI bug at all:
  // `ssh host einheit` without -t gives the session no terminal,
  // so colour, completion and line editing are rightly off (script
  // mode) and Ctrl-C belongs to the local ssh. Say so once instead
  // of letting the operator diagnose it from symptoms. On stderr:
  // scripted/piped stdout stays clean.
  if (::isatty(STDIN_FILENO) == 0 || ::isatty(STDOUT_FILENO) == 0) {
    std::cerr << "  note: no terminal on this session — colour, "
                 "tab completion and line\n"
                 "  editing are off. For interactive use "
                 "reconnect with `ssh -t ...`.\n\n";
  }

  // Mini tutorial in learning mode — gives first-time users a
  // concrete path to try. Uses theme colours so it matches the
  // rest of the shell chrome.
  if (s.learning_mode) {
    const bool colorful =
        !s.caps.force_plain &&
        s.caps.colors != render::ColorDepth::None;
    constexpr const char *kReset = "\x1b[0m";
    const auto dim = colorful ? render::FgAnsi(theme.dim)
                               : std::string();
    const auto accent = colorful ? render::FgAnsi(theme.accent)
                                  : std::string();
    const auto c = [&](const std::string &ansi,
                       const std::string &t) {
      return colorful ? std::format("{}{}{}", ansi, t, kReset) : t;
    };
    std::cout << c(dim, "try:  ") << c(accent, "show schema")
              << c(dim, "  →  ") << c(accent, "configure")
              << c(dim, "  →  ")
              << c(accent, "set hostname demo")
              << c(dim, "  →  ") << c(accent, "commit")
              << "\n\n";
  }

  s.stats.start = std::chrono::steady_clock::now();

  render::Renderer renderer = SessionRenderer(s, std::cout);

  // Best-effort history load; absence of a backing file is fine.
  // In locked mode keep history strictly in-memory so a sandboxed
  // shell can't write under /var/lib/einheit/users/...
  History history;
  if (!s.locked) {
    // EINHEIT_HISTORY_DIR relocates the per-user journal. It exists
    // so a test harness (and a product staging an image) can drive a
    // real shell without writing under /var/lib/einheit — and it is
    // ignored in locked mode, where the whole point is that the
    // sandbox picks the paths, not the environment it was handed.
    const char *base = std::getenv("EINHEIT_HISTORY_DIR");
    auto h = base != nullptr ? Load(s.caller.user, base)
                             : Load(s.caller.user);
    if (h) {
      history = *h;
    } else {
      std::cerr << std::format("history: {}\n", h.error().message);
    }
  } else {
    history.memory_only = true;
  }
  const std::string history_session = NewSessionId();
  // Say it once, at startup, rather than silently: a torn tail means
  // the box lost power mid-command and the operator's last line is
  // not in the file. Finding that out later, from a gap, is worse.
  if (history.truncated_tail || history.malformed_records > 0) {
    std::cerr << std::format(
        "history: {} unreadable record(s){} in {}\n",
        history.malformed_records,
        history.truncated_tail
            ? ", and the file ends mid-record (the box lost power "
              "while a command was being recorded)"
            : "",
        history.path);
  }
  // A history file the line editor cannot search is a file the
  // operator can only `cat`. Seed replxx so Ctrl-R and the arrows
  // reach previous sessions.
  bool history_write_warned = false;

  // Macro recording state (separate from --record). Per-user
  // macro files live under ~/.einheit/macros/<name>.einheit.
  std::unique_ptr<std::ofstream> macro_recording;
  std::string macro_recording_name;
  const std::string macros_dir = [] {
    if (const char *home = std::getenv("HOME"); home) {
      return std::format("{}/.einheit/macros", home);
    }
    return std::string{};
  }();
  const auto macro_path = [&](const std::string &name) {
    return std::format("{}/{}.einheit", macros_dir, name);
  };

  // Optional recording file. Every accepted command lands here,
  // one per line, so `einheit --replay file` (or piping the file
  // back as stdin) re-runs the same session. main.cc already
  // refuses --record / --replay in locked mode; this defense-in-
  // depth check keeps any callers that bypass main from writing.
  std::unique_ptr<std::ofstream> record;
  if (!s.locked && !s.record_path.empty()) {
    std::filesystem::create_directories(
        std::filesystem::path(s.record_path).parent_path());
    record = std::make_unique<std::ofstream>(s.record_path,
                                             std::ios::trunc);
    if (!record->is_open()) {
      std::cerr << std::format(
          "record: could not open {}\n", s.record_path);
      record.reset();
    } else {
      *record << std::format(
          "# einheit session recording — {} commands follow\n",
          s.caller.user);
    }
  }

  // Merge legacy k=v aliases with the YAML file at
  // ~/.einheit/aliases.yaml (if present). YAML wins on conflict.
  // Locked mode: skip the legacy on-disk alias file entirely (it
  // sits under /var/lib/einheit/users/<user>/) and refuse `include:`
  // chains in the per-user YAML.
  Aliases aliases;
  if (!s.locked) {
    if (auto a = LoadAliases(s.caller.user); a) aliases = *a;
  }
  // Locked: no alias file at all. A locked CLI may run as another
  // user's HOME (a web terminal runs as root), and an alias is a line
  // the CLI runs.
  if (const auto yaml_path = s.locked ? std::string() : DefaultYamlPath();
      !yaml_path.empty()) {
    if (std::filesystem::exists(yaml_path)) {
      if (auto y = LoadAliasesYaml(yaml_path,
                                   /*allow_includes=*/!s.locked);
          y) {
        MergeAliases(aliases, *y);
      } else {
        // Surface YAML parse errors — silent failure here bit us
        // in a previous bug where the file was in the wrong HOME.
        std::cerr << std::format("alias: {} ({})\n",
                                 y.error().message, yaml_path);
      }
    }
  }

  // replxx colours its menus and its hint itself, so it needs the
  // caps verdict: whether to colour at all, and how deep.
  auto reader = NewLineReader(s.caps, SessionTheme(s));
  reader->SeedHistory(CommandLines(history));
  reader->SetCompletion(
      [&](const std::vector<std::string> &preceding,
          const std::string &partial) -> std::vector<std::string> {
        // After a |, the words are a filter's (pipes.h).
        if (const auto at = pipes::StageStart(preceding); at) {
          std::vector<std::string> out;
          for (auto &[name, _] : pipes::Completions(
                   {preceding.begin() + static_cast<long>(*at),
                    preceding.end()},
                   partial)) {
            out.push_back(std::move(name));
          }
          return out;
        }
        return Completions(s, preceding, partial);
      });
  reader->SetHelp(
      [&](const std::vector<std::string> &preceding,
          const std::string &partial)
          -> std::vector<HelpCandidate> {
        if (const auto at = pipes::StageStart(preceding); at) {
          std::vector<HelpCandidate> out;
          for (auto &[name, help] : pipes::Completions(
                   {preceding.begin() + static_cast<long>(*at),
                    preceding.end()},
                   partial)) {
            out.push_back(HelpCandidate{std::move(name), std::move(help)});
          }
          return out;
        }
        auto names = Completions(s, preceding, partial);
        std::vector<HelpCandidate> out;
        out.reserve(names.size());
        for (const auto &name : names) {
          HelpCandidate c;
          c.name = name;
          std::string full_path;
          for (const auto &p : preceding) {
            if (!full_path.empty()) full_path += ' ';
            full_path += p;
          }
          if (!full_path.empty()) full_path += ' ';
          full_path += name;
          // One line, the same one `help` lists the command with: a
          // whole help paragraph here wrapped under the names.
          std::size_t under = 0;
          for (const auto &[path, spec] : s.tree.by_path) {
            if (path.rfind(full_path + " ", 0) == 0) ++under;
          }
          auto it = s.tree.by_path.find(full_path);
          if (it != s.tree.by_path.end()) {
            c.help = help::Brief(it->second);
            if (under > 0) c.help += std::format(" (+{} more)", under);
          } else if (under > 0) {
            c.help = std::format("{} commands, `help {}`", under,
                                 full_path);
          }
          out.push_back(std::move(c));
        }
        return out;
      });
  // `?` on an empty line is `help`: one answer to both.
  reader->SetOverview([&]() -> std::string {
    return help::Paint(
        help::Overview(s.tree, s.adapter->HelpGroups(), HelpLayout(s)),
        theme, s.caps);
  });

  while (true) {
   // Per-command safety net: no bug in any command handler or
   // renderer may crash the CLI. A thrown exception becomes an
   // error line and the shell keeps running. `break`/`continue`
   // pass through a try unaffected; only throws reach the catch.
   try {
    // Status bar is its own line above the prompt so the reader
    // doesn't see an embedded newline in its prompt. Opt-in via
    // --status-bar or the in-shell `statusbar on` command.
    if (s.show_status_bar) {
      if (const auto status = StatusBar(s, theme);
          !status.empty()) {
        std::cout << status << std::flush;
      }
    }
    auto raw = reader->ReadLine(PromptFor(s, meta, theme));
    if (!raw) break;
    // Comment lines let recorded session files carry annotations.
    if (!raw->empty() && (*raw)[0] == '#') continue;

    // History expansion: `!!` reruns the last entry, `!N` reruns the
    // entry with SEQUENCE number N — the number `history` prints, not
    // a position in this session's window, so the same `!N` means the
    // same command tomorrow — and `!prefix` reruns the most recent
    // entry starting with `prefix`. Failure falls back to the literal
    // input. Implemented against our own History since replxx doesn't
    // expose bash-style expansion.
    //
    // An entry holding a redaction marker is NOT expandable: `!42`
    // onto `set admin.password <redacted>` would send the marker as
    // the password. Refused with a sentence rather than run.
    std::string expanded = *raw;
    if (expanded.size() >= 2 && expanded[0] == '!' &&
        !history.entries.empty()) {
      const auto rest = expanded.substr(1);
      const HistoryEntry *hit = nullptr;
      if (rest == "!") {
        hit = &history.entries.back();
      } else if (rest.find_first_not_of("0123456789") ==
                 std::string::npos) {
        try {
          const auto n = std::stoull(rest);
          for (const auto &e : history.entries) {
            if (e.seq == n) {
              hit = &e;
              break;
            }
          }
        } catch (...) {
        }
      } else {
        for (auto it = history.entries.rbegin();
             it != history.entries.rend(); ++it) {
          if (it->command.rfind(rest, 0) == 0) {
            hit = &*it;
            break;
          }
        }
      }
      if (hit != nullptr && hit->redacted) {
        render::RenderError(
            "history",
            std::format("entry {} had an argument redacted at capture",
                        hit->seq),
            "the marker is not the value — retype the command",
            renderer);
        continue;
      }
      if (hit != nullptr) {
        expanded = hit->command;
        std::cout << expanded << '\n';
      }
    }

    const auto line = Expand(aliases, expanded);
    if (line.empty()) continue;
    // Record the command about to run so that if a handler or renderer
    // faults, the crash log names the exact input that triggered it
    // (the s5 `set i<tab>` diagnosis).
    signals::SetLastCommand(line);

    // Output pipes (pipes.h). Split here, before anything reads the
    // command's words: the command is what comes before the first |.
    // A line that is wrong as a pipeline is still recorded below, so
    // the operator can fetch it back and fix it.
    const auto pipeline =
        pipes::AsksAboutPipes(line)
            ? std::expected<pipes::Pipeline, Error<pipes::PipeError>>(
                  pipes::Pipeline{.command = "help pipes"})
            : pipes::Split(line);
    auto tokens = Tokenize(pipeline ? pipeline->command : line);

    // REDACTION HAPPENS HERE, before anything records the line —
    // the line editor's own in-memory history included. Everything
    // downstream of this point that persists text uses `recorded`;
    // only the dispatch below sees the real argument. A secret that
    // reaches replxx is a secret one Ctrl-R away from whoever sits
    // down at this console next, and a secret that reaches the
    // journal is on the disk of an audited box forever.
    const auto redaction =
        RedactTokens(s.tree, s.adapter->GetSchema(), tokens);
    // When nothing was replaced, keep the operator's own spacing:
    // the token join is only needed where a token changed.
    const std::string recorded =
        !redaction.redacted ? line
        : pipeline && !pipeline->tail.empty()
            ? redaction.line + " " + pipeline->tail
            : redaction.line;

    reader->AddHistory(recorded);
    if (record) {
      *record << recorded << '\n';
      record->flush();
    }
    // Macro recording captures every line except the macro control
    // verbs themselves, so the saved file doesn't include its own
    // begin/end instructions. A macro is a file on the disk like any
    // other, so it gets the redacted text too — a macro that replays
    // a password is a password stored in ~/.einheit/macros.
    if (macro_recording && !line.starts_with("macro ")) {
      *macro_recording << recorded << '\n';
      macro_recording->flush();
    }

    // The journal entry is written BEFORE dispatch, not after. A
    // command that takes the box down is exactly the command whose
    // record matters most, and an entry appended on the way back is
    // the entry that never gets written.
    HistoryEntry hist_entry;
    hist_entry.session = history_session;
    hist_entry.mode = s.session.in_configure
                          ? HistoryMode::Configure
                          : HistoryMode::Operational;
    hist_entry.command = recorded;
    hist_entry.redacted = redaction.redacted;
    std::uint64_t hist_seq = 0;
    if (auto appended = AppendEntry(history, std::move(hist_entry));
        appended) {
      hist_seq = *appended;
    } else if (!history_write_warned) {
      // Say it once. A history that stopped being durable is worth
      // one line; it is not worth one line per command.
      history_write_warned = true;
      std::cerr << std::format("history: not recording — {}\n",
                               appended.error().message);
    }

    // `time <cmd>` prefix — strip it, wrap the dispatch with a
    // wall-clock timer and print the total at the end.
    bool time_it = false;
    if (tokens.size() >= 2 && tokens.front() == "time") {
      time_it = true;
      tokens.erase(tokens.begin());
    }
    const auto cmd_start = std::chrono::steady_clock::now();

    if (!pipeline) {
      s.stats.errors += 1;
      render::RenderError("pipe", pipeline.error().message,
                          "`help pipes` lists the filters", renderer);
      continue;
    }
    auto filters = pipes::CompileAll(pipeline->stages);
    if (!filters) {
      s.stats.errors += 1;
      render::RenderError("pipe", filters.error().message,
                          "`help pipes` lists the filters", renderer);
      continue;
    }

    auto parsed = Parse(s.tree, tokens, s.caller.role);
    if (!parsed) {
      s.stats.errors += 1;
      std::string msg = parsed.error().message;
      std::string hint;
      if (const auto pos = msg.find(" — ");
          pos != std::string::npos) {
        hint = msg.substr(pos + 5);
        msg = msg.substr(0, pos);
      }
      render::RenderError("parse", msg, hint, renderer);
      continue;
    }

    // Locked: the shell's own commands that reach outside the CLI
    // (locked_policy.h).
    if (s.locked) {
      if (auto why = LockedRefusal(parsed->spec->path, parsed->args)) {
        render::RenderError(parsed->spec->path, *why, "", renderer);
        continue;
      }
    }
    if (!filters->empty()) {
      if (auto why = PipeRefusal(*parsed->spec)) {
        s.stats.errors += 1;
        render::RenderError("pipe", *why, "", renderer);
        continue;
      }
    }

    // Destructive verbs get a yellow confirmation prompt.
    // TODO(framework): this hardcoded path list should be a
    // `CommandSpec::confirm` flag — as it stands a product cannot mark
    // its own verbs destructive, and the equally destructive
    // `rollback to <id>` is missing here for no better reason than
    // nobody having added it.
    if (parsed->spec->path == "rollback previous" ||
        parsed->spec->path == "rollback rescue" ||
        parsed->spec->path == "shell" ||
        parsed->spec->path == "delete" ||
        parsed->spec->path == "daemon restart" ||
        parsed->spec->path == "daemon stop") {
      const auto msg =
          std::format("about to run `{}` — this cannot be undone.",
                      parsed->spec->path);
      if (!render::ConfirmPrompt(msg, std::cout, std::cin,
                                 s.caps)) {
        std::cout << "  cancelled.\n";
        continue;
      }
    }

    // From here on, what the command prints is the pipe's to show.
    // Before Dispatch, as in RunOneshot: a product's pre-dispatch hook
    // runs inside it and has to be able to tell that its line is piped
    // (render::LineMarksOn()), to refuse what a pipe cannot show.
    std::optional<PipeCapture> capture;
    if (!filters->empty()) {
      capture.emplace(s, std::move(*filters), EffectivePager(s));
    }
    auto result = Dispatch(s, *parsed);
    // Retry-on-timeout: if the transport timed out, offer one
    // interactive retry. Only prompts for prefix `Timeout` hints —
    // other transport failures (auth, codec) are not retryable.
    if (!result &&
        s.health.status == Shell::Health::Status::Timeout) {
      // The question is the operator's to answer, so it is asked at
      // the terminal and not caught by the pipe.
      if (capture) capture->Suspend();
      const bool retry = render::ConfirmPrompt(
          "request timed out — retry with the same command?", std::cout,
          std::cin, s.caps);
      if (capture) capture->Resume();
      if (retry) result = Dispatch(s, *parsed);
    }
    const auto auto_pager =
        capture ? pager::PagerMode::Off : EffectivePager(s);
    if (result) {
      // The commit join. The id comes out of the daemon's own reply
      // to this very command and from nowhere else — not from a
      // count, not from the newest commit, not from `id + 1`. When
      // the reply carries none, the entry says which KIND of none it
      // was rather than being left to look like a command that
      // changed nothing.
      if (parsed->spec->produces_commit) {
        if (!result->response ||
            result->response->status ==
                protocol::ResponseStatus::Error) {
          (void)AmendOutcome(history, hist_seq,
                             CommitJoin::NoCommitProduced,
                             std::nullopt);
        } else if (const auto id =
                       confd::CommitIdOf(*result->response);
                   id) {
          (void)AmendOutcome(history, hist_seq, CommitJoin::Recorded,
                             *id);
        } else {
          (void)AmendOutcome(history, hist_seq,
                             CommitJoin::DaemonGaveNone, std::nullopt);
        }
      }
      s.stats.commands += 1;
      if (parsed->spec->wire_command == "commit" &&
          result->response &&
          result->response->status == protocol::ResponseStatus::Ok) {
        s.stats.commits += 1;
      } else if ((parsed->spec->wire_command == "rollback" ||
                  parsed->spec->wire_command ==
                      "rollback_previous") &&
                 result->response &&
                 result->response->status ==
                     protocol::ResponseStatus::Ok) {
        s.stats.rollbacks += 1;
      }
      if (result->response &&
          result->response->status ==
              protocol::ResponseStatus::Error) {
        s.stats.errors += 1;
      }
    }
    if (!result) {
      // A commit rejected BEFORE the wire — no session, no transport,
      // role refused — produced no commit just as surely as one the
      // daemon turned down. Recording only the daemon's refusals
      // would leave the pre-wire ones looking like commands that were
      // never capable of committing.
      if (parsed->spec->produces_commit) {
        (void)AmendOutcome(history, hist_seq,
                           CommitJoin::NoCommitProduced, std::nullopt);
      }
      s.stats.errors += 1;
      render::RenderError("dispatch", result.error().message, "",
                          renderer);
      continue;
    }
    if (result->exit_shell) break;
    if (result->handled_locally) {
      if (parsed->spec->path == "help" ||
          parsed->spec->path == "?") {
        // Buffered like a daemon's answer, so that `help all` and a
        // long `help show` go through the pager and not off the top.
        std::ostringstream buf;
        render::Renderer buffered(buf, s.caps, renderer.Format(),
                                  renderer.GetTheme());
        if (const auto refusal = RunHelp(s, parsed->args, buffered);
            refusal) {
          render::RenderError("help", refusal->message, refusal->hint,
                              renderer);
        } else {
          ShowOutput(s, buf.str(), auto_pager, nullptr);
        }
      } else if (parsed->spec->path == "show schema") {
        const std::string prefix =
            parsed->args.empty() ? "" : parsed->args[0];
        auto tbl =
            schema::BuildSchema(s.adapter->GetSchema(), prefix);
        render::RenderFormatted(tbl, renderer);
      } else if (parsed->spec->path == "explain") {
        if (parsed->args.empty()) {
          render::RenderError("explain",
                              "usage: explain <command-path>", "",
                              renderer);
        } else {
          std::string target;
          for (std::size_t i = 0; i < parsed->args.size(); ++i) {
            if (i > 0) target += ' ';
            target += parsed->args[i];
          }
          auto it = s.tree.by_path.find(target);
          if (it == s.tree.by_path.end()) {
            render::RenderError(
                "explain",
                std::format("no such command '{}'", target), "",
                renderer);
          } else {
            const auto &sp = it->second;
            render::Table t;
            render::AddColumn(t, "field", render::Align::Left,
                              render::Priority::High);
            render::AddColumn(t, "value", render::Align::Left,
                              render::Priority::High);
            const auto add = [&](const std::string &k,
                                 const std::string &v,
                                 render::Semantic sem =
                                     render::Semantic::Default) {
              render::AddRow(t, {
                  render::Cell{k, render::Semantic::Emphasis},
                  render::Cell{v, sem},
              });
            };
            add("path", sp.path, render::Semantic::Info);
            add("wire_command",
                sp.wire_command.empty() ? "<framework-local>"
                                         : sp.wire_command,
                sp.wire_command.empty() ? render::Semantic::Dim
                                         : render::Semantic::Good);
            add("role",
                sp.role == RoleGate::AdminOnly         ? "admin"
                : sp.role == RoleGate::OperatorOrAdmin ? "operator"
                                                       : "any",
                sp.role == RoleGate::AdminOnly
                    ? render::Semantic::Warn
                    : render::Semantic::Dim);
            add("requires_session",
                sp.requires_session ? "yes" : "no",
                sp.requires_session ? render::Semantic::Warn
                                     : render::Semantic::Dim);
            add("args", std::format("{}", sp.args.size()));
            // Sketch of the wire envelope.
            std::string envelope = std::format(
                R"({{"command":"{}","args":[...],"session_id":{}}})",
                sp.wire_command.empty() ? "<local>"
                                         : sp.wire_command,
                sp.requires_session ? "\"<sid>\"" : "null");
            add("envelope", envelope, render::Semantic::Info);
            render::RenderFormatted(t, renderer);
          }
        }
      } else if (parsed->spec->path == "show env") {
        render::Table t;
        render::AddColumn(t, "field", render::Align::Left,
                          render::Priority::High);
        render::AddColumn(t, "value", render::Align::Left,
                          render::Priority::High);
        const auto add = [&](const std::string &k,
                             const std::string &v,
                             render::Semantic sem =
                                 render::Semantic::Default) {
          render::AddRow(t, {
              render::Cell{k, render::Semantic::Emphasis},
              render::Cell{v, sem},
          });
        };
        add("colors",
            s.caps.colors == render::ColorDepth::TrueColor
                ? "truecolor"
                : s.caps.colors == render::ColorDepth::Ansi256
                      ? "256"
                      : s.caps.colors == render::ColorDepth::Ansi16
                            ? "16"
                            : "none",
            render::Semantic::Info);
        add("unicode", s.caps.unicode ? "yes" : "no",
            s.caps.unicode ? render::Semantic::Good
                            : render::Semantic::Dim);
        // Unbounded: stdout is no terminal and nothing named a
        // width, so tables render at their natural width.
        add("width", s.caps.unbounded_width
                         ? std::format("unbounded ({} for prose)",
                                       s.caps.width)
                         : std::format("{}", s.caps.width));
        add("height", std::format("{}", s.caps.height));
        add("is_tty", s.caps.is_tty ? "yes" : "no");
        // The raw signals capability detection ran on — the first
        // things to check when someone reports "no colour" or
        // "tab does nothing" over SSH.
        add("stdin_tty",
            ::isatty(STDIN_FILENO) != 0 ? "yes" : "no",
            ::isatty(STDIN_FILENO) != 0
                ? render::Semantic::Good
                : render::Semantic::Warn);
        const char *term_env = std::getenv("TERM");
        add("TERM",
            term_env == nullptr ? "<unset>" : term_env,
            term_env == nullptr ? render::Semantic::Warn
                                 : render::Semantic::Default);
        const char *colorterm_env = std::getenv("COLORTERM");
        add("COLORTERM",
            colorterm_env == nullptr ? "<unset>" : colorterm_env,
            render::Semantic::Dim);
        const char *no_color_env = std::getenv("NO_COLOR");
        add("NO_COLOR",
            no_color_env == nullptr ? "<unset>" : no_color_env,
            no_color_env == nullptr ? render::Semantic::Dim
                                     : render::Semantic::Warn);
        add("target",
            s.target_name.empty() ? "<local>" : s.target_name,
            render::Semantic::Info);
        add("user", s.caller.user);
        add("configure",
            s.session.in_configure ? "yes" : "no",
            s.session.in_configure ? render::Semantic::Warn
                                    : render::Semantic::Dim);
        add("learning_mode", s.learning_mode ? "yes" : "no",
            s.learning_mode ? render::Semantic::Warn
                             : render::Semantic::Dim);
        add("aliases",
            std::format("{} loaded", aliases.table.size()));
        add("history",
            std::format("{} entries", history.entries.size()));
        render::RenderFormatted(t, renderer);
      } else if (parsed->spec->path == "doctor") {
        render::Table t;
        render::AddColumn(t, "check", render::Align::Left,
                          render::Priority::High);
        render::AddColumn(t, "result", render::Align::Left,
                          render::Priority::High);
        render::AddColumn(t, "detail", render::Align::Left,
                          render::Priority::Medium);
        const auto row = [&](const std::string &check, bool ok,
                             const std::string &detail) {
          render::AddRow(t, {
              render::Cell{check, render::Semantic::Emphasis},
              render::Cell{ok ? "✓ pass" : "✗ fail",
                           ok ? render::Semantic::Good
                              : render::Semantic::Bad},
              render::Cell{detail, render::Semantic::Dim},
          });
        };
        row("transport attached", s.tx != nullptr,
            s.tx ? "ok" : "no transport");
        row("adapter attached", s.adapter != nullptr,
            s.adapter ? s.adapter->Metadata().id : "");
        row("schema loaded",
            !s.adapter->GetSchema().product.empty(),
            s.adapter->GetSchema().product);
        row("last round-trip",
            s.health.has_response &&
                s.health.status ==
                    Shell::Health::Status::Ok,
            s.health.has_response
                ? std::format("{}ms", s.health.last_rtt.count())
                : "no round-trip yet");
        row("theme loaded", s.theme.has_value(),
            s.theme ? "custom" : "default dark");
        row("aliases loaded", !aliases.table.empty(),
            std::format("{} entries", aliases.table.size()));
        render::RenderFormatted(t, renderer);
      } else if (parsed->spec->path == "pager") {
        if (parsed->args.empty()) {
          std::cout << std::format(
              "  long output: {}{}\n",
              pager::PagerModeName(EffectivePager(s)),
              PagerCanDraw(s) ? "" : " (this terminal cannot page; it "
                                     "is printed)");
        } else if (const auto mode =
                       pager::ParsePagerMode(parsed->args[0]);
                   mode) {
          s.pager = *mode;
          std::cout << std::format("  long output → {}\n",
                                   pager::PagerModeName(*mode));
        } else {
          render::RenderError(
              "pager", std::format("unknown mode '{}'", parsed->args[0]),
              "try: pager builtin | external | off", renderer);
        }
      } else if (parsed->spec->path == "statusbar") {
        // `statusbar` (no args) = report current state
        // `statusbar on|off|toggle` = set + persist
        if (parsed->args.empty()) {
          std::cout << std::format(
              "  statusbar is {}\n",
              s.show_status_bar ? "on" : "off");
        } else {
          const auto &arg = parsed->args[0];
          if (arg == "on") s.show_status_bar = true;
          else if (arg == "off") s.show_status_bar = false;
          else if (arg == "toggle") {
            s.show_status_bar = !s.show_status_bar;
          } else {
            render::RenderError(
                "statusbar",
                std::format("unknown value '{}'", arg),
                "try: statusbar on | off | toggle", renderer);
            continue;
          }
          workstation::State st;
          if (auto prior = workstation::Load(
                  workstation::DefaultPath());
              prior) {
            st = *prior;
          }
          st.show_status_bar = s.show_status_bar;
          if (!s.locked) {
            (void)workstation::Save(workstation::DefaultPath(), st);
          }
          std::cout << std::format(
              "  statusbar → {}\n",
              s.show_status_bar ? "on" : "off");
        }
      } else if (parsed->spec->path == "theme list") {
        render::Table t;
        render::AddColumn(t, "theme", render::Align::Left,
                          render::Priority::High);
        render::AddColumn(t, "description", render::Align::Left,
                          render::Priority::Medium);
        const auto descs =
            std::unordered_map<std::string, std::string>{
                {"einheit", "mono with signals, dark"},
                {"einheit-ansi",
                 "mono with signals, in the terminal's 16 colours"},
                {"einheit-light", "mono with signals, light"},
                {"forest", "earthy greens + moss"},
                {"high-contrast", "near-mono, max legibility"},
                {"ocean", "cool blues + teal"},
                {"psychotropic", "default, bold and playful"},
                {"solarized-dark", "Ethan Schoonover's palette"},
            };
        for (const auto &name : render::NamedThemeList()) {
          render::AddRow(t, {
              render::Cell{name, render::Semantic::Emphasis},
              render::Cell{descs.count(name) ? descs.at(name) : "",
                           render::Semantic::Dim},
          });
        }
        render::RenderFormatted(t, renderer);
      } else if (parsed->spec->path == "theme use") {
        if (parsed->args.empty()) {
          render::RenderError("theme",
                              "usage: theme use <name>",
                              "try: theme list", renderer);
        } else {
          const auto &name = parsed->args[0];
          auto picked = s.named_theme ? s.named_theme(name)
                                      : render::NamedTheme(name);
          if (!picked) {
            render::RenderError(
                "theme", std::format("unknown theme '{}'", name),
                "try: theme list", renderer);
          } else {
            // Swap the live theme and persist the choice so the
            // next invocation picks it up too.
            s.theme = *picked;
            renderer = render::Renderer(
                std::cout, s.caps, renderer.Format(), *picked);
            workstation::State st;
            if (auto prior = workstation::Load(
                    workstation::DefaultPath());
                prior) {
              st = *prior;
            }
            st.active_theme = name;
            if (!s.locked) {
              (void)workstation::Save(workstation::DefaultPath(), st);
            }
            std::cout << std::format("  theme → `{}`\n", name);
          }
        }
      } else if (parsed->spec->path == "watch") {
        if (auto w = RunWatchCommand(s, parsed->args, renderer);
            !w) {
          render::RenderError("watch", w.error(), "", renderer);
        }
      } else if (parsed->spec->path == "macro record") {
        if (s.locked) {
          render::RenderError(
              "macro",
              "macros write to ~/.einheit/macros — "
              "disabled by --locked",
              "", renderer);
        } else if (parsed->args.empty()) {
          render::RenderError("macro",
                              "usage: macro record <name>", "",
                              renderer);
        } else if (macro_recording) {
          render::RenderError(
              "macro",
              std::format("already recording `{}`; run `macro "
                          "end` first",
                          macro_recording_name),
              "", renderer);
        } else {
          const auto name = parsed->args[0];
          std::filesystem::create_directories(macros_dir);
          macro_recording = std::make_unique<std::ofstream>(
              macro_path(name), std::ios::trunc);
          if (!macro_recording->is_open()) {
            render::RenderError(
                "macro",
                std::format("could not open {}",
                            macro_path(name)),
                "", renderer);
            macro_recording.reset();
          } else {
            *macro_recording << std::format(
                "# einheit macro `{}`\n", name);
            macro_recording_name = name;
            std::cout << std::format(
                "  recording `{}` — run `macro end` to stop\n",
                name);
          }
        }
      } else if (parsed->spec->path == "macro end") {
        if (!macro_recording) {
          render::RenderError("macro", "not recording", "",
                              renderer);
        } else {
          std::cout << std::format(
              "  saved macro `{}` → {}\n", macro_recording_name,
              macro_path(macro_recording_name));
          macro_recording.reset();
          macro_recording_name.clear();
        }
      } else if (parsed->spec->path == "macro run") {
        if (s.locked) {
          render::RenderError(
              "macro",
              "macro run reads from ~/.einheit/macros — "
              "disabled by --locked",
              "", renderer);
          continue;
        }
        if (parsed->args.empty()) {
          render::RenderError("macro",
                              "usage: macro run <name>", "",
                              renderer);
        } else {
          const auto name = parsed->args[0];
          std::ifstream f(macro_path(name));
          if (!f.is_open()) {
            render::RenderError(
                "macro",
                std::format("no macro `{}` ({})", name,
                            macro_path(name)),
                "try: macro list", renderer);
          } else {
            // Collect the lines and dispatch them inline. Skip
            // comments + empty.
            std::vector<std::string> steps;
            std::string mline;
            while (std::getline(f, mline)) {
              if (mline.empty() || mline[0] == '#') continue;
              steps.push_back(mline);
            }
            std::cout << std::format(
                "  running macro `{}` ({} steps)\n", name,
                steps.size());
            for (const auto &step : steps) {
              std::cout << std::format("  > {}\n", step);
              auto macro_tokens = Tokenize(step);
              auto macro_parsed = Parse(s.tree, macro_tokens,
                                         s.caller.role);
              if (!macro_parsed) {
                render::RenderError(
                    "macro",
                    std::format("step `{}`: {}", step,
                                macro_parsed.error().message),
                    "", renderer);
                break;
              }
              auto mr = Dispatch(s, *macro_parsed);
              if (!mr) {
                render::RenderError(
                    "macro",
                    std::format("step `{}`: {}", step,
                                mr.error().message),
                    "", renderer);
                break;
              }
              if (mr->response) {
                std::ostringstream buf;
                render::Renderer buffered(buf, s.caps,
                                          renderer.Format(),
                                          renderer.GetTheme());
                try {
                  s.adapter->RenderResponse(*macro_parsed->spec,
                                             *mr->response,
                                             buffered);
                } catch (...) {}
                std::cout << buf.str();
              }
            }
          }
        }
      } else if (parsed->spec->path == "macro list") {
        render::Table t;
        render::AddColumn(t, "name", render::Align::Left,
                          render::Priority::High);
        render::AddColumn(t, "path", render::Align::Left,
                          render::Priority::Medium);
        if (std::filesystem::exists(macros_dir)) {
          std::vector<std::string> names;
          for (const auto &e :
               std::filesystem::directory_iterator(macros_dir)) {
            if (e.path().extension() == ".einheit") {
              names.push_back(e.path().stem().string());
            }
          }
          std::sort(names.begin(), names.end());
          for (const auto &n : names) {
            render::AddRow(t, {
                render::Cell{n, render::Semantic::Emphasis},
                render::Cell{macro_path(n),
                             render::Semantic::Dim},
            });
          }
        }
        if (t.rows.empty()) {
          std::cout << "  (no macros — try: macro record demo)\n";
        } else {
          render::RenderFormatted(t, renderer);
        }
      } else if (parsed->spec->path == "macro show") {
        if (parsed->args.empty()) {
          render::RenderError("macro",
                              "usage: macro show <name>", "",
                              renderer);
        } else {
          std::ifstream f(macro_path(parsed->args[0]));
          if (!f.is_open()) {
            render::RenderError(
                "macro",
                std::format("no macro `{}`", parsed->args[0]),
                "", renderer);
          } else {
            std::string ml;
            while (std::getline(f, ml)) std::cout << ml << '\n';
          }
        }
      } else if (parsed->spec->path == "macro delete") {
        if (parsed->args.empty()) {
          render::RenderError("macro",
                              "usage: macro delete <name>", "",
                              renderer);
        } else {
          std::error_code ec;
          if (std::filesystem::remove(
                  macro_path(parsed->args[0]), ec)) {
            std::cout << std::format("  removed macro `{}`\n",
                                     parsed->args[0]);
          } else {
            render::RenderError(
                "macro",
                std::format("no macro `{}`", parsed->args[0]),
                "", renderer);
          }
        }
      } else if (parsed->spec->path == "history") {
        ShowHistoryTable(history, *parsed, renderer);
      } else if (parsed->spec->path == "history explore") {
        OpenHistoryExplorer(s, history, renderer);
      } else if (parsed->spec->path == "history replay") {
        ReplayHistoryRange(s, history, *parsed, renderer);
      } else if (parsed->spec->path == "alias") {
        // `alias`                       → list
        // `alias <name> <expansion...>` → define or replace
        // `alias delete <name>`         → remove
        const auto yaml_path = DefaultYamlPath();
        if (parsed->args.empty()) {
          render::Table t;
          render::AddColumn(t, "alias", render::Align::Left,
                            render::Priority::High);
          render::AddColumn(t, "expands to", render::Align::Left,
                            render::Priority::High);
          render::AddColumn(t, "help", render::Align::Left,
                            render::Priority::Medium);
          std::vector<std::string> keys;
          keys.reserve(aliases.table.size());
          for (const auto &[k, _] : aliases.table) keys.push_back(k);
          std::sort(keys.begin(), keys.end());
          for (const auto &k : keys) {
            const auto help_it = aliases.help.find(k);
            render::AddRow(t, {
                render::Cell{k, render::Semantic::Emphasis},
                render::Cell{aliases.table.at(k),
                             render::Semantic::Info},
                render::Cell{help_it != aliases.help.end()
                                 ? help_it->second
                                 : std::string{},
                             render::Semantic::Dim},
            });
          }
          if (keys.empty()) {
            std::cout << "  (no aliases — try: "
                         "alias st show status)\n";
          } else {
            render::RenderFormatted(t, renderer);
          }
        } else if (parsed->args[0] == "delete" ||
                   parsed->args[0] == "remove" ||
                   parsed->args[0] == "rm") {
          if (parsed->args.size() < 2) {
            render::RenderError(
                "alias", "usage: alias delete <name>", "",
                renderer);
          } else {
            const auto &name = parsed->args[1];
            if (auto r = RemoveYamlAlias(yaml_path, name); !r) {
              render::RenderError("alias", r.error().message, "",
                                  renderer);
            } else {
              aliases.table.erase(name);
              aliases.help.erase(name);
              std::cout << std::format("  removed alias `{}`\n",
                                       name);
            }
          }
        } else if (parsed->args.size() < 2) {
          render::RenderError(
              "alias",
              "usage: alias [<name> <expansion...>] | "
              "delete <name>",
              "", renderer);
        } else {
          // Define: first arg is the name, rest joined as
          // expansion.
          const auto name = parsed->args[0];
          std::string expansion;
          for (std::size_t i = 1; i < parsed->args.size(); ++i) {
            if (!expansion.empty()) expansion += ' ';
            expansion += parsed->args[i];
          }
          if (auto r = SetYamlAlias(yaml_path, name, expansion);
              !r) {
            render::RenderError("alias", r.error().message, "",
                                renderer);
          } else {
            aliases.table[name] = expansion;
            std::cout << std::format(
                "  alias `{}` → `{}`\n  saved to {}\n", name,
                expansion, yaml_path);
          }
        }
      }
      continue;
    }
    if (result->response) {
      // Buffer the adapter's output so we can decide whether to
      // page it based on line count vs terminal height.
      std::ostringstream buf;
      render::Renderer buffered(buf, s.caps, renderer.Format(),
                                renderer.GetTheme());
      try {
        s.adapter->RenderResponse(*parsed->spec, *result->response,
                                  buffered);
      } catch (const std::exception &e) {
        std::cerr << "render: " << e.what() << '\n';
      }
      ShowOutput(s, buf.str(), auto_pager, nullptr);
    }

    if (time_it) {
      const auto elapsed =
          std::chrono::steady_clock::now() - cmd_start;
      const auto total_ms =
          std::chrono::duration_cast<std::chrono::milliseconds>(
              elapsed)
              .count();
      const auto wire_ms = s.health.last_rtt.count();
      const bool color_ok =
          !s.caps.force_plain &&
          s.caps.colors != render::ColorDepth::None;
      const auto dim = color_ok
                           ? render::FgAnsi(theme.dim)
                           : std::string();
      constexpr const char *kReset = "\x1b[0m";
      // A note, so a filter passes it (render/line_marks.h).
      std::cout << render::MarkNotice(std::format(
          "{}  time: {}ms total, {}ms wire{}\n", dim, total_ms, wire_ms,
          kReset));
    }
   } catch (const std::exception &e) {
     s.stats.errors += 1;
     render::RenderError("internal", e.what(),
                         "command aborted; the shell is still up",
                         renderer);
   } catch (...) {
     s.stats.errors += 1;
     render::RenderError("internal", "unexpected error",
                         "command aborted; the shell is still up",
                         renderer);
   }
  }

  // Session-end summary.
  {
    const auto elapsed =
        std::chrono::steady_clock::now() - s.stats.start;
    const auto secs =
        std::chrono::duration_cast<std::chrono::seconds>(elapsed)
            .count();
    render::Table t;
    AddColumn(t, "session", render::Align::Left,
              render::Priority::High);
    AddColumn(t, "count", render::Align::Right,
              render::Priority::High);
    AddRow(t, {render::Cell{"commands",
                            render::Semantic::Emphasis},
               render::Cell{std::to_string(s.stats.commands)}});
    AddRow(t, {render::Cell{"commits",
                            render::Semantic::Emphasis},
               render::Cell{std::to_string(s.stats.commits),
                            render::Semantic::Good}});
    AddRow(t, {render::Cell{"rollbacks",
                            render::Semantic::Emphasis},
               render::Cell{std::to_string(s.stats.rollbacks)}});
    AddRow(t, {render::Cell{"errors",
                            render::Semantic::Emphasis},
               render::Cell{std::to_string(s.stats.errors),
                            s.stats.errors > 0
                                ? render::Semantic::Bad
                                : render::Semantic::Dim}});
    AddRow(t, {render::Cell{"duration",
                            render::Semantic::Emphasis},
               render::Cell{std::format("{}s", secs),
                            render::Semantic::Dim}});
    Render(t, std::cout, s.caps);
  }
  return {};
}

auto RunOneshot(Shell &s, const std::vector<std::string> &tokens)
    -> std::expected<DispatchResult, Error<ShellError>> {
  if (!s.tx || !s.adapter) {
    return std::unexpected(MakeError(
        ShellError::TransportUnavailable, "shell not initialised"));
  }
  if (s.caller.user.empty()) {
    auto caller = auth::ResolveLocal();
    if (!caller) {
      return std::unexpected(
          MakeError(ShellError::LoopFailed, caller.error().message));
    }
    s.caller = *caller;
  }

  // Same handshake as RunShell so one-shot invocations can
  // dispatch verbs added by the daemon without a hardcoded
  // adapter entry.
  const int merged = HandshakeCatalog(s);
  if (std::getenv("EINHEIT_HANDSHAKE_VERBOSE")) {
    std::cerr << std::format(
        "  handshake: merged {} new commands from daemon "
        "catalog\n",
        merged);
  }

  // `einheit-f show interfaces '|' grep up`: the host shell has taken
  // the quotes off, so the pipe is a word of its own.
  auto pipeline = pipes::SplitTokens(tokens);
  if (!pipeline) {
    return std::unexpected(
        MakeError(ShellError::LoopFailed, pipeline.error().message));
  }
  auto filters = pipes::CompileAll(pipeline->stages);
  if (!filters) {
    return std::unexpected(
        MakeError(ShellError::LoopFailed, filters.error().message));
  }
  const auto bar = std::find(tokens.begin(), tokens.end(), "|");
  const std::vector<std::string> command(tokens.begin(), bar);

  auto parsed = Parse(s.tree, command, s.caller.role);
  if (!parsed) {
    return std::unexpected(
        MakeError(ShellError::LoopFailed, parsed.error().message));
  }
  if (!filters->empty()) {
    if (auto why = PipeRefusal(*parsed->spec)) {
      return std::unexpected(MakeError(ShellError::LoopFailed, *why));
    }
  }
  // A one-shot answer is printed, never auto-paged; `| less` still
  // opens the pager when there is a terminal to draw it on.
  std::optional<PipeCapture> capture;
  if (!filters->empty()) {
    capture.emplace(s, std::move(*filters), pager::PagerMode::Off);
  }
  if (parsed->spec->requires_session) {
    return std::unexpected(MakeError(
        ShellError::LoopFailed,
        std::format("oneshot cannot open configure session: {}",
                    parsed->spec->path)));
  }

  // Framework-local verbs (`watch`, `help`, `theme`, `alias`, …) are
  // handled by the REPL loop, not by Dispatch — so a one-shot
  // invocation used to fall through it, print nothing at all, and
  // exit 0. `einheit-f watch show leases` over SSH is exactly how an
  // operator away from the box would use this, so `watch` is made to
  // work here; `help` is pure output and works here too; and
  // everything else says plainly that it is a shell command instead
  // of pretending to have run.
  if (parsed->spec->wire_command.empty() && !s.pre_dispatch) {
    render::Renderer renderer = SessionRenderer(s, std::cout);
    if (parsed->spec->path == "watch") {
      auto w = RunWatchCommand(s, parsed->args, renderer);
      if (!w) {
        return std::unexpected(
            MakeError(ShellError::LoopFailed, w.error()));
      }
      return DispatchResult{.handled_locally = true};
    }
    if (parsed->spec->path == "help" || parsed->spec->path == "?") {
      if (const auto refusal = RunHelp(s, parsed->args, renderer);
          refusal) {
        return std::unexpected(MakeError(
            ShellError::LoopFailed,
            std::format("{}; {}", refusal->message, refusal->hint)));
      }
      return DispatchResult{.handled_locally = true};
    }
    if (parsed->spec->path != "exit" &&
        parsed->spec->path != "quit") {
      return std::unexpected(MakeError(
          ShellError::LoopFailed,
          std::format(
              "`{}` is an interactive shell command; run the CLI "
              "with no arguments and type it at the prompt",
              parsed->spec->path)));
    }
  }

  auto result = Dispatch(s, *parsed);
  if (!result) return std::unexpected(result.error());

  if (result->response) {
    render::Renderer renderer = SessionRenderer(s, std::cout);
    try {
      s.adapter->RenderResponse(*parsed->spec, *result->response,
                                renderer);
    } catch (const std::exception &e) {
      return std::unexpected(
          MakeError(ShellError::LoopFailed, e.what()));
    }
  }
  return result;
}

}  // namespace einheit::cli::shell
