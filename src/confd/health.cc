/// @file health.cc
/// @brief The health-check contract: grammar, registry, script runner.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/confd/health.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <format>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace einheit::cli::confd {
namespace {

// How often the script runner looks at the child while waiting. Short
// enough that a stopping daemon does not wait noticeably, long enough
// that a five-minute check is not a busy loop.
constexpr auto kPollInterval = std::chrono::milliseconds(20);

auto Join(const std::vector<std::string> &v, std::string_view sep)
    -> std::string {
  std::string out;
  for (const auto &s : v) {
    if (!out.empty()) out += sep;
    out += s;
  }
  return out;
}

// A grammar token is a placeholder when it is written <like_this>.
auto IsPlaceholder(const std::string &tok) -> bool {
  return tok.size() >= 2 && tok.front() == '<' && tok.back() == '>';
}

auto FormatGrammar(const ProbeSpec &spec) -> std::string {
  std::string out = spec.kind;
  for (const auto &t : spec.grammar) out += " " + t;
  return out;
}

// A check the operator gave as `script <path> [args...]`.
class ScriptProbe : public Probe {
 public:
  explicit ScriptProbe(std::vector<std::string> argv)
      : argv_(std::move(argv)) {}

  auto Evaluate(const HealthContext &ctx) -> HealthResult override {
    return RunScriptCheck(argv_, ctx);
  }

 private:
  std::vector<std::string> argv_;
};

}  // namespace

auto HealthVerdictWord(HealthVerdict v) -> std::string_view {
  switch (v) {
    case HealthVerdict::kHealthy:
      return "healthy";
    case HealthVerdict::kUnhealthy:
      return "unhealthy";
    case HealthVerdict::kNoEvidence:
      return "no_evidence";
    case HealthVerdict::kTimedOut:
      return "timed_out";
    case HealthVerdict::kCouldNotRun:
      break;
  }
  return "could_not_run";
}

auto HealthVerdictFromWord(std::string_view s) -> HealthVerdict {
  if (s == "healthy") return HealthVerdict::kHealthy;
  if (s == "unhealthy") return HealthVerdict::kUnhealthy;
  if (s == "no_evidence") return HealthVerdict::kNoEvidence;
  if (s == "timed_out") return HealthVerdict::kTimedOut;
  // Anything else — including a word a newer daemon knows and this
  // build does not — is "we could not establish anything". Guessing
  // `kHealthy` across a version skew would confirm a window on the
  // strength of a word nobody here understands.
  return HealthVerdict::kCouldNotRun;
}

struct HealthRegistry::Impl {
  // Ordered so Grammars() is stable without a sort at every call and
  // two runtimes print the vocabulary in the same order.
  std::map<std::string, std::pair<ProbeSpec, ProbeFactory>> probes;
};

HealthRegistry::HealthRegistry() : impl_(std::make_unique<Impl>()) {}
HealthRegistry::~HealthRegistry() = default;

auto HealthRegistry::Register(ProbeSpec spec, ProbeFactory factory)
    -> void {
  const auto kind = spec.kind;
  impl_->probes[kind] = {std::move(spec), std::move(factory)};
}

auto HealthRegistry::Empty() const -> bool {
  return impl_->probes.empty();
}

auto HealthRegistry::Grammars() const -> std::vector<std::string> {
  std::vector<std::string> out;
  out.reserve(impl_->probes.size() + 1);
  for (const auto &[_, entry] : impl_->probes) {
    out.push_back(FormatGrammar(entry.first));
  }
  out.push_back("script <path> [args...]");
  return out;
}

auto HealthRegistry::Parse(const std::vector<std::string> &tokens) const
    -> std::expected<HealthCheck, std::string> {
  const auto vocabulary = [this] {
    return std::format("checks this box knows: {}",
                       Join(Grammars(), "; "));
  };
  if (tokens.empty()) {
    return std::unexpected(
        std::format("no check given — {}", vocabulary()));
  }

  if (tokens[0] == "script") {
    if (tokens.size() < 2) {
      return std::unexpected(
          "script needs a path: `script <path> [args...]`");
    }
    if (tokens[1].empty() || tokens[1][0] != '/') {
      // A relative path resolves against whatever directory the daemon
      // happens to have, which is not a thing the operator can see
      // from the CLI. Refusing here is cheaper than a window that
      // could never have confirmed.
      return std::unexpected(std::format(
          "script path must be absolute — '{}' is relative, and the "
          "daemon's working directory is not the one you typed it in",
          tokens[1]));
    }
    HealthCheck c;
    c.kind = "script";
    c.args.assign(tokens.begin() + 1, tokens.end());
    c.text = Join(tokens, " ");
    // Deliberately false. See ProbeSpec::repeatable.
    c.repeatable = false;
    return c;
  }

  auto it = impl_->probes.find(tokens[0]);
  if (it == impl_->probes.end()) {
    return std::unexpected(std::format(
        "no health check called '{}' on this box — {}", tokens[0],
        vocabulary()));
  }
  const auto &spec = it->second.first;
  const std::vector<std::string> args(tokens.begin() + 1, tokens.end());
  if (args.size() != spec.grammar.size()) {
    return std::unexpected(std::format(
        "the check is `{}` — that is {} word{} after '{}', and you "
        "gave {}",
        FormatGrammar(spec), spec.grammar.size(),
        spec.grammar.size() == 1 ? "" : "s", spec.kind, args.size()));
  }
  for (std::size_t i = 0; i < spec.grammar.size(); ++i) {
    const auto &want = spec.grammar[i];
    if (IsPlaceholder(want)) {
      if (args[i].empty()) {
        return std::unexpected(std::format("{} is empty in `{}`", want,
                                           FormatGrammar(spec)));
      }
      continue;
    }
    if (args[i] != want) {
      return std::unexpected(std::format(
          "expected '{}' where you wrote '{}' — the check is `{}`",
          want, args[i], FormatGrammar(spec)));
    }
  }
  // Let the product refuse its own arguments (an address that is not an
  // address, a name with a space in it) before anything is applied.
  // Building the probe is the only way to ask it, and building one is
  // free — no process, no socket, no map.
  if (it->second.second == nullptr) {
    return std::unexpected(std::format(
        "'{}' is declared on this box but has no implementation",
        tokens[0]));
  }
  if (it->second.second(args) == nullptr) {
    return std::unexpected(
        std::format("`{}` does not accept {}", FormatGrammar(spec),
                    Join(args, " ")));
  }

  HealthCheck c;
  c.kind = spec.kind;
  c.args = args;
  c.text = Join(tokens, " ");
  c.repeatable = spec.repeatable;
  return c;
}

auto HealthRegistry::Build(const HealthCheck &check) const
    -> std::unique_ptr<Probe> {
  if (check.kind == "script") {
    return std::make_unique<ScriptProbe>(check.args);
  }
  auto it = impl_->probes.find(check.kind);
  if (it == impl_->probes.end() || it->second.second == nullptr) {
    return nullptr;
  }
  return it->second.second(check.args);
}

auto RunScriptCheck(const std::vector<std::string> &argv,
                    const HealthContext &ctx) -> HealthResult {
  HealthResult out;
  if (argv.empty()) {
    out.verdict = HealthVerdict::kCouldNotRun;
    out.detail = "no program to run";
    return out;
  }

  // A pipe closed by exec is how the parent learns that execv failed:
  // the child cannot report through an exit status, because a failed
  // exec leaves it as a fork of US and any status it invents is a
  // status a real check could also produce.
  int fds[2] = {-1, -1};
  if (pipe(fds) != 0) {
    out.verdict = HealthVerdict::kCouldNotRun;
    out.detail = std::format("cannot create a pipe: {}",
                             std::strerror(errno));
    return out;
  }
  if (fcntl(fds[1], F_SETFD, FD_CLOEXEC) != 0) {
    close(fds[0]);
    close(fds[1]);
    out.verdict = HealthVerdict::kCouldNotRun;
    out.detail = "cannot set close-on-exec on the status pipe";
    return out;
  }

  std::vector<char *> raw;
  raw.reserve(argv.size() + 1);
  for (const auto &a : argv) {
    raw.push_back(const_cast<char *>(a.c_str()));
  }
  raw.push_back(nullptr);

  const pid_t pid = fork();
  if (pid < 0) {
    close(fds[0]);
    close(fds[1]);
    out.verdict = HealthVerdict::kCouldNotRun;
    out.detail = std::format("cannot fork: {}", std::strerror(errno));
    return out;
  }
  if (pid == 0) {
    // Own process group, so the timeout can kill the whole pipeline.
    setpgid(0, 0);
    close(fds[0]);
    execv(raw[0], raw.data());
    const int err = errno;
    ssize_t ignored = write(fds[1], &err, sizeof(err));
    (void)ignored;
    _exit(127);
  }

  close(fds[1]);
  // Race-free from both sides: the parent sets it too, because the
  // child may be killed before it reaches its own setpgid.
  setpgid(pid, pid);

  const auto started = std::chrono::steady_clock::now();
  int status = 0;
  bool reaped = false;
  bool killed_for_time = false;
  bool aborted = false;
  while (true) {
    const pid_t r = waitpid(pid, &status, WNOHANG);
    if (r == pid) {
      reaped = true;
      break;
    }
    if (r < 0 && errno != EINTR) break;
    const auto elapsed = std::chrono::duration_cast<
        std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                   started);
    if (!killed_for_time && ctx.timeout.count() > 0 &&
        elapsed >= ctx.timeout) {
      killed_for_time = true;
      kill(-pid, SIGKILL);
    }
    if (!killed_for_time && !aborted && ctx.Aborted()) {
      aborted = true;
      kill(-pid, SIGKILL);
    }
    std::this_thread::sleep_for(kPollInterval);
  }

  int exec_errno = 0;
  ssize_t got = read(fds[0], &exec_errno, sizeof(exec_errno));
  close(fds[0]);

  if (got == static_cast<ssize_t>(sizeof(exec_errno))) {
    out.verdict = HealthVerdict::kCouldNotRun;
    out.detail = std::format("cannot run {}: {}", argv[0],
                             std::strerror(exec_errno));
    return out;
  }
  if (killed_for_time) {
    out.verdict = HealthVerdict::kTimedOut;
    out.detail = std::format(
        "{} was still running after {} ms and was killed", argv[0],
        ctx.timeout.count());
    return out;
  }
  if (aborted) {
    out.verdict = HealthVerdict::kCouldNotRun;
    out.detail =
        std::format("{} was stopped before it finished", argv[0]);
    return out;
  }
  if (!reaped) {
    out.verdict = HealthVerdict::kCouldNotRun;
    out.detail = std::format("lost track of {}", argv[0]);
    return out;
  }
  if (WIFSIGNALED(status)) {
    out.verdict = HealthVerdict::kUnhealthy;
    out.detail = std::format("{} was killed by signal {}", argv[0],
                             WTERMSIG(status));
    return out;
  }
  if (!WIFEXITED(status)) {
    out.verdict = HealthVerdict::kCouldNotRun;
    out.detail = std::format("{} did not exit normally", argv[0]);
    return out;
  }
  out.exit_code = WEXITSTATUS(status);
  if (out.exit_code == 0) {
    out.verdict = HealthVerdict::kHealthy;
    out.detail = std::format("{} exited 0", argv[0]);
    return out;
  }
  out.verdict = HealthVerdict::kUnhealthy;
  out.detail = std::format("{} exited {}", argv[0], out.exit_code);
  return out;
}

}  // namespace einheit::cli::confd
