/// @file health.h
/// @brief The health-check contract behind `commit auto`.
///
/// `commit confirmed` has exactly one source of confirmation: an
/// operator who types `confirm`. This is the second one — the box
/// itself. `commit auto <minutes> <check>` arms the SAME
/// `PENDING armed/deadline/rollback_to` window and hands a check the
/// power to close it early. Nothing else changes: the window is still
/// durable across a power cut, the revert timer still lives in the
/// daemon rather than the session, and the operator can still confirm
/// early or roll back now.
///
/// Three properties are load-bearing and every decision here follows
/// from them.
///
/// **Fail-closed.** A healthy verdict is the ONLY thing that can
/// confirm. Non-zero, hung, crashed, unaskable, unparseable — all of
/// them leave the deadline exactly where it was, and the existing
/// timer does the rollback. A dead health check is indistinguishable
/// from a dead box, so it is treated as one. Note what this means for
/// the blast radius of a broken check: it can cost you a rollback you
/// did not need, and it can never make an unconfirmed configuration
/// permanent.
///
/// **The check runs on the box.** A remote checker cannot confirm a
/// commit that just cut off management, which is the exact scenario
/// commit-confirmed exists for. So every probe here reads something
/// local — systemd, sysfs, the daemon's own control socket — and the
/// script contract execs a program on this machine.
///
/// **Passive evidence beats an active probe.** A counter delta, a
/// lease count, conntrack growth: things the box already knows,
/// gathered from traffic that was going to happen anyway. An active
/// probe asks the network a question the new policy may legitimately
/// refuse to answer, and a health check that a CORRECT firewall rule
/// causes to fail rolls back good configurations. That is worse than
/// no health check, because it teaches the operator to stop using it.
/// `HealthVerdict` therefore has a `kNoEvidence` state that is neither
/// pass nor fail, and probes that cannot distinguish "blocked" from
/// "broken" are required to use it.
// Copyright (c) 2026 Einheit Networks

#ifndef INCLUDE_EINHEIT_CLI_CONFD_HEALTH_H_
#define INCLUDE_EINHEIT_CLI_CONFD_HEALTH_H_

#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace einheit::cli::confd {

/// What one evaluation of a health check found.
///
/// Five states rather than a bool, because the four failing ones are
/// different findings about a box and an operator watching a rollback
/// happen is entitled to know which one it was. Only `kHealthy`
/// confirms; the rest are all "the deadline stands", which is what
/// makes the distinction safe to draw.
enum class HealthVerdict : std::uint8_t {
  /// Positive evidence that the box is working. The only verdict that
  /// closes the window early.
  kHealthy,
  /// Positive evidence of a fault: a unit that failed, an interface
  /// that is administratively down, a script that exited non-zero.
  kUnhealthy,
  /// The check ran and the box could not say either way. A quiet link
  /// is not a failed one; an ICMP probe the new policy filters proves
  /// nothing. This is the state that keeps a health check from
  /// inventing a verdict it did not earn.
  kNoEvidence,
  /// The hard timeout fired and the check was killed. A hang is
  /// exactly as uninformative as a crash and is not folded into it,
  /// because "it never finished" and "it finished badly" send an
  /// operator to different places.
  kTimedOut,
  /// The check could not be started or the thing it reads could not be
  /// asked. Not a verdict about the box at all.
  kCouldNotRun,
};

/// The wire/audit token for `v`. What a test asserts on.
auto HealthVerdictWord(HealthVerdict v) -> std::string_view;

/// The inverse. A token this build has no state for reads back as
/// `kCouldNotRun` — never as `kHealthy`, which is the one direction a
/// version skew must not be able to guess in.
auto HealthVerdictFromWord(std::string_view s) -> HealthVerdict;

/// One evaluation's finding.
struct HealthResult {
  HealthVerdict verdict = HealthVerdict::kCouldNotRun;
  /// One sentence naming what was seen. Always populated, including on
  /// `kHealthy` — "it passed" is not an answer to "what did it read".
  std::string detail;
  /// Exit status, for a check that is a process. -1 when the check is
  /// not a process or never ran.
  int exit_code = -1;
};

/// How much time this evaluation has, and whether it should stop.
struct HealthContext {
  /// Hard timeout for THIS evaluation. A check still running when it
  /// expires is killed and reported as `kTimedOut`.
  std::chrono::milliseconds timeout{0};
  /// True when the daemon is shutting down or the window this check
  /// belongs to has already been resolved. A probe that sleeps or
  /// polls must consult it, or a stopping daemon waits for it.
  std::function<bool()> aborted;

  /// Convenience: false when no abort callback was supplied.
  auto Aborted() const -> bool { return aborted && aborted(); }
};

/// One armed check. Created fresh per window, so a probe that needs to
/// remember something between evaluations — a counter baseline, say —
/// has somewhere to put it that cannot leak into the next window.
class Probe {
 public:
  virtual ~Probe() = default;
  /// Evaluate once.
  virtual auto Evaluate(const HealthContext &ctx) -> HealthResult = 0;
};

/// What a probe kind looks like, declared once so the grammar that
/// validates a check, the grammar a refusal prints, and the grammar the
/// help text shows cannot drift apart.
struct ProbeSpec {
  /// First token, e.g. "service".
  std::string kind;
  /// The remaining tokens. A token in angle brackets is a placeholder
  /// the operator fills in; anything else is a literal that must be
  /// typed exactly. `{"<unit>", "active"}` means `service foo active`.
  std::vector<std::string> grammar;
  /// One line for `help`.
  std::string help;
  /// True when evaluating this probe twice is the same as evaluating
  /// it once — no side effects, no state changed on the box.
  ///
  /// This is what lets the runtime keep watching for the whole window
  /// instead of taking a single reading at t=0. It is the difference
  /// between "the link was idle for the first ten seconds" and "the
  /// link is dead", and a passive-evidence probe is worthless without
  /// it. A script is NOT repeatable: an operator's program may do
  /// anything, and running it twice is not ours to decide.
  bool repeatable = true;
};

/// Build a probe from its already-validated arguments (the tokens
/// AFTER the kind).
using ProbeFactory = std::function<std::unique_ptr<Probe>(
    const std::vector<std::string> &args)>;

/// An armed check: what it is, and how to build it.
struct HealthCheck {
  /// The probe kind, or "script".
  std::string kind;
  /// Tokens after the kind.
  std::vector<std::string> args;
  /// Canonical single-line source form, for the reply, the audit
  /// record and the durable state.
  std::string text;
  /// Copied off the ProbeSpec at parse time.
  bool repeatable = false;
};

/// The probe vocabulary a product offers.
///
/// The framework deliberately ships NO probes of its own. What is
/// worth watching on a box is a product fact — an appliance watches a
/// named packet counter, a switch watches a port's link state — and a
/// framework-supplied default would be a probe nobody validated
/// against the box it runs on. The framework owns the contract, the
/// timeout, the script runner and the grammar checker; the product
/// registers what it can actually observe.
class HealthRegistry {
 public:
  HealthRegistry();
  ~HealthRegistry();
  HealthRegistry(const HealthRegistry &) = delete;
  auto operator=(const HealthRegistry &) -> HealthRegistry & = delete;

  /// Add a probe kind. A second registration of the same kind replaces
  /// the first.
  auto Register(ProbeSpec spec, ProbeFactory factory) -> void;

  /// True when nothing is registered. `commit auto` is refused outright
  /// on such a runtime rather than silently degrading to
  /// `commit confirmed` — a box that quietly ignores the check it was
  /// given is the failure this whole file is written against.
  auto Empty() const -> bool;

  /// Every registered grammar, one line each, sorted. What a refusal
  /// prints instead of "invalid check".
  auto Grammars() const -> std::vector<std::string>;

  /// Validate `tokens` against the registered grammars (or the script
  /// form) WITHOUT running anything.
  ///
  /// Called before the commit is applied, so a typo costs the operator
  /// a refusal rather than a window that could never have confirmed
  /// and a rollback five minutes later.
  /// @param tokens The check as typed, kind first.
  /// @returns The parsed check, or a sentence naming what is wrong and
  ///   the grammars that would have worked.
  auto Parse(const std::vector<std::string> &tokens) const
      -> std::expected<HealthCheck, std::string>;

  /// Build a live probe for `check`. `check` must have come from
  /// Parse() on this registry.
  auto Build(const HealthCheck &check) const -> std::unique_ptr<Probe>;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

/// Run a program under a hard timeout — the tier-1 script contract.
///
/// Exit 0 is the only healthy outcome. A non-zero exit is
/// `kUnhealthy`; a signal death is `kUnhealthy` naming the signal; the
/// timeout is `kTimedOut`; a program that could not be exec'd at all is
/// `kCouldNotRun`.
///
/// The child gets its own process group and the timeout kills the
/// GROUP, not the process. A check that is a shell script pipelining
/// two commands leaves the pipeline running when only the shell is
/// killed, and those orphans go on holding the resources the next
/// evaluation needs.
///
/// @param argv Program and arguments; argv[0] is the program.
/// @param ctx Timeout and abort callback.
/// @returns What the run found. Never throws.
auto RunScriptCheck(const std::vector<std::string> &argv,
                    const HealthContext &ctx) -> HealthResult;

}  // namespace einheit::cli::confd

#endif  // INCLUDE_EINHEIT_CLI_CONFD_HEALTH_H_
