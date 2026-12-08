/// @file test_confd_runtime.cc
/// @brief Behavioural tests for the confd runtime driven through its
/// transport-agnostic HandleRequest core, against the fake-hardware
/// MemoryBackend. Assertions observe real device state changes — a
/// stub that returned Ok without applying would fail them.
// Copyright (c) 2026 Einheit Networks

#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

#include "einheit/cli/confd/config_backend.h"
#include "einheit/cli/confd/memory_backend.h"
#include "einheit/cli/confd/runtime.h"
#include "einheit/cli/protocol/envelope.h"
#include "einheit/cli/schema.h"

namespace einheit::cli::confd {
namespace {

// A permissive schema so `set` validation accepts arbitrary paths in
// these lifecycle tests. An empty schema treats unknown paths as
// free-form strings.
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

// Drive a full configure/set/commit and return the issued session id.
auto Configure(Runtime &rt) -> std::string {
  auto r = rt.HandleRequest(Req("configure"));
  EXPECT_EQ(r.status, protocol::ResponseStatus::Ok);
  return DataString(r);
}

TEST(ConfdRuntime, CommitProgramsTheDevice) {
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend);

  const auto sid = Configure(rt);
  ASSERT_FALSE(sid.empty());

  // Before commit the device is untouched.
  EXPECT_TRUE(backend.DeviceState().empty());

  auto set = rt.HandleRequest(Req("set", {"hostname", "einheit-1"}, sid));
  EXPECT_EQ(set.status, protocol::ResponseStatus::Ok);

  // Still untouched — set only edits the candidate.
  EXPECT_TRUE(backend.DeviceState().empty());

  auto commit = rt.HandleRequest(Req("commit", {}, sid));
  ASSERT_EQ(commit.status, protocol::ResponseStatus::Ok);

  // Now the box actually holds the config.
  auto dev = backend.DeviceState();
  EXPECT_EQ(dev["hostname"], "einheit-1");
  EXPECT_EQ(backend.ApplyCount(), 1);
  EXPECT_EQ(rt.HistorySize(), 1u);
}

TEST(ConfdRuntime, SetRequiresMatchingSession) {
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend);
  Configure(rt);
  // Wrong session id is rejected.
  auto set = rt.HandleRequest(Req("set", {"a", "b"}, "wrong"));
  EXPECT_EQ(set.status, protocol::ResponseStatus::Error);
  ASSERT_TRUE(set.error.has_value());
  EXPECT_EQ(set.error->code, "no_session");
}

TEST(ConfdRuntime, SecondConfigureIsRefused) {
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend);
  Configure(rt);
  auto second = rt.HandleRequest(Req("configure"));
  EXPECT_EQ(second.status, protocol::ResponseStatus::Error);
  ASSERT_TRUE(second.error.has_value());
  EXPECT_EQ(second.error->code, "session_busy");
}

TEST(ConfdRuntime, RollbackCandidateDiscardsEdits) {
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend);
  auto sid = Configure(rt);
  rt.HandleRequest(Req("set", {"hostname", "gone"}, sid));
  auto rb = rt.HandleRequest(Req("rollback", {"candidate"}, sid));
  EXPECT_EQ(rb.status, protocol::ResponseStatus::Ok);
  // Nothing was applied; a fresh configure works (session released).
  EXPECT_TRUE(backend.DeviceState().empty());
  auto sid2 = Configure(rt);
  EXPECT_FALSE(sid2.empty());
}

TEST(ConfdRuntime, RollbackPreviousReappliesPriorCommit) {
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend);

  auto s1 = Configure(rt);
  rt.HandleRequest(Req("set", {"mode", "active"}, s1));
  rt.HandleRequest(Req("commit", {}, s1));
  EXPECT_EQ(backend.DeviceState()["mode"], "active");

  auto s2 = Configure(rt);
  rt.HandleRequest(Req("set", {"mode", "standby"}, s2));
  rt.HandleRequest(Req("commit", {}, s2));
  EXPECT_EQ(backend.DeviceState()["mode"], "standby");

  // rollback previous re-applies commit 1's candidate as a new commit.
  auto rb = rt.HandleRequest(Req("rollback_previous"));
  ASSERT_EQ(rb.status, protocol::ResponseStatus::Ok);
  EXPECT_EQ(backend.DeviceState()["mode"], "active");
  EXPECT_EQ(rt.HistorySize(), 3u);
}

TEST(ConfdRuntime, RollbackToSpecificRevision) {
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend);
  auto s1 = Configure(rt);
  rt.HandleRequest(Req("set", {"n", "1"}, s1));
  auto c1 = rt.HandleRequest(Req("commit", {}, s1));
  // commit_id=1
  EXPECT_EQ(DataString(c1), "commit_id=1");

  auto s2 = Configure(rt);
  rt.HandleRequest(Req("set", {"n", "2"}, s2));
  rt.HandleRequest(Req("commit", {}, s2));
  EXPECT_EQ(backend.DeviceState()["n"], "2");

  auto rb = rt.HandleRequest(Req("rollback_to", {"1"}));
  ASSERT_EQ(rb.status, protocol::ResponseStatus::Ok);
  EXPECT_EQ(backend.DeviceState()["n"], "1");
}

TEST(ConfdRuntime, FailedApplyDoesNotAdvanceRunning) {
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend);

  auto s1 = Configure(rt);
  rt.HandleRequest(Req("set", {"k", "good"}, s1));
  rt.HandleRequest(Req("commit", {}, s1));
  EXPECT_EQ(backend.DeviceState()["k"], "good");

  auto s2 = Configure(rt);
  rt.HandleRequest(Req("set", {"k", "bad"}, s2));
  backend.FailNextApply();
  auto commit = rt.HandleRequest(Req("commit", {}, s2));
  EXPECT_EQ(commit.status, protocol::ResponseStatus::Error);
  ASSERT_TRUE(commit.error.has_value());
  EXPECT_EQ(commit.error->code, "apply_failed");

  // Running state held at the last good commit; device unchanged.
  EXPECT_EQ(backend.DeviceState()["k"], "good");
  EXPECT_EQ(rt.HistorySize(), 1u);

  // Session survives so the operator can retry; a retry succeeds.
  auto retry = rt.HandleRequest(Req("commit", {}, s2));
  EXPECT_EQ(retry.status, protocol::ResponseStatus::Ok);
  EXPECT_EQ(backend.DeviceState()["k"], "bad");
}

TEST(ConfdRuntime, ShowConfigAndCommitsReflectState) {
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend);
  auto s1 = Configure(rt);
  rt.HandleRequest(Req("set", {"hostname", "h1"}, s1));
  rt.HandleRequest(Req("commit", {}, s1));

  auto cfg = rt.HandleRequest(Req("show_config"));
  EXPECT_NE(DataString(cfg).find("hostname=h1"), std::string::npos);

  auto commits = rt.HandleRequest(Req("show_commits"));
  EXPECT_NE(DataString(commits).find("commit_id=1"), std::string::npos);
}

// Gap #4: config application must live only in ConfigBackend::Apply,
// reachable only via commit/rollback — never from a read or the render
// surface. Behaviourally: read/show commands never trigger an Apply.
TEST(ConfdRuntime, ReadAndRenderSurfaceNeverApplies) {
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend);
  auto sid = Configure(rt);
  rt.HandleRequest(Req("set", {"hostname", "h"}, sid));
  rt.HandleRequest(Req("commit", {}, sid));
  ASSERT_EQ(backend.ApplyCount(), 1);  // the one commit

  // Every read / status command the render surface is driven from:
  // none of these may reach the box.
  rt.HandleRequest(Req("show_config"));
  rt.HandleRequest(Req("show_config", {"hostname"}));
  rt.HandleRequest(Req("show_commits"));
  rt.HandleRequest(Req("show_commit", {"1"}));
  rt.HandleRequest(Req("show_status"));
  // set edits only the candidate — also no apply.
  auto sid2 = Configure(rt);
  rt.HandleRequest(Req("set", {"hostname", "h2"}, sid2));
  rt.HandleRequest(Req("delete", {"hostname"}, sid2));
  rt.HandleRequest(Req("rollback", {"candidate"}, sid2));

  EXPECT_EQ(backend.ApplyCount(), 1);  // still just the one commit
}

TEST(ConfdRuntime, EmitsAuthoritativeAudit) {
  std::vector<audit::Record> log;
  RuntimeOptions opts;
  opts.audit = [&](const audit::Record &r) { log.push_back(r); };
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend, std::move(opts));

  auto sid = Configure(rt);
  rt.HandleRequest(Req("set", {"hostname", "h"}, sid));
  rt.HandleRequest(Req("commit", {}, sid));

  // configure + set + commit each produced a record.
  ASSERT_GE(log.size(), 3u);
  EXPECT_EQ(log.front().command, "configure");
  EXPECT_EQ(log.back().command, "commit");
  EXPECT_TRUE(log.back().ok);
  EXPECT_EQ(log.back().user, "root");
}

/// A backend that objects to one particular path without refusing it.
class WarningBackend : public MemoryBackend {
 public:
  using MemoryBackend::MemoryBackend;

  auto Warnings(const Candidate &candidate) const
      -> std::vector<std::string> override {
    if (candidate.values.contains("mgmt.address")) {
      return {"this changes the address you are connected on"};
    }
    return {};
  }
};

TEST(ConfdRuntime, BackendWarningsReachTheOperatorBeforeTheyCommit) {
  WarningBackend backend(EmptySchema());
  Runtime rt(backend);
  const auto sid = Configure(rt);
  rt.HandleRequest(Req("set", {"mgmt.address", "10.0.0.9/24"}, sid));

  // `show diff` is where a careful operator looks first, so the
  // warning has to be there and not only on the commit response.
  const auto diff = rt.HandleRequest(Req("show_diff", {}, sid));
  EXPECT_NE(DataString(diff).find(
                "!warning=this changes the address you are connected on"),
            std::string::npos)
      << DataString(diff);

  const auto commit = rt.HandleRequest(Req("commit", {}, sid));
  EXPECT_EQ(commit.status, protocol::ResponseStatus::Ok);
  // A warning is not a refusal: the commit still happened.
  EXPECT_NE(DataString(commit).find("commit_id="), std::string::npos);
  EXPECT_NE(DataString(commit).find("!warning="), std::string::npos)
      << DataString(commit);
}

TEST(ConfdRuntime, ABackendWithNothingToSayAddsNoWarningLines) {
  WarningBackend backend(EmptySchema());
  Runtime rt(backend);
  const auto sid = Configure(rt);
  rt.HandleRequest(Req("set", {"hostname", "sw"}, sid));
  const auto commit = rt.HandleRequest(Req("commit", {}, sid));
  EXPECT_EQ(DataString(commit).find("!warning="), std::string::npos)
      << DataString(commit);
}

// A product verb: what the framework does not know is the product's
// to answer, and nothing of the framework's own can be replaced.
TEST(ConfdRuntime, AProductVerbIsAnsweredAndCannotShadowTheFrameworks) {
  MemoryBackend backend(EmptySchema());
  RuntimeOptions opts;
  int staged = 0;
  int shadowed = 0;
  opts.verbs["stage_text"] = [&](const protocol::Request &req) {
    ++staged;
    protocol::Response r;
    const std::string body =
        "digest=" + (req.args.empty() ? std::string("none") : req.args[0]);
    r.data.assign(body.begin(), body.end());
    return r;
  };
  opts.verbs["configure"] = [&](const protocol::Request &) {
    ++shadowed;
    return protocol::Response{};
  };
  Runtime rt(backend, opts);

  auto req = Req("stage_text", {"abc"});
  req.id = "the-id";
  const auto got = rt.HandleRequest(req);
  EXPECT_EQ(got.status, protocol::ResponseStatus::Ok);
  EXPECT_EQ(DataString(got), "digest=abc");
  // The reply answers the request that asked, whatever the handler
  // left in the id.
  EXPECT_EQ(got.id, "the-id");
  EXPECT_EQ(staged, 1);

  const auto sid = Configure(rt);
  EXPECT_FALSE(sid.empty());
  EXPECT_EQ(shadowed, 0);

  const auto unknown = rt.HandleRequest(Req("no_such_verb"));
  EXPECT_EQ(unknown.status, protocol::ResponseStatus::Error);
}

// The commit guard: the product's say over every apply a client asks
// for, before the backend is touched.
TEST(ConfdRuntime, TheCommitGuardRefusesBeforeAnythingIsApplied) {
  MemoryBackend backend(EmptySchema());
  RuntimeOptions opts;
  std::vector<CommitAsk> asked;
  bool refuse = true;
  opts.commit_guard = [&](const protocol::Request &req, const CommitAsk &ask)
      -> std::optional<protocol::ResponseError> {
    asked.push_back(ask);
    if (!refuse) return std::nullopt;
    const auto it = req.flags.find("comment");
    if (it != req.flags.end() && !it->second.empty()) return std::nullopt;
    return protocol::ResponseError{"change_rule", "say what it is for",
                                   "set the comment"};
  };
  Runtime rt(backend, opts);
  const auto sid = Configure(rt);
  ASSERT_EQ(rt.HandleRequest(Req("set", {"hostname", "a"}, sid)).status,
            protocol::ResponseStatus::Ok);

  const auto plain = rt.HandleRequest(Req("commit", {}, sid));
  ASSERT_EQ(plain.status, protocol::ResponseStatus::Error);
  EXPECT_EQ(plain.error->code, "change_rule");
  EXPECT_EQ(plain.error->message, "say what it is for");
  EXPECT_EQ(plain.error->hint, "set the comment");
  EXPECT_EQ(backend.ApplyCount(), 0);
  EXPECT_EQ(rt.HistorySize(), 0u);
  ASSERT_EQ(asked.size(), 1u);
  EXPECT_FALSE(asked[0].confirmed);

  const auto confirmed = rt.HandleRequest(Req("commit_confirmed", {"3"}, sid));
  ASSERT_EQ(confirmed.status, protocol::ResponseStatus::Error);
  EXPECT_EQ(backend.ApplyCount(), 0);
  EXPECT_FALSE(rt.PendingConfirmState().armed);
  ASSERT_EQ(asked.size(), 2u);
  EXPECT_TRUE(asked[1].confirmed);
  EXPECT_FALSE(asked[1].automatic);
  EXPECT_EQ(asked[1].window, "3");

  // The session and its candidate are still there: say what was
  // missing and the same commit goes through.
  auto with = Req("commit_confirmed", {"3"}, sid);
  with.flags["comment"] = "ticket 12";
  const auto ok = rt.HandleRequest(with);
  ASSERT_EQ(ok.status, protocol::ResponseStatus::Ok);
  EXPECT_EQ(backend.ApplyCount(), 1);
  EXPECT_TRUE(rt.PendingConfirmState().armed);

  // Ways out of a change are never the guard's to refuse.
  refuse = true;
  const auto before = asked.size();
  EXPECT_EQ(rt.HandleRequest(Req("confirm")).status,
            protocol::ResponseStatus::Ok);
  EXPECT_EQ(asked.size(), before);
}

// A request that could never have been applied is refused for what is
// wrong with it, and the guard is not asked about it.
TEST(ConfdRuntime, TheCommitGuardIsNotAskedAboutAMalformedCommit) {
  MemoryBackend backend(EmptySchema());
  RuntimeOptions opts;
  int asked = 0;
  opts.commit_guard = [&](const protocol::Request &, const CommitAsk &)
      -> std::optional<protocol::ResponseError> {
    ++asked;
    return std::nullopt;
  };
  Runtime rt(backend, opts);
  EXPECT_EQ(rt.HandleRequest(Req("commit")).error->code, "no_session");
  const auto sid = Configure(rt);
  EXPECT_EQ(rt.HandleRequest(Req("commit_confirmed", {"0"}, sid)).error->code,
            "bad_args");
  EXPECT_EQ(asked, 0);
}

// The first commit a box ever saw, applied with a window, can be
// taken back at once and not only by its deadline.
TEST(ConfdRuntime, TheFirstConfirmedCommitCanBeRolledBackNow) {
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend);
  const auto sid = Configure(rt);
  ASSERT_EQ(rt.HandleRequest(Req("set", {"hostname", "a"}, sid)).status,
            protocol::ResponseStatus::Ok);
  ASSERT_EQ(rt.HandleRequest(Req("commit_confirmed", {"5"}, sid)).status,
            protocol::ResponseStatus::Ok);
  EXPECT_EQ(backend.DeviceState()["hostname"], "a");
  ASSERT_TRUE(rt.PendingConfirmState().armed);

  const auto back = rt.HandleRequest(Req("rollback_previous"));
  ASSERT_EQ(back.status, protocol::ResponseStatus::Ok)
      << (back.error ? back.error->message : "");
  EXPECT_TRUE(backend.DeviceState().empty());
  EXPECT_FALSE(rt.PendingConfirmState().armed);
}

}  // namespace
}  // namespace einheit::cli::confd
