/// @file test_commit_join.cc
/// @brief The join between a history entry and the commit it made —
/// driven through a REAL confd Runtime, not a hand-written reply.
///
/// A test that asserts the parser handles the string the test itself
/// wrote proves the parser agrees with the test. What has to be true
/// is that the parser agrees with the DAEMON, so every case here puts
/// a real commit through Runtime::HandleRequest and reads the id back
/// out of the reply the runtime actually produced.
// Copyright (c) 2026 Einheit Networks

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "einheit/cli/confd/commit_reply.h"
#include "einheit/cli/confd/memory_backend.h"
#include "einheit/cli/confd/runtime.h"
#include "einheit/cli/history.h"
#include "einheit/cli/history_explorer.h"
#include "einheit/cli/protocol/envelope.h"
#include "einheit/cli/schema.h"

namespace einheit::cli::confd {
namespace {

auto EmptySchema() -> std::shared_ptr<const schema::Schema> {
  return std::make_shared<const schema::Schema>();
}

auto Req(const std::string &command,
         std::vector<std::string> args = {},
         std::optional<std::string> session = std::nullopt)
    -> protocol::Request {
  protocol::Request r;
  r.id = "t";
  r.user = "karl";
  r.role = "admin";
  r.command = command;
  r.args = std::move(args);
  r.session_id = std::move(session);
  return r;
}

auto Body(const protocol::Response &r) -> std::string {
  return std::string(r.data.begin(), r.data.end());
}

// One configure/set/commit cycle. Returns the commit reply.
auto CommitOne(Runtime &rt, const std::string &path,
               const std::string &value) -> protocol::Response {
  auto cfg = rt.HandleRequest(Req("configure"));
  EXPECT_EQ(cfg.status, protocol::ResponseStatus::Ok);
  const auto sid = Body(cfg);
  auto set = rt.HandleRequest(Req("set", {path, value}, sid));
  EXPECT_EQ(set.status, protocol::ResponseStatus::Ok);
  return rt.HandleRequest(Req("commit", {}, sid));
}

}  // namespace

TEST(CommitJoin, TheIdInAHistoryEntryIsTheOneTheDaemonReturned) {
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend);

  History h;
  h.memory_only = true;

  for (int i = 1; i <= 3; ++i) {
    // The lines an operator actually types, so the journal under
    // test is the one the shell would have written.
    HistoryEntry enter;
    enter.command = "configure";
    ASSERT_TRUE(AppendEntry(h, enter).has_value());
    HistoryEntry e;
    e.command = "commit";
    e.mode = HistoryMode::Configure;
    auto seq = AppendEntry(h, e);
    ASSERT_TRUE(seq.has_value());

    auto reply = CommitOne(rt, "hostname", "box-" + std::to_string(i));
    ASSERT_EQ(reply.status, protocol::ResponseStatus::Ok);
    const auto id = CommitIdOf(reply);
    ASSERT_TRUE(id.has_value())
        << "the runtime's own commit reply carried no id: "
        << Body(reply);
    ASSERT_TRUE(
        AmendOutcome(h, *seq, CommitJoin::Recorded, *id).has_value());
  }

  ASSERT_EQ(h.entries.size(), 6u);
  const auto commits_only = [&] {
    std::vector<HistoryEntry> out;
    for (const auto &e : h.entries) {
      if (e.commit_id) out.push_back(e);
    }
    return out;
  }();
  ASSERT_EQ(commits_only.size(), 3u);
  // And the ids the daemon issued are what the browser will show.
  auto commits = rt.HandleRequest(Req("show_commits"));
  ASSERT_EQ(commits.status, protocol::ResponseStatus::Ok);
  const auto listed = ParseCommitList(Body(commits));
  ASSERT_EQ(listed.size(), 3u);
  for (std::size_t i = 0; i < 3; ++i) {
    EXPECT_EQ(*commits_only[i].commit_id, listed[i].id);
  }
}

TEST(CommitJoin, AFailedCommitCarriesNoIdAtAll) {
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend);
  // No configure session — the commit is rejected.
  auto reply = rt.HandleRequest(Req("commit"));
  ASSERT_EQ(reply.status, protocol::ResponseStatus::Error);
  EXPECT_FALSE(CommitIdOf(reply).has_value())
      << "an error reply must never yield a commit id";
}

TEST(CommitJoin, AnErrorReplyYieldsNoIdEvenWhenItsBodyNamesOne) {
  // The case above is weaker than it looks: this runtime's rejection
  // carries an EMPTY body, so a reader with no status check would
  // pass it too. The property that has to hold is about the status
  // and not about the body being empty — an adapter that relays a
  // refusal while echoing the revision it refused to supersede, or a
  // daemon whose error text quotes an id, must still record no
  // commit. A commit that failed produced nothing, and a history that
  // credits it with the previous revision has told the operator their
  // change is live.
  protocol::Response refused;
  refused.status = protocol::ResponseStatus::Error;
  refused.error = protocol::ResponseError{
      "apply_failed", "refused; running configuration is still "
                      "commit_id=7", ""};
  const std::string body = "commit_id=7 status=unchanged";
  refused.data.assign(body.begin(), body.end());

  ASSERT_TRUE(ParseCommitIdFromBody(body).has_value())
      << "the needle is not in the body, so the check below proves "
         "nothing";
  EXPECT_FALSE(CommitIdOf(refused).has_value())
      << "an id was taken from a reply that refused the commit";

  // And the same body on an OK reply IS read, so the miss above is
  // the status check and not a parser that cannot find it.
  protocol::Response accepted = refused;
  accepted.status = protocol::ResponseStatus::Ok;
  accepted.error.reset();
  EXPECT_EQ(CommitIdOf(accepted), 7u);
}

TEST(CommitJoin, ConfirmNamesACommitButDoesNotProduceOne) {
  // `confirm` answers `confirmed commit_id=N`. The parser can read it,
  // which is exactly why the SHELL keeps an explicit list of verbs
  // that produce a commit — otherwise the confirm would be recorded
  // as having made the commit that the commit before it made.
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend);
  auto cfg = rt.HandleRequest(Req("configure"));
  const auto sid = Body(cfg);
  ASSERT_EQ(rt.HandleRequest(Req("set", {"a", "1"}, sid)).status,
            protocol::ResponseStatus::Ok);
  auto cc =
      rt.HandleRequest(Req("commit_confirmed", {"5"}, sid));
  ASSERT_EQ(cc.status, protocol::ResponseStatus::Ok);
  const auto committed = CommitIdOf(cc);
  ASSERT_TRUE(committed.has_value());

  auto confirm = rt.HandleRequest(Req("confirm"));
  ASSERT_EQ(confirm.status, protocol::ResponseStatus::Ok);
  const auto named = CommitIdOf(confirm);
  ASSERT_TRUE(named.has_value());
  EXPECT_EQ(*named, *committed)
      << "the confirm names the same commit — which is why it must "
         "not be recorded as having produced one";
}

TEST(CommitJoin, ShowCommitsRoundTripsThroughOneFormat) {
  // The writer and the reader are the same module. If the wire form
  // moves, this fails rather than the browser quietly showing
  // nothing.
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend);
  ASSERT_EQ(CommitOne(rt, "hostname", "a").status,
            protocol::ResponseStatus::Ok);
  ASSERT_EQ(CommitOne(rt, "hostname", "b").status,
            protocol::ResponseStatus::Ok);

  auto listing = rt.HandleRequest(Req("show_commits"));
  const auto parsed = ParseCommitList(Body(listing));
  ASSERT_EQ(parsed.size(), 2u);
  EXPECT_EQ(parsed[0].author, "karl");
  EXPECT_FALSE(parsed[0].timestamp.empty());
  EXPECT_LT(parsed[0].id, parsed[1].id);
}

TEST(CommitJoin, TheExplorersPredecessorMatchesTheDaemonsRollback) {
  // The claim the explorer makes to the operator — "r takes you to
  // the state before this command" — checked against what the
  // daemon actually does when asked to roll back there.
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend);
  ASSERT_EQ(CommitOne(rt, "hostname", "first").status,
            protocol::ResponseStatus::Ok);
  auto second = CommitOne(rt, "hostname", "second");
  ASSERT_EQ(second.status, protocol::ResponseStatus::Ok);
  const auto second_id = CommitIdOf(second);
  ASSERT_TRUE(second_id.has_value());

  auto listing = rt.HandleRequest(Req("show_commits"));
  std::vector<explorer::CommitSummary> summaries;
  for (const auto &c : ParseCommitList(Body(listing))) {
    summaries.push_back(
        explorer::CommitSummary{c.id, c.author, c.timestamp});
  }
  const auto prev = explorer::PredecessorOf(summaries, *second_id);
  ASSERT_TRUE(prev.has_value());

  auto rb = rt.HandleRequest(
      Req("rollback_to", {std::to_string(*prev)}));
  ASSERT_EQ(rb.status, protocol::ResponseStatus::Ok) << Body(rb);
  EXPECT_EQ(backend.DeviceState().at("hostname"), "first")
      << "rolling back to the explorer's predecessor did not restore "
         "the state before the selected command";
}

TEST(CommitJoin, ARollbackIsItselfACommitWithItsOwnId) {
  // `rollback to` re-applies as a NEW commit, so the history entry
  // for it carries that new id rather than the one it restored.
  MemoryBackend backend(EmptySchema());
  Runtime rt(backend);
  ASSERT_EQ(CommitOne(rt, "hostname", "first").status,
            protocol::ResponseStatus::Ok);
  auto second = CommitOne(rt, "hostname", "second");
  const auto second_id = CommitIdOf(second);
  ASSERT_TRUE(second_id.has_value());

  auto rb = rt.HandleRequest(Req("rollback_to", {"1"}));
  ASSERT_EQ(rb.status, protocol::ResponseStatus::Ok);
  const auto rb_id = CommitIdOf(rb);
  ASSERT_TRUE(rb_id.has_value());
  EXPECT_GT(*rb_id, *second_id);
}

TEST(CommitJoin, TheParserToleratesEveryShapeOnTheWire) {
  // confd's own spelling.
  EXPECT_EQ(ParseCommitIdFromBody("commit_id=12"), 12u);
  EXPECT_EQ(ParseCommitIdFromBody("confirmed commit_id=3"), 3u);
  EXPECT_EQ(
      ParseCommitIdFromBody("commit_id=7 confirm_within_s=300"), 7u);
  // The spelling an adapter produces when it relays confd's answer to
  // its own operator as JSON — `f`'s `apply system` does exactly
  // this. Same id, one parser.
  EXPECT_EQ(ParseCommitIdFromBody(R"({"via":"f-confd",)"
                                  R"("commit_id":"4","live":true})"),
            4u);
  EXPECT_EQ(ParseCommitIdFromBody(R"({"commit_id": 41})"), 41u);
  // And the honest negatives.
  EXPECT_FALSE(
      ParseCommitIdFromBody("status=committed").has_value());
  EXPECT_FALSE(ParseCommitIdFromBody("commit_id=").has_value());
  EXPECT_FALSE(
      ParseCommitIdFromBody(R"({"commit_id":""})").has_value())
      << "an adapter that relayed an empty id must not become a "
         "commit the browser offers to roll back past";
}

}  // namespace einheit::cli::confd
