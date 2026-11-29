/// @file test_redact.cc
/// @brief Redaction at capture time — including the test that
/// distinguishes "the secret was never stored" from "the secret was
/// stored and the viewer hid it".
// Copyright (c) 2026 Einheit Networks

#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include <gtest/gtest.h>

#include "einheit/cli/command_tree.h"
#include "einheit/cli/globals.h"
#include "einheit/cli/history.h"
#include "einheit/cli/redact.h"
#include "einheit/cli/schema.h"

namespace einheit::cli {
namespace {

// A password nobody would type by accident, so a byte search for it
// means what it says.
constexpr const char *kSecret = "Zq7-tr0ub4dor-XK";

class TmpDir {
 public:
  TmpDir() {
    path_ = std::filesystem::temp_directory_path() /
            ("einheit_redact_" + std::to_string(::getpid()) + "_" +
             std::to_string(counter_++));
    std::filesystem::create_directories(path_);
  }
  ~TmpDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  auto Path() const -> std::string { return path_.string(); }

 private:
  static inline int counter_ = 0;
  std::filesystem::path path_;
};

auto RawBytes(const std::string &path) -> std::string {
  std::ifstream f(path, std::ios::binary);
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

// A schema with one declared-secret leaf whose NAME gives nothing
// away, and one ordinary leaf. The unremarkable name is the point:
// it proves rule 3 fires on the declaration and not on the spelling.
auto TestSchema() -> std::shared_ptr<const schema::Schema> {
  const char *kYaml = R"(
version: 1
product: test
config:
  admin:
    type: object
    fields:
      handle:
        type: string
        help: operator name
      unlock_value:
        type: string
        secret: true
        help: the credential the box unlocks with
  banner:
    type: string
    help: login banner
)";
  auto s = schema::LoadSchemaFromString(kYaml);
  EXPECT_TRUE(s.has_value()) << (s ? "" : s.error().message);
  if (!s) return std::make_shared<const schema::Schema>();
  return *s;
}

auto TestTree() -> CommandTree {
  CommandTree t;
  EXPECT_TRUE(RegisterCoreGlobals(t).has_value());
  EXPECT_TRUE(RegisterConfigGlobals(t).has_value());
  // A product verb that declares its own secret argument.
  CommandSpec join;
  join.path = "join fleet";
  join.wire_command = "join_fleet";
  ArgSpec host;
  host.name = "controller";
  ArgSpec ticket;
  ticket.name = "enrolment_blob";
  ticket.secret = true;
  join.args = {host, ticket};
  EXPECT_TRUE(Register(t, join).has_value());
  return t;
}

auto Tokens(const std::string &line) -> std::vector<std::string> {
  std::istringstream iss(line);
  std::vector<std::string> out;
  for (std::string t; iss >> t;) out.push_back(t);
  return out;
}

}  // namespace

TEST(Redact, TheVocabularyToleratesHowOperatorsActuallyTypeIt) {
  EXPECT_TRUE(IsSecretName("password"));
  EXPECT_TRUE(IsSecretName("--password"));
  EXPECT_TRUE(IsSecretName("PASSWORD"));
  EXPECT_TRUE(IsSecretName("pre-shared-key"));
  EXPECT_TRUE(IsSecretName("wifi.psk"));
  EXPECT_TRUE(IsSecretName("snmp.community"));
  // Bare `key` is deliberately not in the vocabulary: it is a common
  // non-secret argument and redacting it would blind readable history
  // on every product that uses the word.
  EXPECT_FALSE(IsSecretName("key"));
  EXPECT_FALSE(IsSecretName("address"));
  EXPECT_FALSE(IsSecretName(""));
}

TEST(Redact, ANeighbourNameRedactsTheTokenAfterIt) {
  const auto tree = TestTree();
  const auto schema_ptr = TestSchema();
  const auto &schema = *schema_ptr;
  const auto r =
      RedactTokens(tree, schema, Tokens(std::format(
                                     "set wifi.psk {}", kSecret)));
  EXPECT_TRUE(r.redacted);
  EXPECT_EQ(r.line, "set wifi.psk " + std::string(kRedactedMarker));
  ASSERT_EQ(r.replaced.size(), 1u);
  EXPECT_EQ(r.replaced[0].reason, RedactReason::NeighbourName);
}

TEST(Redact, TheNetCatchesALineThatDoesNotParseAtAll) {
  // The reason rule 1 runs before anything resolves: an operator who
  // fumbles the verb has still typed the password.
  const auto tree = TestTree();
  const auto schema_ptr = TestSchema();
  const auto &schema = *schema_ptr;
  const auto r = RedactTokens(
      tree, schema,
      Tokens(std::format("sett admin password {}", kSecret)));
  EXPECT_TRUE(r.redacted);
  EXPECT_EQ(r.line.find(kSecret), std::string::npos);
}

TEST(Redact, AnEqualsFormKeepsTheNameAndLosesTheValue) {
  const auto tree = TestTree();
  const auto schema_ptr = TestSchema();
  const auto &schema = *schema_ptr;
  const auto r = RedactTokens(
      tree, schema,
      Tokens(std::format("connect --password={} --user bob", kSecret)));
  EXPECT_TRUE(r.redacted);
  EXPECT_NE(r.line.find("--password="), std::string::npos)
      << "which setting was written is not itself a secret";
  EXPECT_EQ(r.line.find(kSecret), std::string::npos);
  EXPECT_NE(r.line.find("bob"), std::string::npos);
}

TEST(Redact, ADeclaredSecretArgumentIsRedactedByItsSpec) {
  const auto tree = TestTree();
  const auto schema_ptr = TestSchema();
  const auto &schema = *schema_ptr;
  const auto r = RedactTokens(
      tree, schema,
      Tokens(std::format("join fleet ctrl.example {}", kSecret)));
  EXPECT_TRUE(r.redacted);
  EXPECT_EQ(r.line.find(kSecret), std::string::npos);
  EXPECT_NE(r.line.find("ctrl.example"), std::string::npos);
  ASSERT_EQ(r.replaced.size(), 1u);
  EXPECT_EQ(r.replaced[0].reason, RedactReason::DeclaredArgument);
}

TEST(Redact, TheSchemaRedactsAValueWhoseNameGivesNothingAway) {
  // `unlock_value` is in no vocabulary. Only the schema knows.
  const auto tree = TestTree();
  const auto schema_ptr = TestSchema();
  const auto &schema = *schema_ptr;
  const auto r = RedactTokens(
      tree, schema,
      Tokens(std::format("set admin.unlock_value {}", kSecret)));
  EXPECT_TRUE(r.redacted);
  EXPECT_EQ(r.line.find(kSecret), std::string::npos);
  ASSERT_EQ(r.replaced.size(), 1u);
  EXPECT_EQ(r.replaced[0].reason, RedactReason::SchemaPath);
}

TEST(Redact, AnOrdinaryConfigValueIsLeftAlone) {
  // Over-redaction is the safe direction but it is not free: a
  // history where every value is a marker is a history nobody reads.
  const auto tree = TestTree();
  const auto schema_ptr = TestSchema();
  const auto &schema = *schema_ptr;
  const auto r = RedactTokens(
      tree, schema, Tokens("set admin.handle karl"));
  EXPECT_FALSE(r.redacted);
  EXPECT_EQ(r.line, "set admin.handle karl");
  EXPECT_TRUE(r.replaced.empty());
}

TEST(Redact, NothingIsRedactedTwiceOrDoubleCounted) {
  const auto tree = TestTree();
  const auto schema_ptr = TestSchema();
  const auto &schema = *schema_ptr;
  const auto r = RedactTokens(
      tree, schema,
      Tokens(std::format("set admin.unlock_value {}", kSecret)));
  EXPECT_EQ(r.replaced.size(), 1u);
}

// -- The disk test, and the control that proves it can fail. --------

TEST(RedactToDisk, TheSecretIsNotInTheFileAndTheSearchCanFindIt) {
  // Two files, one search. In the first the secret went through
  // redaction; in the second the same bytes were appended raw. The
  // search MUST miss the first and MUST hit the second — a test that
  // only checks the first cannot tell "not stored" from "the needle
  // was wrong all along", which is the difference between a
  // redaction test and a test that always passes.
  const auto tree = TestTree();
  const auto schema_ptr = TestSchema();
  const auto &schema = *schema_ptr;
  const std::string typed =
      std::format("set admin.unlock_value {}", kSecret);

  TmpDir d;
  auto redacted_hist = Load("redacted", d.Path());
  ASSERT_TRUE(redacted_hist.has_value());
  const auto r = RedactTokens(tree, schema, Tokens(typed));
  ASSERT_TRUE(r.redacted);
  HistoryEntry e;
  e.command = r.line;
  e.redacted = true;
  e.mode = HistoryMode::Configure;
  ASSERT_TRUE(AppendEntry(*redacted_hist, e).has_value());

  auto control_hist = Load("control", d.Path());
  ASSERT_TRUE(control_hist.has_value());
  ASSERT_TRUE(Append(*control_hist, typed).has_value());

  const auto redacted_bytes = RawBytes(redacted_hist->path);
  const auto control_bytes = RawBytes(control_hist->path);

  EXPECT_EQ(redacted_bytes.find(kSecret), std::string::npos)
      << "the credential reached the journal";
  EXPECT_NE(control_bytes.find(kSecret), std::string::npos)
      << "the control file did not contain the needle, so the "
         "negative result above proves nothing";

  // And the entry IS there — "not stored" must not be achieved by
  // storing nothing at all.
  EXPECT_NE(redacted_bytes.find("admin.unlock_value"),
            std::string::npos);
  EXPECT_NE(redacted_bytes.find(kRedactedMarker), std::string::npos);
}

TEST(RedactToDisk, TheSecretIsNotAnywhereUnderTheStateDirectory) {
  // A sweep of every file, not just the one we expect: redaction that
  // works in the history file and leaks into a sibling is not
  // redaction.
  const auto tree = TestTree();
  const auto schema_ptr = TestSchema();
  const auto &schema = *schema_ptr;
  TmpDir d;
  auto h = Load("tester", d.Path());
  ASSERT_TRUE(h.has_value());
  const auto r = RedactTokens(
      tree, schema,
      Tokens(std::format("set admin.unlock_value {}", kSecret)));
  HistoryEntry e;
  e.command = r.line;
  e.redacted = true;
  ASSERT_TRUE(AppendEntry(*h, e).has_value());
  ASSERT_TRUE(Compact(*h).has_value());

  std::size_t files = 0;
  for (const auto &p :
       std::filesystem::recursive_directory_iterator(d.Path())) {
    if (!p.is_regular_file()) continue;
    files += 1;
    EXPECT_EQ(RawBytes(p.path().string()).find(kSecret),
              std::string::npos)
        << "found in " << p.path().string();
  }
  EXPECT_GT(files, 0u) << "the sweep walked no files, so it proved "
                          "nothing";
}

}  // namespace einheit::cli
