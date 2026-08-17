/// @file test_confd_health.cc
/// @brief `commit auto` — the box confirming itself.
///
/// The claim under test is narrow and the tests are shaped to make a
/// vacuous pass impossible: every case asserts what the CHECK did, not
/// only what the commit survived. A test that arms a window, waits, and
/// finds the configuration still applied is satisfied equally by a
/// check that passed and by a check that never ran — those are the two
/// outcomes this feature exists to tell apart.
// Copyright (c) 2026 Einheit Networks

#include <gtest/gtest.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "einheit/cli/confd/health.h"
#include "einheit/cli/confd/memory_backend.h"
#include "einheit/cli/confd/runtime.h"
#include "einheit/cli/confd/store.h"
#include "einheit/cli/protocol/envelope.h"
#include "einheit/cli/schema.h"

namespace einheit::cli::confd {
namespace {

using namespace std::chrono_literals;

auto EmptySchema() -> std::shared_ptr<const schema::Schema> {
  return std::make_shared<const schema::Schema>();
}

auto Req(const std::string &command, std::vector<std::string> args = {},
         std::optional<std::string> session = std::nullopt)
    -> protocol::Request {
  protocol::Request r;
  r.id = "t";
  r.user = "root";
  r.role = "admin";
  r.command = command;
  r.args = std::move(args);
  r.session_id = std::move(session);
  return r;
}

auto DataString(const protocol::Response &r) -> std::string {
  return std::string(r.data.begin(), r.data.end());
}

template <class F>
auto WaitUntil(F pred, std::chrono::milliseconds timeout) -> bool {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    if (pred()) return true;
    std::this_thread::sleep_for(10ms);
  }
  return pred();
}

struct TempDir {
  std::filesystem::path path;
  explicit TempDir(const std::string &name)
      : path(std::filesystem::temp_directory_path() /
             ("einheit_confd_health_" + name + "_" +
              std::to_string(::getpid()))) {
    std::filesystem::remove_all(path);
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::filesystem::remove_all(path);
  }
  auto str() const -> std::string {
    return path.string();
  }
};

// What the fake probe was told to do, and what it actually did. The
// counters are the whole point: they are how a test distinguishes "the
// check passed" from "the check never ran".
struct ProbeLog {
  std::atomic<int> runs{0};
  /// Return healthy from this run number onwards. 0 means never.
  std::atomic<int> healthy_from{1};
  /// Verdict to return before `healthy_from`.
  std::atomic<HealthVerdict> before{HealthVerdict::kNoEvidence};
  /// Block for this long on every evaluation (honouring abort).
  std::atomic<int> block_ms{0};
  /// True once an evaluation saw its abort callback go true.
  std::atomic<bool> saw_abort{false};
  /// The argument the last evaluation was built with.
  std::string arg;
};

class FakeProbe : public Probe {
 public:
  FakeProbe(ProbeLog *log, std::string arg) : log_(log) {
    log_->arg = std::move(arg);
  }

  auto Evaluate(const HealthContext &ctx) -> HealthResult override {
    const int n = ++log_->runs;
    const int block = log_->block_ms.load();
    if (block > 0) {
      const auto until =
          std::chrono::steady_clock::now() + std::chrono::milliseconds(block);
      while (std::chrono::steady_clock::now() < until) {
        if (ctx.Aborted()) {
          log_->saw_abort.store(true);
          HealthResult r;
          r.verdict = HealthVerdict::kCouldNotRun;
          r.detail = "aborted";
          return r;
        }
        std::this_thread::sleep_for(5ms);
      }
    }
    HealthResult r;
    const int from = log_->healthy_from.load();
    if (from > 0 && n >= from) {
      r.verdict = HealthVerdict::kHealthy;
      r.detail = "fake probe says healthy on run " + std::to_string(n);
    } else {
      r.verdict = log_->before.load();
      r.detail = "fake probe run " + std::to_string(n);
    }
    return r;
  }

 private:
  ProbeLog *log_;
};

// A registry holding one fake probe plus the framework's script form.
auto MakeRegistry(ProbeLog *log, bool repeatable = true)
    -> std::shared_ptr<HealthRegistry> {
  auto reg = std::make_shared<HealthRegistry>();
  ProbeSpec spec;
  spec.kind = "fake";
  spec.grammar = {"<what>", "ok"};
  spec.help = "test probe";
  spec.repeatable = repeatable;
  reg->Register(spec, [log](const std::vector<std::string> &args)
                          -> std::unique_ptr<Probe> {
    // A product probe refuses its own arguments at BUILD time, which is
    // parse time — before anything is applied.
    if (args.empty() || args[0] == "rejectme") return nullptr;
    return std::make_unique<FakeProbe>(log, args[0]);
  });
  return reg;
}

auto MakeOpts(std::shared_ptr<HealthRegistry> reg,
              std::chrono::milliseconds interval = 40ms,
              std::chrono::milliseconds timeout = 2s) -> RuntimeOptions {
  RuntimeOptions o;
  o.health = reg;
  o.health_interval = interval;
  o.health_timeout = timeout;
  return o;
}

auto PlainCommit(Runtime &rt, const std::string &k, const std::string &v)
    -> void {
  const auto sid = DataString(rt.HandleRequest(Req("configure")));
  rt.HandleRequest(Req("set", {k, v}, sid));
  ASSERT_EQ(rt.HandleRequest(Req("commit", {}, sid)).status,
            protocol::ResponseStatus::Ok);
}

auto AutoCommit(Runtime &rt, const std::string &k, const std::string &v,
                const std::string &window,
                const std::vector<std::string> &check)
    -> protocol::Response {
  const auto sid = DataString(rt.HandleRequest(Req("configure")));
  rt.HandleRequest(Req("set", {k, v}, sid));
  std::vector<std::string> args{window};
  args.insert(args.end(), check.begin(), check.end());
  return rt.HandleRequest(Req("commit_auto", args, sid));
}

// ~1.5s. Long enough for several evaluations at a 40ms interval.
constexpr const char *kShortWindow = "0.025";

// ---------------------------------------------------------------------
// The grammar, checked before anything is applied.
// ---------------------------------------------------------------------

TEST(CommitAuto, AnUnknownCheckIsRefusedAndNothingIsApplied) {
  ProbeLog log;
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend, MakeOpts(MakeRegistry(&log)));
  PlainCommit(rt, "mode", "active");

  auto r = AutoCommit(rt, "mode", "standby", kShortWindow,
                      {"nosuchprobe", "x"});
  EXPECT_EQ(r.status, protocol::ResponseStatus::Error);
  ASSERT_TRUE(r.error.has_value());
  EXPECT_EQ(r.error->code, "bad_check");
  // The refusal is also the menu.
  EXPECT_NE(r.error->message.find("fake <what> ok"), std::string::npos)
      << r.error->message;
  EXPECT_NE(r.error->message.find("script <path>"), std::string::npos)
      << r.error->message;
  // Nothing was applied, no window was armed, and the check never ran.
  EXPECT_EQ(backend.DeviceState().at("mode"), "active");
  EXPECT_FALSE(rt.PendingConfirmState().armed);
  EXPECT_EQ(log.runs.load(), 0);
}

TEST(CommitAuto, AProbeThatRefusesItsArgumentIsRefusedBeforeTheApply) {
  ProbeLog log;
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend, MakeOpts(MakeRegistry(&log)));
  PlainCommit(rt, "mode", "active");

  auto r = AutoCommit(rt, "mode", "standby", kShortWindow,
                      {"fake", "rejectme", "ok"});
  EXPECT_EQ(r.status, protocol::ResponseStatus::Error);
  EXPECT_EQ(backend.DeviceState().at("mode"), "active");
  EXPECT_FALSE(rt.PendingConfirmState().armed);
}

TEST(CommitAuto, AMistypedLiteralNamesTheWordItExpected) {
  ProbeLog log;
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend, MakeOpts(MakeRegistry(&log)));

  auto r = AutoCommit(rt, "mode", "standby", kShortWindow,
                      {"fake", "wan", "okay"});
  ASSERT_EQ(r.status, protocol::ResponseStatus::Error);
  ASSERT_TRUE(r.error.has_value());
  EXPECT_NE(r.error->message.find("'ok'"), std::string::npos)
      << r.error->message;
  EXPECT_NE(r.error->message.find("'okay'"), std::string::npos)
      << r.error->message;
}

TEST(CommitAuto, ARuntimeWithNoHealthSurfaceRefusesRatherThanDegrades) {
  MemoryBackend backend(EmptySchema());
  // No registry at all — the default.
  Runtime rt(backend);
  PlainCommit(rt, "mode", "active");

  auto r = AutoCommit(rt, "mode", "standby", kShortWindow,
                      {"fake", "wan", "ok"});
  ASSERT_EQ(r.status, protocol::ResponseStatus::Error);
  ASSERT_TRUE(r.error.has_value());
  EXPECT_EQ(r.error->code, "no_health_checks");
  // Refused means refused: no window, and the box is untouched. A
  // silent downgrade to `commit confirmed` would have left the
  // operator with a rollback they could not explain.
  EXPECT_FALSE(rt.PendingConfirmState().armed);
  EXPECT_EQ(backend.DeviceState().at("mode"), "active");
}

// ---------------------------------------------------------------------
// The healthy path — and the proof that the check ran.
// ---------------------------------------------------------------------

TEST(CommitAuto, AHealthyCheckConfirmsAndTheCheckDemonstrablyRan) {
  ProbeLog log;
  log.healthy_from.store(1);
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend, MakeOpts(MakeRegistry(&log)));
  PlainCommit(rt, "mode", "active");

  auto r = AutoCommit(rt, "mode", "standby", kShortWindow,
                      {"fake", "wan", "ok"});
  ASSERT_EQ(r.status, protocol::ResponseStatus::Ok) << DataString(r);
  EXPECT_NE(DataString(r).find("check=fake wan ok"), std::string::npos)
      << DataString(r);

  ASSERT_TRUE(WaitUntil([&] { return !rt.PendingConfirmState().armed; }, 3s));
  // The configuration survived...
  EXPECT_EQ(backend.DeviceState().at("mode"), "standby");
  // ...and it survived BECAUSE the check ran and said so. Without
  // these two assertions this test passes on a build where
  // `commit auto` forgets to arm anything at all.
  EXPECT_GE(log.runs.load(), 1);
  EXPECT_EQ(log.arg, "wan");
  // History is baseline + the auto commit, and no revert commit.
  EXPECT_EQ(rt.HistorySize(), 2u);
}

TEST(CommitAuto, ARepeatableCheckKeepsWatchingForTheWholeWindow) {
  ProbeLog log;
  // Not healthy until the fourth reading — a link that is quiet at t=0
  // and carries traffic later. A single sample at t=0 rolls this box
  // back; that is the defect this case exists for.
  log.healthy_from.store(4);
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend, MakeOpts(MakeRegistry(&log)));
  PlainCommit(rt, "mode", "active");

  ASSERT_EQ(AutoCommit(rt, "mode", "standby", kShortWindow,
                       {"fake", "wan", "ok"})
                .status,
            protocol::ResponseStatus::Ok);

  ASSERT_TRUE(WaitUntil([&] { return !rt.PendingConfirmState().armed; }, 3s));
  EXPECT_EQ(backend.DeviceState().at("mode"), "standby");
  EXPECT_GE(log.runs.load(), 4);
}

TEST(CommitAuto, AScriptIsRunOnceAndIsNotRepeated) {
  TempDir dir("scriptonce");
  const auto marker = (dir.path / "runs").string();
  const auto script = (dir.path / "check.sh").string();
  {
    std::ofstream f(script);
    f << "#!/bin/sh\necho x >> " << marker << "\nexit 1\n";
  }
  std::filesystem::permissions(script,
                               std::filesystem::perms::owner_all);

  ProbeLog log;
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend, MakeOpts(MakeRegistry(&log)));
  PlainCommit(rt, "mode", "active");

  ASSERT_EQ(
      AutoCommit(rt, "mode", "standby", kShortWindow, {"script", script})
          .status,
      protocol::ResponseStatus::Ok);
  // Deadline lapses: exit 1 is not healthy.
  ASSERT_TRUE(WaitUntil(
      [&] { return backend.DeviceState().at("mode") == "active"; }, 5s));

  // Exactly one line: an operator's program is run once under one hard
  // timeout, never re-run on a schedule nobody asked for.
  std::ifstream in(marker);
  int lines = 0;
  std::string line;
  while (std::getline(in, line)) ++lines;
  EXPECT_EQ(lines, 1);
}

// ---------------------------------------------------------------------
// Fail-closed. Each of these must roll back, and each must be
// distinguishable from the others in what the box reports.
// ---------------------------------------------------------------------

TEST(CommitAuto, AFailingCheckLetsTheDeadlineLapseAndTheRollbackRestores) {
  ProbeLog log;
  log.healthy_from.store(0);  // never healthy
  log.before.store(HealthVerdict::kUnhealthy);
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend, MakeOpts(MakeRegistry(&log)));
  PlainCommit(rt, "mode", "active");

  ASSERT_EQ(AutoCommit(rt, "mode", "standby", kShortWindow,
                       {"fake", "wan", "ok"})
                .status,
            protocol::ResponseStatus::Ok);
  EXPECT_EQ(backend.DeviceState().at("mode"), "standby");

  // The evidence is the BACKEND, not the reply: the box is running the
  // previous configuration again.
  ASSERT_TRUE(WaitUntil(
      [&] { return backend.DeviceState().at("mode") == "active"; }, 5s));
  EXPECT_FALSE(rt.PendingConfirmState().armed);
  EXPECT_EQ(rt.HistorySize(), 3u);
  // And it rolled back because the check ran and said no — not because
  // nothing ever looked.
  EXPECT_GE(log.runs.load(), 1);
}

TEST(CommitAuto, AHungCheckIsKilledAtTheHardTimeoutAndTheWindowLapses) {
  TempDir dir("hang");
  const auto script = (dir.path / "hang.sh").string();
  {
    std::ofstream f(script);
    f << "#!/bin/sh\nsleep 300\n";
  }
  std::filesystem::permissions(script,
                               std::filesystem::perms::owner_all);

  ProbeLog log;
  MemoryBackend backend(EmptySchema());
  // Hard timeout well inside the window, so the kill is the timeout's
  // and not the deadline's.
  Runtime rt(backend, MakeOpts(MakeRegistry(&log), 40ms, 300ms));
  PlainCommit(rt, "mode", "active");

  ASSERT_EQ(
      AutoCommit(rt, "mode", "standby", kShortWindow, {"script", script})
          .status,
      protocol::ResponseStatus::Ok);

  // The hang is REPORTED as a hang before the window closes — a dead
  // health check has to be distinguishable from one that answered.
  ASSERT_TRUE(WaitUntil(
      [&] { return rt.PendingConfirmState().check_state == "timed_out"; },
      3s));
  ASSERT_TRUE(WaitUntil(
      [&] { return backend.DeviceState().at("mode") == "active"; }, 5s));
}

TEST(CommitAuto, ACheckKilledMidRunStillRollsBack) {
  ProbeLog log;
  log.healthy_from.store(1);
  // Long enough that the kill lands while it is running.
  log.block_ms.store(5000);
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend, MakeOpts(MakeRegistry(&log), 40ms, 10s));
  PlainCommit(rt, "mode", "active");

  ASSERT_EQ(AutoCommit(rt, "mode", "standby", kShortWindow,
                       {"fake", "wan", "ok"})
                .status,
            protocol::ResponseStatus::Ok);
  // It is in the middle of a check that WOULD have returned healthy.
  ASSERT_TRUE(WaitUntil([&] { return log.runs.load() >= 1; }, 2s));

  // The deadline arrives first and the revert fires anyway: a check
  // still thinking is not a healthy box.
  ASSERT_TRUE(WaitUntil(
      [&] { return backend.DeviceState().at("mode") == "active"; }, 6s));
  EXPECT_FALSE(rt.PendingConfirmState().armed);
}

TEST(CommitAuto, AScriptThatCannotBeExecutedIsCouldNotRunNotUnhealthy) {
  ProbeLog log;
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend, MakeOpts(MakeRegistry(&log)));
  PlainCommit(rt, "mode", "active");

  ASSERT_EQ(AutoCommit(rt, "mode", "standby", kShortWindow,
                       {"script", "/nonexistent/health-check"})
                .status,
            protocol::ResponseStatus::Ok);
  ASSERT_TRUE(WaitUntil(
      [&] {
        return rt.PendingConfirmState().check_state == "could_not_run";
      },
      3s));
  // "we could not ask" is not "the answer was no", and the box says so
  // while still refusing to confirm.
  ASSERT_TRUE(WaitUntil(
      [&] { return backend.DeviceState().at("mode") == "active"; }, 5s));
}

// ---------------------------------------------------------------------
// The operator override, in both directions.
// ---------------------------------------------------------------------

TEST(CommitAuto, TheOperatorCanConfirmEarlyWhileTheCheckIsStillSayingNo) {
  ProbeLog log;
  log.healthy_from.store(0);  // never healthy
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend, MakeOpts(MakeRegistry(&log), 40ms, 2s));
  PlainCommit(rt, "mode", "active");

  ASSERT_EQ(AutoCommit(rt, "mode", "standby", "5",
                       {"fake", "wan", "ok"})
                .status,
            protocol::ResponseStatus::Ok);
  ASSERT_TRUE(WaitUntil([&] { return log.runs.load() >= 1; }, 2s));

  ASSERT_EQ(rt.HandleRequest(Req("confirm")).status,
            protocol::ResponseStatus::Ok);
  EXPECT_FALSE(rt.PendingConfirmState().armed);

  // The window is closed, so the worker stops looking rather than
  // going on burning a probe against a box nobody is watching.
  const int after_confirm = log.runs.load();
  std::this_thread::sleep_for(300ms);
  EXPECT_LE(log.runs.load(), after_confirm + 1);
  EXPECT_EQ(backend.DeviceState().at("mode"), "standby");
}

TEST(CommitAuto, AnOperatorRollbackEndsTheWindowSoNoSecondRevertFires) {
  ProbeLog log;
  log.healthy_from.store(0);
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend, MakeOpts(MakeRegistry(&log), 40ms, 2s));
  PlainCommit(rt, "mode", "active");

  ASSERT_EQ(AutoCommit(rt, "mode", "standby", "5",
                       {"fake", "wan", "ok"})
                .status,
            protocol::ResponseStatus::Ok);
  ASSERT_TRUE(WaitUntil([&] { return log.runs.load() >= 1; }, 2s));

  // Abort now.
  ASSERT_EQ(rt.HandleRequest(Req("rollback_previous")).status,
            protocol::ResponseStatus::Ok);
  EXPECT_EQ(backend.DeviceState().at("mode"), "active");
  // The window is resolved. Leaving it armed would let the auto-revert
  // fire minutes later over whatever the operator chose in the
  // meantime.
  EXPECT_FALSE(rt.PendingConfirmState().armed);
}

TEST(CommitAuto, AHealthyVerdictAfterAnOperatorRollbackConfirmsNothing) {
  ProbeLog log;
  // Healthy only from the third reading, so the operator gets in first.
  log.healthy_from.store(3);
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend, MakeOpts(MakeRegistry(&log), 200ms, 2s));
  PlainCommit(rt, "mode", "active");

  ASSERT_EQ(AutoCommit(rt, "mode", "standby", "5",
                       {"fake", "wan", "ok"})
                .status,
            protocol::ResponseStatus::Ok);
  ASSERT_TRUE(WaitUntil([&] { return log.runs.load() >= 1; }, 2s));
  ASSERT_EQ(rt.HandleRequest(Req("rollback_previous")).status,
            protocol::ResponseStatus::Ok);

  // Give the probe long enough to have reached its healthy reading.
  std::this_thread::sleep_for(700ms);
  EXPECT_EQ(backend.DeviceState().at("mode"), "active");
  EXPECT_FALSE(rt.PendingConfirmState().armed);
}

// ---------------------------------------------------------------------
// Durability and the restart.
// ---------------------------------------------------------------------

TEST(CommitAuto, TheCheckIsRecordedInStatusWhileTheWindowIsOpen) {
  ProbeLog log;
  log.healthy_from.store(0);
  log.before.store(HealthVerdict::kNoEvidence);
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend, MakeOpts(MakeRegistry(&log), 40ms, 2s));
  PlainCommit(rt, "mode", "active");

  ASSERT_EQ(AutoCommit(rt, "mode", "standby", "5",
                       {"fake", "wan", "ok"})
                .status,
            protocol::ResponseStatus::Ok);
  ASSERT_TRUE(WaitUntil([&] { return log.runs.load() >= 2; }, 2s));

  const auto status = DataString(rt.HandleRequest(Req("show_status")));
  EXPECT_NE(status.find("confirm_check=fake wan ok"), std::string::npos)
      << status;
  EXPECT_NE(status.find("confirm_check_state=no_evidence"),
            std::string::npos)
      << status;
  // The run count is what separates "watching" from "armed and
  // forgotten".
  EXPECT_NE(status.find("confirm_check_runs="), std::string::npos)
      << status;
  EXPECT_EQ(status.find("confirm_check_runs=0"), std::string::npos)
      << status;
}

TEST(CommitAuto, APlainConfirmedCommitSaysNobodyIsWatching) {
  ProbeLog log;
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend, MakeOpts(MakeRegistry(&log)));
  const auto sid = DataString(rt.HandleRequest(Req("configure")));
  rt.HandleRequest(Req("set", {"mode", "standby"}, sid));
  ASSERT_EQ(rt.HandleRequest(Req("commit_confirmed", {"5"}, sid)).status,
            protocol::ResponseStatus::Ok);

  const auto status = DataString(rt.HandleRequest(Req("show_status")));
  EXPECT_NE(status.find("confirm_check=<none"), std::string::npos)
      << status;
  EXPECT_EQ(log.runs.load(), 0);
}

TEST(CommitAuto, ARestartAbandonsTheCheckAndSaysSoRatherThanRerunningIt) {
  TempDir dir("restart");
  ProbeLog log;
  log.healthy_from.store(1);  // would confirm instantly if re-run

  {
    MemoryBackend backend(EmptySchema());
    auto opts = MakeOpts(MakeRegistry(&log), 40ms, 2s);
    opts.state_dir = dir.str();
    Runtime rt(backend, opts);
    const auto sid = DataString(rt.HandleRequest(Req("configure")));
    rt.HandleRequest(Req("set", {"mode", "standby"}, sid));
    // Long window, and a probe that blocks past the end of this scope,
    // so the window is still open when the runtime goes away.
    log.block_ms.store(60000);
    ASSERT_EQ(
        rt.HandleRequest(Req("commit_auto", {"5", "fake", "wan", "ok"}, sid))
            .status,
        protocol::ResponseStatus::Ok);
    ASSERT_TRUE(WaitUntil([&] { return log.runs.load() >= 1; }, 2s));
  }

  const int runs_before = log.runs.load();
  log.block_ms.store(0);

  MemoryBackend backend2(EmptySchema());
  auto opts2 = MakeOpts(MakeRegistry(&log), 40ms, 2s);
  opts2.state_dir = dir.str();
  Runtime rt2(backend2, opts2);

  const auto pending = rt2.PendingConfirmState();
  EXPECT_TRUE(pending.armed);
  EXPECT_EQ(pending.check, "fake wan ok");
  EXPECT_EQ(pending.check_state, "abandoned");
  EXPECT_NE(pending.check_detail.find("restarted"), std::string::npos)
      << pending.check_detail;

  // Nothing re-ran it. A confd that is crash-looping must not hand the
  // configuration crashing it a fresh chance on every restart.
  std::this_thread::sleep_for(300ms);
  EXPECT_EQ(log.runs.load(), runs_before);
  EXPECT_TRUE(rt2.PendingConfirmState().armed);
}

TEST(CommitAuto, TheCheckAndItsVerdictSurviveASaveLoadRoundTrip) {
  TempDir dir("store");
  PersistentState st;
  st.pending.armed = true;
  st.pending.rollback_to = 3;
  st.pending.deadline_epoch_ms = 1234567890123;
  st.pending.pending_commit = 4;
  st.pending.check = "counter wan_total increasing";
  st.pending.check_state = "no_evidence";
  st.pending.check_detail = "wan_total has not moved from 12";
  st.pending.check_runs = 7;
  ASSERT_TRUE(SaveState(dir.str(), st).has_value());

  auto back = LoadState(dir.str());
  ASSERT_TRUE(back.has_value());
  EXPECT_EQ(back->pending.check, "counter wan_total increasing");
  EXPECT_EQ(back->pending.check_state, "no_evidence");
  EXPECT_EQ(back->pending.check_detail, "wan_total has not moved from 12");
  EXPECT_EQ(back->pending.check_runs, 7);
  // And the fields that were there before are untouched.
  EXPECT_TRUE(back->pending.armed);
  EXPECT_EQ(back->pending.rollback_to, 3u);
  EXPECT_EQ(back->pending.pending_commit, 4u);
}

TEST(CommitAuto, AStateFileWrittenBeforeThisFeatureLoadsWithNoCheck) {
  TempDir dir("oldstate");
  {
    std::ofstream f(dir.path / "confd.state");
    f << "NEXT_REV 2\nPENDING 1 1 99 2\nRUN mode standby\n";
  }
  auto back = LoadState(dir.str());
  ASSERT_TRUE(back.has_value());
  EXPECT_TRUE(back->pending.armed);
  EXPECT_TRUE(back->pending.check.empty());
  EXPECT_TRUE(back->pending.check_state.empty());
}

// ---------------------------------------------------------------------
// The script runner on its own.
// ---------------------------------------------------------------------

TEST(RunScriptCheck, ExitZeroIsTheOnlyHealthyOutcome) {
  HealthContext ctx;
  ctx.timeout = 5s;
  auto ok = RunScriptCheck({"/bin/sh", "-c", "exit 0"}, ctx);
  EXPECT_EQ(ok.verdict, HealthVerdict::kHealthy);
  EXPECT_EQ(ok.exit_code, 0);

  auto bad = RunScriptCheck({"/bin/sh", "-c", "exit 3"}, ctx);
  EXPECT_EQ(bad.verdict, HealthVerdict::kUnhealthy);
  EXPECT_EQ(bad.exit_code, 3);
  EXPECT_NE(bad.detail.find("3"), std::string::npos);
}

TEST(RunScriptCheck, ACrashIsUnhealthyAndNamesTheSignal) {
  HealthContext ctx;
  ctx.timeout = 5s;
  auto r = RunScriptCheck({"/bin/sh", "-c", "kill -SEGV $$"}, ctx);
  EXPECT_EQ(r.verdict, HealthVerdict::kUnhealthy);
  EXPECT_NE(r.detail.find("signal"), std::string::npos) << r.detail;
}

TEST(RunScriptCheck, TheTimeoutKillsTheWholeProcessGroup) {
  TempDir dir("pgroup");
  const auto marker = (dir.path / "orphan-was-alive").string();
  const auto script = (dir.path / "spawn.sh").string();
  {
    // The shell backgrounds a child that would touch the marker after
    // the shell itself is long gone. Killing only the shell leaves it
    // running; killing the group does not.
    std::ofstream f(script);
    f << "#!/bin/sh\n(sleep 1; echo x > " << marker << ") &\nsleep 60\n";
  }
  std::filesystem::permissions(script,
                               std::filesystem::perms::owner_all);

  HealthContext ctx;
  ctx.timeout = 200ms;
  auto r = RunScriptCheck({script}, ctx);
  EXPECT_EQ(r.verdict, HealthVerdict::kTimedOut);

  std::this_thread::sleep_for(1500ms);
  EXPECT_FALSE(std::filesystem::exists(marker))
      << "the backgrounded child outlived the timeout — only the shell "
         "was killed, not its process group";
}

TEST(RunScriptCheck, AProgramThatIsNotThereIsCouldNotRun) {
  HealthContext ctx;
  ctx.timeout = 5s;
  auto r = RunScriptCheck({"/nonexistent/nope"}, ctx);
  EXPECT_EQ(r.verdict, HealthVerdict::kCouldNotRun);
  // Never kUnhealthy: "we could not ask" is not "the answer was no",
  // and the exit status a failed exec would otherwise report (127) is
  // one a real check could also produce.
  EXPECT_NE(r.detail.find("/nonexistent/nope"), std::string::npos);
}

TEST(HealthVerdictWords, AnUnknownWordIsNeverHealthy) {
  EXPECT_EQ(HealthVerdictFromWord("healthy"), HealthVerdict::kHealthy);
  EXPECT_EQ(HealthVerdictFromWord("no_evidence"),
            HealthVerdict::kNoEvidence);
  EXPECT_EQ(HealthVerdictFromWord("something_a_newer_build_knows"),
            HealthVerdict::kCouldNotRun);
  EXPECT_EQ(HealthVerdictFromWord(""), HealthVerdict::kCouldNotRun);
}

TEST(HealthRegistryParse, ARelativeScriptPathIsRefused) {
  ProbeLog log;
  auto reg = MakeRegistry(&log);
  auto r = reg->Parse({"script", "check.sh"});
  ASSERT_FALSE(r.has_value());
  EXPECT_NE(r.error().find("absolute"), std::string::npos) << r.error();
}

}  // namespace
}  // namespace einheit::cli::confd
