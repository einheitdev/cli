/// @file test_confd_edit_lock.cc
/// @brief Edit-locking behaviour: the lock module itself, and the
/// Runtime semantics built on it.
///
/// The Runtime-level tests deliberately use two Runtimes over ONE state
/// directory, because that is the deployment that makes edit locking
/// necessary in the first place: a product that embeds confd in its CLI
/// binary has one Runtime per logged-in operator, so an in-process flag
/// would let two operators hold two candidates and clobber each other.
// Copyright (c) 2026 Einheit Networks

#include <sys/wait.h>
#include <unistd.h>

#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "einheit/cli/confd/configure_reply.h"
#include "einheit/cli/confd/edit_lock.h"
#include "einheit/cli/confd/memory_backend.h"
#include "einheit/cli/confd/runtime.h"
#include "einheit/cli/protocol/envelope.h"
#include "einheit/cli/schema.h"

namespace einheit::cli::confd {
namespace {

namespace fs = std::filesystem;

// A unique temp state dir per test; removed on destruction.
struct TempDir {
  fs::path path;
  explicit TempDir(const std::string &name)
      : path(fs::temp_directory_path() /
             ("einheit_lock_test_" + name + "_" +
              std::to_string(::getpid()))) {
    fs::remove_all(path);
    fs::create_directories(path);
  }
  ~TempDir() {
    fs::remove_all(path);
  }
  auto str() const -> std::string {
    return path.string();
  }
};

// A pid that is guaranteed not to exist: fork a child, let it exit,
// reap it. Nothing else can be holding a lock under this pid.
auto DeadPid() -> std::int64_t {
  const pid_t pid = ::fork();
  if (pid == 0) ::_exit(0);
  int status = 0;
  ::waitpid(pid, &status, 0);
  return static_cast<std::int64_t>(pid);
}

auto MakeLock(std::string holder, std::string session, std::int64_t pid)
    -> EditLock {
  EditLock l;
  l.holder = std::move(holder);
  l.session_id = std::move(session);
  l.pid = pid;
  l.acquired_at = "2026-07-26T12:00:00Z";
  return l;
}

auto Req(const std::string &command, std::vector<std::string> args = {},
         std::optional<std::string> session = std::nullopt,
         const std::string &user = "root") -> protocol::Request {
  protocol::Request r;
  r.id = "t";
  r.user = user;
  r.role = "admin";
  r.command = command;
  r.args = std::move(args);
  r.session_id = std::move(session);
  return r;
}

auto Body(const protocol::Response &r) -> std::string {
  return std::string(r.data.begin(), r.data.end());
}

// A configure reply's session id is its FIRST LINE; a forced takeover
// puts the displaced holder and the stash name on the lines after it.
auto Session(const protocol::Response &r) -> std::string {
  return SessionIdOf(r.data);
}

auto Ok(const protocol::Response &r) -> bool {
  return r.status == protocol::ResponseStatus::Ok;
}

constexpr const char *kSchemaYaml = R"yaml(
version: 1
product: lock-test

config:
  name:
    type: string
    help: "Free string"
  port:
    type: integer
    range: [1, 100]
    help: "Small int"

types: {}
)yaml";

auto TestSchema() -> std::shared_ptr<const schema::Schema> {
  auto s = schema::LoadSchemaFromString(kSchemaYaml);
  return s ? *s : std::make_shared<const schema::Schema>();
}

// ── The lock module ─────────────────────────────────────────────

TEST(EditLock, FreeDirectoryHasNoHolder) {
  TempDir dir("free");
  auto held = ReadEditLock(dir.str());
  ASSERT_TRUE(held.has_value());
  EXPECT_FALSE(held->has_value());
}

TEST(EditLock, AcquireIsExclusive) {
  TempDir dir("exclusive");
  auto first = AcquireEditLock(
      dir.str(), MakeLock("alice", "s-1", ::getpid()), /*force=*/false);
  ASSERT_TRUE(first.has_value());
  EXPECT_FALSE(first->stolen_from);
  EXPECT_FALSE(first->reclaimed_from);

  auto second = AcquireEditLock(
      dir.str(), MakeLock("bob", "s-2", ::getpid()), /*force=*/false);
  ASSERT_FALSE(second.has_value());
  EXPECT_EQ(second.error().code, LockError::Held);
  // The refusal has to name the holder — an operator who cannot see who
  // is editing has no way forward but to guess.
  EXPECT_NE(second.error().message.find("alice"), std::string::npos);
  EXPECT_NE(second.error().message.find("s-1"), std::string::npos);
  // Short enough to survive the CLI's one-line, truncating error box.
  EXPECT_LT(second.error().message.size(), 78u) << second.error().message;
}

TEST(EditLock, ForceStealsAndReportsPreviousHolder) {
  TempDir dir("force");
  ASSERT_TRUE(AcquireEditLock(dir.str(),
                              MakeLock("alice", "s-1", ::getpid()), false)
                  .has_value());
  auto stolen = AcquireEditLock(
      dir.str(), MakeLock("bob", "s-2", ::getpid()), /*force=*/true);
  ASSERT_TRUE(stolen.has_value());
  ASSERT_TRUE(stolen->stolen_from.has_value());
  EXPECT_EQ(stolen->stolen_from->holder, "alice");
  EXPECT_EQ(stolen->stolen_from->session_id, "s-1");

  auto now = ReadEditLock(dir.str());
  ASSERT_TRUE(now.has_value());
  ASSERT_TRUE(now->has_value());
  EXPECT_EQ((*now)->holder, "bob");
}

TEST(EditLock, StaleLockFromADeadHolderIsReclaimedWithoutForce) {
  TempDir dir("stale");
  const auto dead = DeadPid();
  ASSERT_TRUE(
      AcquireEditLock(dir.str(), MakeLock("ghost", "s-old", dead), false)
          .has_value());
  // No force: "the lock dies with the session" means a holder whose
  // process is gone must not wedge configure mode for everyone else.
  auto taken = AcquireEditLock(
      dir.str(), MakeLock("bob", "s-2", ::getpid()), /*force=*/false);
  ASSERT_TRUE(taken.has_value());
  ASSERT_TRUE(taken->reclaimed_from.has_value());
  EXPECT_EQ(taken->reclaimed_from->holder, "ghost");
  EXPECT_FALSE(taken->stolen_from);
}

TEST(EditLock, UnknownPidCountsAsAlive) {
  // pid 0 means "we cannot probe this"; refusing is the safe answer.
  EXPECT_TRUE(EditLockHolderAlive(MakeLock("who", "s", 0)));
  EXPECT_FALSE(EditLockHolderAlive(MakeLock("ghost", "s", DeadPid())));
  EXPECT_TRUE(EditLockHolderAlive(MakeLock("us", "s", ::getpid())));
}

TEST(EditLock, AZombieHolderIsGoneNotAlive) {
  // kill(pid, 0) succeeds on a zombie, so a holder that was killed but
  // not yet reaped used to read as alive -- forever, in a container
  // whose pid 1 never reaps. That is what failed PtyEditLock on GitHub.
  const pid_t child = ::fork();
  ASSERT_GE(child, 0);
  if (child == 0) ::_exit(0);
  // Deliberately not reaped yet: wait until the kernel marks it Z.
  for (int i = 0; i < 200; ++i) {
    std::ifstream f(std::format("/proc/{}/stat", child));
    std::string line;
    std::getline(f, line);
    const auto close = line.rfind(')');
    if (close != std::string::npos && close + 2 < line.size() &&
        line[close + 2] == 'Z') {
      break;
    }
    ::usleep(5000);
  }
  EXPECT_FALSE(EditLockHolderAlive(MakeLock("zombie", "s", child)));
  TempDir dir("zombie");
  ASSERT_TRUE(AcquireEditLock(dir.str(), MakeLock("zombie", "s-z", child),
                              false)
                  .has_value());
  auto taken = AcquireEditLock(
      dir.str(), MakeLock("bob", "s-2", ::getpid()), /*force=*/false);
  ASSERT_TRUE(taken.has_value());
  ASSERT_TRUE(taken->reclaimed_from.has_value());
  ::waitpid(child, nullptr, 0);
}

TEST(EditLock, ReacquiringOwnSessionRefreshes) {
  TempDir dir("refresh");
  ASSERT_TRUE(AcquireEditLock(dir.str(),
                              MakeLock("alice", "s-1", ::getpid()), false)
                  .has_value());
  auto again = AcquireEditLock(
      dir.str(), MakeLock("alice", "s-1", ::getpid()), /*force=*/false);
  ASSERT_TRUE(again.has_value());
  EXPECT_FALSE(again->stolen_from);
  EXPECT_FALSE(again->reclaimed_from);
}

TEST(EditLock, ReleaseOnlyWorksForTheHolder) {
  TempDir dir("release");
  ASSERT_TRUE(AcquireEditLock(dir.str(),
                              MakeLock("alice", "s-1", ::getpid()), false)
                  .has_value());
  // A session that was force-stolen must not delete the thief's lock on
  // its way out.
  ReleaseEditLock(dir.str(), "s-someone-else");
  auto still = ReadEditLock(dir.str());
  ASSERT_TRUE(still.has_value());
  ASSERT_TRUE(still->has_value());
  EXPECT_EQ((*still)->session_id, "s-1");

  ReleaseEditLock(dir.str(), "s-1");
  auto gone = ReadEditLock(dir.str());
  ASSERT_TRUE(gone.has_value());
  EXPECT_FALSE(gone->has_value());
}

TEST(EditLock, CorruptLockFileIsTreatedAsStaleNotAsALockout) {
  TempDir dir("corrupt");
  std::ofstream(dir.path / "configure.lock") << "garbage\n";
  // A lock file is a record of who is editing, not a security
  // boundary: an unparseable one must not brick configure mode.
  auto taken = AcquireEditLock(
      dir.str(), MakeLock("bob", "s-2", ::getpid()), /*force=*/false);
  ASSERT_TRUE(taken.has_value());
  auto now = ReadEditLock(dir.str());
  ASSERT_TRUE(now.has_value());
  ASSERT_TRUE(now->has_value());
  EXPECT_EQ((*now)->holder, "bob");
}

// ── Runtime semantics ───────────────────────────────────────────

TEST(ConfdEditLock, SecondRuntimeIsRefusedAndTheHolderIsNamed) {
  TempDir dir("two_runtimes");
  MemoryBackend backend(TestSchema());
  RuntimeOptions opts;
  opts.state_dir = dir.str();
  Runtime a(backend, opts);
  Runtime b(backend, opts);

  auto first = a.HandleRequest(Req("configure", {}, std::nullopt, "alice"));
  ASSERT_TRUE(Ok(first));
  auto second = b.HandleRequest(Req("configure", {}, std::nullopt, "bob"));
  ASSERT_FALSE(Ok(second));
  ASSERT_TRUE(second.error.has_value());
  EXPECT_EQ(second.error->code, "session_busy");
  EXPECT_NE(second.error->message.find("alice"), std::string::npos);
  // The way out belongs in `hint`, not appended to `message`: the CLI
  // renders the message on one line and truncates the overflow, which
  // would cut off exactly the actionable half.
  EXPECT_NE(second.error->hint.find("configure force"),
            std::string::npos);
}

TEST(ConfdEditLock, ConfigureForceTakesOverAcrossRuntimes) {
  TempDir dir("force_across");
  MemoryBackend backend(TestSchema());
  RuntimeOptions opts;
  opts.state_dir = dir.str();
  Runtime a(backend, opts);
  Runtime b(backend, opts);

  ASSERT_TRUE(
      Ok(a.HandleRequest(Req("configure", {}, std::nullopt, "alice"))));
  auto stolen =
      b.HandleRequest(Req("configure_force", {}, std::nullopt, "bob"));
  ASSERT_TRUE(Ok(stolen));
  const auto session_b = Session(stolen);
  EXPECT_FALSE(session_b.empty());

  auto held = b.EditLockState();
  ASSERT_TRUE(held.has_value());
  EXPECT_EQ(held->holder, "bob");
  EXPECT_EQ(held->session_id, session_b);
}

TEST(ConfdEditLock, AStolenSessionCannotCommit) {
  TempDir dir("stolen_commit");
  MemoryBackend backend(TestSchema());
  RuntimeOptions opts;
  opts.state_dir = dir.str();
  Runtime a(backend, opts);
  Runtime b(backend, opts);

  auto opened = a.HandleRequest(Req("configure", {}, std::nullopt, "alice"));
  ASSERT_TRUE(Ok(opened));
  const auto session_a = Session(opened);
  ASSERT_TRUE(Ok(a.HandleRequest(Req("set", {"name", "alice-was-here"},
                                     session_a, "alice"))));

  ASSERT_TRUE(Ok(
      b.HandleRequest(Req("configure_force", {}, std::nullopt, "bob"))));

  // Alice's candidate must not reach the box: she lost the lock, and
  // committing anyway would silently discard whatever bob is doing.
  auto commit =
      a.HandleRequest(Req("commit", {}, session_a, "alice"));
  ASSERT_FALSE(Ok(commit));
  ASSERT_TRUE(commit.error.has_value());
  EXPECT_EQ(commit.error->code, "lock_lost");
  EXPECT_NE(commit.error->hint.find("bob"), std::string::npos);
  EXPECT_NE(commit.error->hint.find("configure force"),
            std::string::npos);
  EXPECT_EQ(backend.ApplyCount(), 0);
  EXPECT_FALSE(backend.DeviceState().contains("name"));
}

TEST(ConfdEditLock, CommitReleasesTheLock) {
  TempDir dir("commit_release");
  MemoryBackend backend(TestSchema());
  RuntimeOptions opts;
  opts.state_dir = dir.str();
  Runtime a(backend, opts);
  Runtime b(backend, opts);

  auto opened = a.HandleRequest(Req("configure", {}, std::nullopt, "alice"));
  ASSERT_TRUE(Ok(opened));
  ASSERT_TRUE(
      Ok(a.HandleRequest(Req("commit", {}, Session(opened), "alice"))));
  EXPECT_FALSE(a.EditLockState().has_value());
  // bob can now edit without forcing.
  EXPECT_TRUE(
      Ok(b.HandleRequest(Req("configure", {}, std::nullopt, "bob"))));
}

TEST(ConfdEditLock, RollbackCandidateReleasesTheLock) {
  TempDir dir("rollback_release");
  MemoryBackend backend(TestSchema());
  RuntimeOptions opts;
  opts.state_dir = dir.str();
  Runtime a(backend, opts);
  Runtime b(backend, opts);

  auto opened = a.HandleRequest(Req("configure", {}, std::nullopt, "alice"));
  ASSERT_TRUE(Ok(opened));
  // This is the path `exit` takes out of configure mode, so it is the
  // one that decides whether leaving the shell frees the lock.
  ASSERT_TRUE(Ok(a.HandleRequest(
      Req("rollback", {"candidate"}, Session(opened), "alice"))));
  EXPECT_FALSE(a.EditLockState().has_value());
  EXPECT_TRUE(
      Ok(b.HandleRequest(Req("configure", {}, std::nullopt, "bob"))));
}

TEST(ConfdEditLock, TheLockDiesWithTheRuntime) {
  TempDir dir("runtime_death");
  MemoryBackend backend(TestSchema());
  RuntimeOptions opts;
  opts.state_dir = dir.str();
  {
    Runtime a(backend, opts);
    ASSERT_TRUE(
        Ok(a.HandleRequest(Req("configure", {}, std::nullopt, "alice"))));
  }
  auto held = ReadEditLock(dir.str());
  ASSERT_TRUE(held.has_value());
  EXPECT_FALSE(held->has_value());

  Runtime b(backend, opts);
  EXPECT_TRUE(
      Ok(b.HandleRequest(Req("configure", {}, std::nullopt, "bob"))));
}

TEST(ConfdEditLock, ShowStatusReportsTheHolder) {
  TempDir dir("status");
  MemoryBackend backend(TestSchema());
  RuntimeOptions opts;
  opts.state_dir = dir.str();
  Runtime rt(backend, opts);

  auto free_status = Body(rt.HandleRequest(Req("show_status")));
  EXPECT_NE(free_status.find("lock_holder=<none>"), std::string::npos);

  auto opened = rt.HandleRequest(Req("configure", {}, std::nullopt, "alice"));
  ASSERT_TRUE(Ok(opened));
  auto busy_status = Body(rt.HandleRequest(Req("show_status")));
  EXPECT_NE(busy_status.find("lock_holder=alice"), std::string::npos);
  EXPECT_NE(busy_status.find("lock_session=" + Session(opened)),
            std::string::npos);
  EXPECT_NE(busy_status.find("lock_since="), std::string::npos);
}

TEST(ConfdEditLock, InMemoryRuntimeStillRefusesASecondConfigure) {
  // No state dir: the lock degrades to a process-local flag, which is
  // still the whole story for a single-process daemon.
  MemoryBackend backend(TestSchema());
  Runtime rt(backend, {});
  ASSERT_TRUE(
      Ok(rt.HandleRequest(Req("configure", {}, std::nullopt, "alice"))));
  auto second =
      rt.HandleRequest(Req("configure", {}, std::nullopt, "bob"));
  ASSERT_FALSE(Ok(second));
  EXPECT_EQ(second.error->code, "session_busy");
  EXPECT_NE(second.error->message.find("alice"), std::string::npos);
  EXPECT_NE(second.error->hint.find("configure force"),
            std::string::npos);

  auto forced =
      rt.HandleRequest(Req("configure_force", {}, std::nullopt, "bob"));
  EXPECT_TRUE(Ok(forced));
}

TEST(ConfdEditLock, ForcedTakeoverDiscardsThePreviousCandidateFromTheSession) {
  MemoryBackend backend(TestSchema());
  Runtime rt(backend, {});
  auto opened = rt.HandleRequest(Req("configure", {}, std::nullopt, "alice"));
  ASSERT_TRUE(Ok(opened));
  ASSERT_TRUE(Ok(rt.HandleRequest(
      Req("set", {"name", "alice-draft"}, Session(opened), "alice"))));

  auto forced =
      rt.HandleRequest(Req("configure_force", {}, std::nullopt, "bob"));
  ASSERT_TRUE(Ok(forced));
  const auto session_b = Session(forced);
  // bob's candidate is seeded from running, not inherited from alice.
  auto diff = Body(rt.HandleRequest(Req("show_diff", {}, session_b, "bob")));
  EXPECT_NE(diff.find("nothing to commit"), std::string::npos);

  ASSERT_TRUE(Ok(rt.HandleRequest(Req("commit", {}, session_b, "bob"))));
  EXPECT_FALSE(backend.DeviceState().contains("name"));
}

TEST(ConfdEditLock, ASecondRuntimeSeesCommitsMadeByTheFirst) {
  // Two processes over one store: the second must adopt the first's
  // commits when it opens a session, or it seeds a candidate from a
  // stale running config and its commit silently reverts the other
  // operator's work.
  TempDir dir("cross_process_state");
  MemoryBackend backend(TestSchema());
  RuntimeOptions opts;
  opts.state_dir = dir.str();
  Runtime a(backend, opts);
  Runtime b(backend, opts);

  auto opened = a.HandleRequest(Req("configure", {}, std::nullopt, "alice"));
  ASSERT_TRUE(Ok(opened));
  ASSERT_TRUE(Ok(a.HandleRequest(
      Req("set", {"name", "from-alice"}, Session(opened), "alice"))));
  ASSERT_TRUE(
      Ok(a.HandleRequest(Req("commit", {}, Session(opened), "alice"))));

  auto opened_b = b.HandleRequest(Req("configure", {}, std::nullopt, "bob"));
  ASSERT_TRUE(Ok(opened_b));
  EXPECT_EQ(b.Running().at("name"), "from-alice");
  ASSERT_TRUE(Ok(b.HandleRequest(
      Req("set", {"port", "42"}, Session(opened_b), "bob"))));
  ASSERT_TRUE(
      Ok(b.HandleRequest(Req("commit", {}, Session(opened_b), "bob"))));
  // bob's commit carries alice's change forward instead of dropping it.
  EXPECT_EQ(backend.DeviceState().at("name"), "from-alice");
  EXPECT_EQ(backend.DeviceState().at("port"), "42");
}

// ── Whose process the lock is really about ──────────────────────
//
// docs/EDIT_LOCK.md finding 1. On a daemon-hosted confd the lock's own
// PID field is the DAEMON's, and a daemon is alive whenever anybody
// can read the lock at all — so the stale rule could never fire on the
// one deployment where a client dying is the common failure.

TEST(EditLock, ADeadClientBehindALiveHostIsStale) {
  auto lock = MakeLock("alice", "s-1", static_cast<std::int64_t>(::getpid()));
  // The host process is this very test — as alive as a process gets.
  ASSERT_EQ(EditLockHolderLiveness(lock), HolderLiveness::kAlive);
  // Now the operator's own CLI is named, and it is gone.
  lock.client.pid = DeadPid();
  lock.client.host = LocalHostId();
  lock.client.start_ticks = 0;
  EXPECT_EQ(EditLockHolderLiveness(lock), HolderLiveness::kGone);
  EXPECT_FALSE(EditLockHolderAlive(lock));
}

TEST(EditLock, ARecycledClientPidIsNotTheHolder) {
  // A pid alone is recycled. Without the start-time check a dead
  // holder reads as live for the rest of the box's uptime, which is
  // the same wedged box the stale rule exists to prevent.
  auto lock = MakeLock("alice", "s-1", 0);
  lock.client.pid = static_cast<std::int64_t>(::getpid());
  lock.client.host = LocalHostId();
  const auto real = ProcessStartTicks(lock.client.pid);
  ASSERT_TRUE(real.has_value());
  lock.client.start_ticks = *real;
  EXPECT_EQ(EditLockHolderLiveness(lock), HolderLiveness::kAlive);
  lock.client.start_ticks = *real + 1;
  EXPECT_EQ(EditLockHolderLiveness(lock), HolderLiveness::kGone);
}

TEST(EditLock, AClientOnAnotherMachineIsCannotTellRatherThanAlive) {
  auto lock = MakeLock("alice", "s-1", 0);
  // A pid on another box is not a pid we can ask about, and probing it
  // locally would answer about whatever happens to hold that number
  // here.
  lock.client.pid = static_cast<std::int64_t>(::getpid());
  lock.client.host = "some-other-machine-id";
  EXPECT_EQ(EditLockHolderLiveness(lock), HolderLiveness::kUnknown);
  // Unknown still refuses: safe is not the same as true, and the word
  // is what tells them apart.
  EXPECT_TRUE(EditLockHolderAlive(lock));
  EXPECT_EQ(HolderLivenessWord(HolderLiveness::kUnknown), "cannot tell");
}

TEST(EditLock, ClientIdentitySurvivesTheLockFile) {
  TempDir dir("client_identity_roundtrip");
  auto want = MakeLock("alice", "s-1", 4242);
  want.client = SelfClientIdentity();
  want.editor = "nano";
  ASSERT_TRUE(AcquireEditLock(dir.str(), want, false).has_value());
  auto read = ReadEditLock(dir.str());
  ASSERT_TRUE(read.has_value());
  ASSERT_TRUE(read->has_value());
  EXPECT_EQ((*read)->client.pid, want.client.pid);
  EXPECT_EQ((*read)->client.start_ticks, want.client.start_ticks);
  EXPECT_EQ((*read)->client.host, want.client.host);
  EXPECT_EQ((*read)->editor, "nano");
}

TEST(EditLock, AnEditorCanBeRecordedAgainstTheLockAndCleared) {
  TempDir dir("lock_editor");
  auto want = MakeLock("alice", "s-1", 4242);
  ASSERT_TRUE(AcquireEditLock(dir.str(), want, false).has_value());
  ASSERT_TRUE(SetEditLockEditor(dir.str(), "s-1", "vi").has_value());
  auto read = ReadEditLock(dir.str());
  ASSERT_TRUE(read && read->has_value());
  EXPECT_EQ((*read)->editor, "vi");
  // Somebody else's session must not be able to annotate this lock.
  ASSERT_TRUE(SetEditLockEditor(dir.str(), "s-2", "emacs").has_value());
  read = ReadEditLock(dir.str());
  ASSERT_TRUE(read && read->has_value());
  EXPECT_EQ((*read)->editor, "vi");
  ASSERT_TRUE(SetEditLockEditor(dir.str(), "s-1", "").has_value());
  read = ReadEditLock(dir.str());
  ASSERT_TRUE(read && read->has_value());
  EXPECT_TRUE((*read)->editor.empty());
}

TEST(ConfdEditLock, ADeadClientsLockIsReclaimedByADaemonHostedRuntime) {
  // The whole of finding 1 in one scenario: ONE Runtime (a daemon) and
  // two clients. Without client identity the second `configure` is
  // refused forever, because the pid in the lock is the daemon's own.
  TempDir dir("dead_client_reclaim");
  MemoryBackend backend(TestSchema());
  RuntimeOptions opts;
  opts.state_dir = dir.str();
  Runtime rt(backend, opts);

  auto first = Req("configure", {}, std::nullopt, "alice");
  const auto dead = DeadPid();
  first.flags["client_pid"] = std::to_string(dead);
  first.flags["client_start"] = "0";
  first.flags["client_host"] = LocalHostId();
  ASSERT_TRUE(Ok(rt.HandleRequest(first)));

  auto second = Req("configure", {}, std::nullopt, "bob");
  second.flags["client_pid"] = std::to_string(::getpid());
  second.flags["client_host"] = LocalHostId();
  auto got = rt.HandleRequest(second);
  EXPECT_TRUE(Ok(got)) << (got.error ? got.error->message : "");
  auto held = rt.EditLockState();
  ASSERT_TRUE(held.has_value());
  EXPECT_EQ(held->holder, "bob");
}

// ── Force never discards ────────────────────────────────────────

TEST(ConfdEditLock, ForcedTakeoverStashesTheDisplacedCandidate) {
  // docs/EDIT_LOCK.md finding 3. The thief's edits win; the displaced
  // operator's survive as a NAMED SAVED CONFIGURATION, and the proof
  // is that loading it back produces the value they typed.
  TempDir dir("force_stash");
  MemoryBackend backend(TestSchema());
  RuntimeOptions opts;
  opts.state_dir = dir.str();
  Runtime rt(backend, opts);

  auto opened = rt.HandleRequest(Req("configure", {}, std::nullopt, "alice"));
  ASSERT_TRUE(Ok(opened));
  ASSERT_TRUE(Ok(rt.HandleRequest(
      Req("set", {"name", "alice-spent-an-hour-on-this"},
          Session(opened), "alice"))));

  auto forced =
      rt.HandleRequest(Req("configure_force", {}, std::nullopt, "bob"));
  ASSERT_TRUE(Ok(forced));
  const auto reply = ParseConfigureReply(Body(forced));
  EXPECT_EQ(reply.displaced_holder, "alice");
  ASSERT_FALSE(reply.stash.empty());
  EXPECT_NE(reply.stash.find("stash-alice"), std::string::npos)
      << reply.stash;

  // It is a real saved configuration, listed like any other.
  auto configs = Body(rt.HandleRequest(Req("show_configs")));
  EXPECT_NE(configs.find(reply.stash), std::string::npos) << configs;

  // And it restores the value alice typed — the claim that matters.
  ASSERT_TRUE(Ok(rt.HandleRequest(Req("load_replace", {reply.stash},
                                      reply.session_id, "bob"))));
  auto diff = Body(rt.HandleRequest(
      Req("show_diff", {}, reply.session_id, "bob")));
  EXPECT_NE(diff.find("alice-spent-an-hour-on-this"), std::string::npos)
      << diff;
}

TEST(ConfdEditLock, ADisplacedSessionInAnotherProcessStashesItsOwnWork) {
  // The thief cannot reach a candidate that lives in another process's
  // memory, so the loser stashes its own the moment it finds out — and
  // the refusal names the file rather than only naming the thief.
  TempDir dir("cross_process_stash");
  MemoryBackend backend(TestSchema());
  RuntimeOptions opts;
  opts.state_dir = dir.str();
  Runtime a(backend, opts);
  Runtime b(backend, opts);

  auto opened = a.HandleRequest(Req("configure", {}, std::nullopt, "alice"));
  ASSERT_TRUE(Ok(opened));
  ASSERT_TRUE(Ok(a.HandleRequest(Req("set", {"name", "alices-draft"},
                                     Session(opened), "alice"))));
  ASSERT_TRUE(
      Ok(b.HandleRequest(Req("configure_force", {}, std::nullopt, "bob"))));

  auto refused =
      a.HandleRequest(Req("commit", {}, Session(opened), "alice"));
  ASSERT_FALSE(Ok(refused));
  ASSERT_TRUE(refused.error.has_value());
  EXPECT_EQ(refused.error->code, "lock_lost");
  EXPECT_NE(refused.error->hint.find("stash-alice"), std::string::npos)
      << refused.error->hint;
  EXPECT_NE(refused.error->hint.find("load replace"), std::string::npos)
      << refused.error->hint;

  // Extract the stash name out of the hint the operator was given and
  // prove that following the instruction gets their work back.
  const auto &hint = refused.error->hint;
  const auto at = hint.find("stash-alice");
  const auto end = hint.find(',', at);
  const auto name = hint.substr(at, end - at);
  auto opened_b = b.HandleRequest(Req("configure", {}, std::nullopt, "bob"));
  // b already holds the lock from the force; reuse that session.
  const auto sess_b =
      Ok(opened_b) ? Session(opened_b) : b.EditLockState()->session_id;
  auto loaded =
      b.HandleRequest(Req("load_replace", {name}, sess_b, "bob"));
  ASSERT_TRUE(Ok(loaded)) << (loaded.error ? loaded.error->message : "");
  auto diff = Body(b.HandleRequest(Req("show_diff", {}, sess_b, "bob")));
  EXPECT_NE(diff.find("alices-draft"), std::string::npos) << diff;
}

TEST(ConfdEditLock, AnEmptyCandidateIsNotStashedAndSaysSo) {
  // A name in `show configs` that restores nothing is worse than no
  // name: it reads as recoverable work that is not there.
  TempDir dir("empty_stash");
  MemoryBackend backend(TestSchema());
  RuntimeOptions opts;
  opts.state_dir = dir.str();
  Runtime rt(backend, opts);
  ASSERT_TRUE(
      Ok(rt.HandleRequest(Req("configure", {}, std::nullopt, "alice"))));
  auto forced =
      rt.HandleRequest(Req("configure_force", {}, std::nullopt, "bob"));
  ASSERT_TRUE(Ok(forced));
  const auto reply = ParseConfigureReply(Body(forced));
  EXPECT_EQ(reply.displaced_holder, "alice");
  EXPECT_EQ(reply.stash, "<nothing to stash>");
  auto configs = Body(rt.HandleRequest(Req("show_configs")));
  EXPECT_EQ(configs.find("stash-"), std::string::npos) << configs;
}

// ── clear lock ──────────────────────────────────────────────────

TEST(ConfdEditLock, ClearLockReleasesAndKeepsTheWork) {
  TempDir dir("clear_lock");
  MemoryBackend backend(TestSchema());
  RuntimeOptions opts;
  opts.state_dir = dir.str();
  Runtime rt(backend, opts);
  auto opened = rt.HandleRequest(Req("configure", {}, std::nullopt, "alice"));
  ASSERT_TRUE(Ok(opened));
  ASSERT_TRUE(Ok(rt.HandleRequest(
      Req("set", {"name", "half-typed"}, Session(opened), "alice"))));

  auto cleared =
      rt.HandleRequest(Req("clear_lock", {}, std::nullopt, "alice"));
  ASSERT_TRUE(Ok(cleared)) << (cleared.error ? cleared.error->message : "");
  const auto body = Body(cleared);
  EXPECT_NE(body.find("cleared=yes"), std::string::npos) << body;
  EXPECT_NE(body.find("stashed=stash-alice"), std::string::npos) << body;
  EXPECT_NE(body.find("restore=load replace stash-alice"),
            std::string::npos)
      << body;
  EXPECT_FALSE(rt.EditLockState().has_value());
  // And configure mode is genuinely free afterwards.
  EXPECT_TRUE(
      Ok(rt.HandleRequest(Req("configure", {}, std::nullopt, "bob"))));
}

TEST(ConfdEditLock, ClearLockRefusesALiveHolderUntilTheWordIsSaid) {
  // Releasing a lock whose holder is demonstrably still running is a
  // decision, not a repair.
  TempDir dir("clear_lock_live");
  MemoryBackend backend(TestSchema());
  RuntimeOptions opts;
  opts.state_dir = dir.str();
  Runtime a(backend, opts);
  Runtime b(backend, opts);
  ASSERT_TRUE(
      Ok(a.HandleRequest(Req("configure", {}, std::nullopt, "alice"))));

  auto refused = b.HandleRequest(Req("clear_lock", {}, std::nullopt, "bob"));
  ASSERT_FALSE(Ok(refused));
  EXPECT_EQ(refused.error->code, "holder_alive");
  EXPECT_NE(refused.error->message.find("alice"), std::string::npos);

  auto forced =
      b.HandleRequest(Req("clear_lock", {"force"}, std::nullopt, "bob"));
  ASSERT_TRUE(Ok(forced)) << (forced.error ? forced.error->message : "");
  EXPECT_FALSE(b.EditLockState().has_value());
  // alice's candidate is in her own process; her Runtime stashes it
  // when she next tries to use it, and the message says so rather than
  // claiming to have saved something it never saw.
  EXPECT_NE(Body(forced).find("another process"), std::string::npos)
      << Body(forced);
}

TEST(ConfdEditLock, ClearLockOnAFreeBoxIsNotAnError) {
  TempDir dir("clear_lock_free");
  MemoryBackend backend(TestSchema());
  RuntimeOptions opts;
  opts.state_dir = dir.str();
  Runtime rt(backend, opts);
  auto r = rt.HandleRequest(Req("clear_lock", {}, std::nullopt, "bob"));
  ASSERT_TRUE(Ok(r));
  EXPECT_NE(Body(r).find("cleared=no"), std::string::npos) << Body(r);
}

TEST(ConfdEditLock, ShowStatusSeparatesAliveFromCannotTell) {
  // The three screens must differ. A status that says the same thing
  // whether the holder is typing or unreachable is the defect.
  TempDir dir("status_liveness");
  MemoryBackend backend(TestSchema());
  RuntimeOptions opts;
  opts.state_dir = dir.str();
  Runtime rt(backend, opts);

  auto free_status = Body(rt.HandleRequest(Req("show_status")));
  EXPECT_NE(free_status.find("lock_holder=<none>"), std::string::npos);

  auto local = Req("configure", {}, std::nullopt, "alice");
  local.flags["client_pid"] = std::to_string(::getpid());
  local.flags["client_start"] =
      std::to_string(ProcessStartTicks(::getpid()).value_or(0));
  local.flags["client_host"] = LocalHostId();
  ASSERT_TRUE(Ok(rt.HandleRequest(local)));
  auto alive = Body(rt.HandleRequest(Req("show_status")));
  EXPECT_NE(alive.find("lock_holder_state=alive"), std::string::npos)
      << alive;
  EXPECT_NE(alive.find("lock_idle_s="), std::string::npos) << alive;

  ASSERT_TRUE(
      Ok(rt.HandleRequest(Req("clear_lock", {"force"}, std::nullopt, "x"))));
  auto remote = Req("configure", {}, std::nullopt, "carol");
  remote.flags["client_pid"] = std::to_string(::getpid());
  remote.flags["client_host"] = "a-machine-id-that-is-not-this-one";
  ASSERT_TRUE(Ok(rt.HandleRequest(remote)));
  auto unknown = Body(rt.HandleRequest(Req("show_status")));
  EXPECT_NE(unknown.find("lock_holder_state=cannot tell"),
            std::string::npos)
      << unknown;
  EXPECT_NE(alive, unknown);
}

TEST(ConfdEditLock, ShowStatusReportsTheEditorAnOpenSessionIsRunning) {
  // "held and silent for twenty minutes" is healthy when an editor is
  // open, and the lock is the only place that can say so.
  TempDir dir("status_editor");
  MemoryBackend backend(TestSchema());
  RuntimeOptions opts;
  opts.state_dir = dir.str();
  Runtime rt(backend, opts);
  auto opened = rt.HandleRequest(Req("configure", {}, std::nullopt, "alice"));
  ASSERT_TRUE(Ok(opened));
  auto before = Body(rt.HandleRequest(Req("show_status")));
  EXPECT_EQ(before.find("lock_editor="), std::string::npos) << before;
  ASSERT_TRUE(
      SetEditLockEditor(dir.str(), Session(opened), "nano").has_value());
  auto after = Body(rt.HandleRequest(Req("show_status")));
  EXPECT_NE(after.find("lock_editor=nano"), std::string::npos) << after;
}

}  // namespace
}  // namespace einheit::cli::confd
