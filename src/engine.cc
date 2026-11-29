/// @file engine.cc
/// @brief Reusable command-execution engine implementation.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/engine.h"

#include <chrono>
#include <format>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "einheit/cli/audit.h"
#include "einheit/cli/confd/configure_reply.h"
#include "einheit/cli/confd/edit_lock.h"

namespace einheit::cli::engine {
namespace {

auto MakeError(EngineError code, std::string message) -> Error<EngineError> {
  return Error<EngineError>{code, std::move(message)};
}

// Extract the daemon-issued session id out of a configure/commit
// Response. The framework runtime encodes it in the `data` blob;
// adapters with richer response shapes decode via their own renderers.
//
// The id is the FIRST LINE. A forced takeover has more to say than the
// id — whose session it displaced and where their candidate was
// stashed — and it says it on the lines after, so a session id must
// stop at the newline. Taking the whole blob would thread
// "confd-123-4\n!stashed=…" into every subsequent request as the
// session id, and every one of them would be refused as not the
// holder's.
auto ExtractSessionId(const std::vector<std::uint8_t> &bytes)
    -> std::optional<std::string> {
  auto id = confd::SessionIdOf(bytes);
  if (id.empty()) return std::nullopt;
  return id;
}

// Fold a successful lifecycle response back into session state. Kept
// in one place so every front-end threads the session identically.
auto UpdateSession(Session &session, const CommandSpec &spec,
                   const protocol::Response &resp) -> void {
  if (resp.status != protocol::ResponseStatus::Ok) return;
  // `configure force` opens a session exactly like `configure` — it
  // only differs in whose lock it takes — so it must thread the new
  // session id the same way, or the operator lands in configure mode
  // server-side while the CLI still thinks it is in operational.
  if (spec.wire_command == "configure" ||
      spec.wire_command == "configure_force") {
    session.in_configure = true;
    session.session_id = ExtractSessionId(resp.data);
  } else if (spec.wire_command == "commit" ||
             spec.wire_command == "commit_confirmed" ||
             spec.path == "rollback candidate") {
    // commit-confirmed closes the candidate session just like a plain
    // commit; the auto-revert window is tracked server-side.
    ClearSession(session);
  }
  // rollback previous / rollback to N re-apply a committed revision
  // without touching the active candidate session, so they leave the
  // session untouched.
}

auto Emit(const Context &ctx, const audit::Record &rec) -> void {
  if (ctx.audit) ctx.audit(rec);
}

}  // namespace

auto NewRequestId() -> std::string {
  static thread_local std::mt19937_64 rng{std::random_device{}()};
  return std::format("{:016x}{:016x}", rng(), rng());
}

auto BuildRequest(const Context &ctx, const ParsedCommand &parsed)
    -> protocol::Request {
  protocol::Request req;
  req.id = NewRequestId();
  req.command = parsed.spec->wire_command;
  req.args = parsed.args;
  audit::StampIdentity(ctx.caller, req.user, req.role);
  if (parsed.spec->requires_session && ctx.session && ctx.session->session_id) {
    req.session_id = *ctx.session->session_id;
  }
  // Tell the daemon which process is actually holding configure mode.
  // Without this a standalone confd writes its OWN pid into the edit
  // lock, and a lock whose pid is the daemon's is alive by definition —
  // so a client that dies mid-session (the dropped SSH connection, the
  // common case) wedges configure mode until somebody forces it.
  // Sent only on the two verbs that acquire the lock; every other
  // request identifies itself by session id.
  if (req.command == "configure" || req.command == "configure_force") {
    const auto me = confd::SelfClientIdentity();
    req.flags["client_pid"] = std::to_string(me.pid);
    req.flags["client_start"] = std::to_string(me.start_ticks);
    req.flags["client_host"] = me.host;
  }
  return req;
}

auto Execute(Context &ctx, const ParsedCommand &parsed)
    -> std::expected<ExecOutcome, Error<EngineError>> {
  const auto &spec = *parsed.spec;

  audit::Record rec;
  rec.timestamp = audit::NowTimestamp();
  rec.user = ctx.caller.user;
  audit::StampIdentity(ctx.caller, rec.user, rec.role);
  rec.command = spec.path;
  rec.wire_command = spec.wire_command;
  rec.args = parsed.args;
  if (ctx.session) rec.session_id = ctx.session->session_id;

  // The engine executes wire commands only; framework-local verbs are
  // a front-end concern.
  if (spec.wire_command.empty()) {
    rec.ok = false;
    rec.outcome = "not a wire command";
    Emit(ctx, rec);
    return std::unexpected(
        MakeError(EngineError::NotAWireCommand,
                  std::format("`{}` is a framework-local verb, not a wire "
                              "command",
                              spec.path)));
  }

  // One role-gating code path for every front-end (gap #8). Parse
  // rejects early for good UX, but the engine is the authoritative
  // gate: a front-end that reaches Execute without a parse-time role
  // check still can't run a command above the caller's role.
  if (!RoleAllows(ctx.caller.role, spec.role)) {
    rec.ok = false;
    rec.outcome = "role forbidden";
    Emit(ctx, rec);
    return std::unexpected(MakeError(
        EngineError::RoleForbidden,
        std::format("command requires a higher role: {}", spec.path)));
  }

  // One session-gating code path for every front-end (gap #8).
  if (spec.requires_session && (!ctx.session || !ctx.session->in_configure)) {
    rec.ok = false;
    rec.outcome = "session required";
    Emit(ctx, rec);
    return std::unexpected(MakeError(
        EngineError::SessionRequired,
        std::format("command requires 'configure' session: {}", spec.path)));
  }

  if (!ctx.tx) {
    rec.ok = false;
    rec.outcome = "no transport";
    Emit(ctx, rec);
    return std::unexpected(
        MakeError(EngineError::TransportUnavailable, "no transport attached"));
  }

  auto req = BuildRequest(ctx, parsed);
  const auto t0 = std::chrono::steady_clock::now();
  auto resp = ctx.tx->SendRequest(req, ctx.timeout);
  ExecOutcome out;
  out.rtt = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - t0);

  if (!resp) {
    out.wire = resp.error().code == transport::TransportError::Timeout
                   ? WireStatus::Timeout
                   : WireStatus::Failed;
    out.error_message = resp.error().message;
    rec.ok = false;
    rec.outcome =
        out.wire == WireStatus::Timeout ? "timeout" : "transport error";
    Emit(ctx, rec);
    return out;
  }

  out.wire = WireStatus::Ok;
  if (ctx.session) UpdateSession(*ctx.session, spec, *resp);

  rec.ok = resp->status == protocol::ResponseStatus::Ok;
  if (rec.ok) {
    rec.outcome = "ok";
  } else if (resp->error) {
    rec.outcome = resp->error->code;
  } else {
    rec.outcome = "error";
  }
  // Reflect the session id the daemon just issued (configure) or
  // cleared (commit/rollback) in the record.
  if (ctx.session) rec.session_id = ctx.session->session_id;
  Emit(ctx, rec);

  out.response = std::move(*resp);
  return out;
}

}  // namespace einheit::cli::engine
