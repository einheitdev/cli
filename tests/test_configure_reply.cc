// Copyright (c) 2026 Einheit Networks
/// @file test_configure_reply.cc
/// @brief The configure reply's wire form — writer and reader driven
/// against each other, and against a real Runtime.
///
/// The reason this file exists is a defect class rather than a format:
/// the reply used to be a session id and nothing else, so every
/// consumer read the whole blob and called it the id. The moment a
/// forced takeover had a second thing to say, that reading threaded
/// "confd-1-2\n!stashed=…" into every later request as the session id
/// and every one of them was refused as not the holder's. So the test
/// drives a REAL takeover through both halves rather than asserting
/// the parser agrees with a literal the test wrote itself.

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "einheit/cli/confd/configure_reply.h"
#include "einheit/cli/confd/memory_backend.h"
#include "einheit/cli/confd/runtime.h"
#include "einheit/cli/protocol/envelope.h"
#include "einheit/cli/schema.h"

namespace einheit::cli::confd {
namespace {

auto Bytes(const std::string &s) -> std::vector<std::uint8_t> {
  return std::vector<std::uint8_t>(s.begin(), s.end());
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

constexpr const char *kSchemaYaml = R"yaml(
version: 1
product: reply-test

config:
  name:
    type: string
    help: "Free string"

types: {}
)yaml";

auto TestSchema() -> std::shared_ptr<const schema::Schema> {
  auto s = schema::LoadSchemaFromString(kSchemaYaml);
  return s ? *s : std::make_shared<const schema::Schema>();
}

TEST(ConfigureReply, ABareSessionIdRoundTrips) {
  ConfigureReply in;
  in.session_id = "confd-42-1";
  const auto wire = FormatConfigureReply(in);
  // A reply with nothing to add is still exactly what it always was —
  // one line, no newline — so nothing on an older box has to change.
  EXPECT_EQ(wire, "confd-42-1");
  EXPECT_EQ(ParseConfigureReply(wire).session_id, "confd-42-1");
  EXPECT_TRUE(ParseConfigureReply(wire).stash.empty());
}

TEST(ConfigureReply, ATakeoverRoundTrips) {
  ConfigureReply in;
  in.session_id = "confd-42-2";
  in.displaced_holder = "alice";
  in.displaced_session = "confd-42-1";
  in.stash = "stash-alice-2026-08-16T10-00-00Z";
  const auto out = ParseConfigureReply(FormatConfigureReply(in));
  EXPECT_EQ(out.session_id, in.session_id);
  EXPECT_EQ(out.displaced_holder, in.displaced_holder);
  EXPECT_EQ(out.displaced_session, in.displaced_session);
  EXPECT_EQ(out.stash, in.stash);
}

TEST(ConfigureReply, TheSessionIdStopsAtTheFirstNewline) {
  // The whole defect in one assertion.
  const auto id = SessionIdOf(Bytes("confd-42-2\n!displaced=alice\n"
                                    "!stashed=stash-alice-x"));
  EXPECT_EQ(id, "confd-42-2");
  EXPECT_EQ(id.find('\n'), std::string::npos);
}

TEST(ConfigureReply, AnEmptyBodyIsNoSession) {
  EXPECT_TRUE(SessionIdOf({}).empty());
}

TEST(ConfigureReply, ARealRuntimeTakeoverParsesBackToItsOwnFields) {
  // Driven through the daemon rather than through a literal: a reader
  // that agrees with a string the test typed proves nothing about the
  // string the Runtime sends.
  MemoryBackend backend(TestSchema());
  Runtime rt(backend, {});
  auto opened = rt.HandleRequest(Req("configure", {}, std::nullopt, "alice"));
  ASSERT_EQ(opened.status, protocol::ResponseStatus::Ok);
  const auto alice = SessionIdOf(opened.data);
  ASSERT_FALSE(alice.empty());
  ASSERT_EQ(rt.HandleRequest(Req("set", {"name", "x"}, alice, "alice")).status,
            protocol::ResponseStatus::Ok);

  auto forced =
      rt.HandleRequest(Req("configure_force", {}, std::nullopt, "bob"));
  ASSERT_EQ(forced.status, protocol::ResponseStatus::Ok);
  const auto reply = ParseConfigureReply(
      std::string(forced.data.begin(), forced.data.end()));
  EXPECT_EQ(reply.displaced_holder, "alice");
  EXPECT_EQ(reply.displaced_session, alice);
  EXPECT_NE(reply.session_id, alice);
  // The id the CLI would thread is usable: the very next request under
  // it is accepted.
  EXPECT_EQ(
      rt.HandleRequest(Req("set", {"name", "y"}, reply.session_id, "bob"))
          .status,
      protocol::ResponseStatus::Ok);
}

}  // namespace
}  // namespace einheit::cli::confd
