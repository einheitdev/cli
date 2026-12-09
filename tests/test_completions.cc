/// @file test_completions.cc
/// @brief Schema-aware completion tests.
// Copyright (c) 2026 Einheit Networks

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <gtest/gtest.h>

#include "einheit/cli/command_tree.h"
#include "einheit/cli/globals.h"
#include "einheit/cli/schema.h"

namespace einheit::cli {
namespace {

class ScopedYaml {
 public:
  explicit ScopedYaml(const std::string &body) {
    path_ = std::filesystem::temp_directory_path() /
            ("einheit_comp_" + std::to_string(::getpid()) + "_" +
             std::to_string(counter_++) + ".yaml");
    std::ofstream(path_) << body;
  }
  ~ScopedYaml() {
    std::error_code ec;
    std::filesystem::remove(path_, ec);
  }
  auto Path() const -> std::string { return path_.string(); }

 private:
  static inline int counter_ = 0;
  std::filesystem::path path_;
};

constexpr const char *kSchema = R"(
version: 1
product: test
config:
  hostname:
    type: string
  port:
    type: integer
  interfaces:
    type: map
    key: string
    value:
      type: object
      fields:
        address:
          type: cidr
        vlan:
          type: integer
)";

}  // namespace

TEST(Completions, VerbsFromTreeWhenNotSet) {
  CommandTree tree;
  ASSERT_TRUE(RegisterGlobals(tree).has_value());
  ScopedYaml f(kSchema);
  auto sch = schema::LoadSchema(f.Path());
  ASSERT_TRUE(sch.has_value());

  auto c = SuggestCompletions(tree, **sch, {"show"}, "c");
  EXPECT_NE(std::find(c.begin(), c.end(), "config"), c.end());
}

TEST(Completions, SetRoutesToSchemaRoot) {
  CommandTree tree;
  ASSERT_TRUE(RegisterGlobals(tree).has_value());
  ScopedYaml f(kSchema);
  auto sch = schema::LoadSchema(f.Path());
  ASSERT_TRUE(sch.has_value());

  auto c = SuggestCompletions(tree, **sch, {"set"}, "h");
  EXPECT_NE(std::find(c.begin(), c.end(), "hostname"), c.end());
  // Tree-level verbs should NOT leak into schema-mode completion.
  EXPECT_EQ(std::find(c.begin(), c.end(), "configure"), c.end());
}

TEST(Completions, SetNestedSchemaPath) {
  CommandTree tree;
  ASSERT_TRUE(RegisterGlobals(tree).has_value());
  ScopedYaml f(kSchema);
  auto sch = schema::LoadSchema(f.Path());
  ASSERT_TRUE(sch.has_value());

  auto c = SuggestCompletions(tree, **sch, {"set"},
                              "interfaces.eth0.");
  EXPECT_NE(std::find(c.begin(), c.end(), "address"), c.end());
  EXPECT_NE(std::find(c.begin(), c.end(), "vlan"), c.end());
}

TEST(Completions, DeleteAlsoUsesSchema) {
  CommandTree tree;
  ASSERT_TRUE(RegisterGlobals(tree).has_value());
  ScopedYaml f(kSchema);
  auto sch = schema::LoadSchema(f.Path());
  ASSERT_TRUE(sch.has_value());

  auto c = SuggestCompletions(tree, **sch, {"delete"}, "p");
  EXPECT_NE(std::find(c.begin(), c.end(), "port"), c.end());
}

// -- argument values --------------------------------------------------

auto LogTree() -> CommandTree {
  CommandTree tree;
  CommandSpec log;
  log.path = "show log";
  log.variadic = true;
  ArgSpec unit{.name = "unit", .help = "A unit", .required = false};
  log.args = {unit};
  CommandSpec explore;
  explore.path = "show log explore";
  CommandSpec level;
  level.path = "set level";
  ArgSpec name{.name = "level", .help = "How loud", .required = true};
  name.choices = {"debug", "info", "warning", "err"};
  ArgSpec where{.name = "where", .help = "Where", .required = false};
  where.choices = {"journal", "file"};
  level.args = {name, where};
  for (auto *spec : {&log, &explore, &level}) {
    EXPECT_TRUE(Register(tree, *spec).has_value());
  }
  return tree;
}

TEST(ArgCompletions, ChoicesByPosition) {
  const auto tree = LogTree();
  EXPECT_EQ(ArgCompletions(tree, {"set", "level"}, ""),
            (std::vector<std::string>{"debug", "err", "info", "warning"}));
  EXPECT_EQ(ArgCompletions(tree, {"set", "level"}, "w"),
            std::vector<std::string>{"warning"});
  EXPECT_EQ(ArgCompletions(tree, {"set", "level", "info"}, ""),
            (std::vector<std::string>{"file", "journal"}));
  // Past the last argument of a command that is not variadic: none.
  EXPECT_TRUE(ArgCompletions(tree, {"set", "level", "info", "file"}, "")
                  .empty());
  // Words that name no command: none.
  EXPECT_TRUE(ArgCompletions(tree, {"frob"}, "").empty());
  EXPECT_TRUE(ArgCompletions(tree, {}, "").empty());
}

TEST(ArgCompletions, TheProductAddsValuesItKnowsAtTheTime) {
  const auto tree = LogTree();
  std::vector<std::string> seen_args;
  std::string seen_path;
  const ArgCompleter units = [&](const CommandSpec &spec,
                                 const std::vector<std::string> &args,
                                 std::string_view partial) {
    seen_path = spec.path;
    seen_args = args;
    (void)partial;
    if (!args.empty() && args.back() == "priority") {
      return std::vector<std::string>{"err", "info", "warning"};
    }
    // Unfiltered on purpose: the framework filters.
    return std::vector<std::string>{"fd", "f-confd", "dnsmasq"};
  };
  EXPECT_EQ(ArgCompletions(tree, {"show", "log"}, "f", units),
            (std::vector<std::string>{"f-confd", "fd"}));
  EXPECT_EQ(seen_path, "show log");
  EXPECT_TRUE(seen_args.empty());
  // The longest path wins, and the words after it are the arguments,
  // named ones included.
  EXPECT_EQ(ArgCompletions(tree, {"show", "log", "fd", "priority"}, "w",
                           units),
            std::vector<std::string>{"warning"});
  EXPECT_EQ(seen_args, (std::vector<std::string>{"fd", "priority"}));
  (void)ArgCompletions(tree, {"show", "log", "explore"}, "", units);
  EXPECT_EQ(seen_path, "show log explore");
}

TEST(ArgCompletions, ChoicesAndTheProductMergeWithoutDuplicates) {
  const auto tree = LogTree();
  const ArgCompleter more = [](const CommandSpec &,
                               const std::vector<std::string> &,
                               std::string_view) {
    return std::vector<std::string>{"info", "notice"};
  };
  EXPECT_EQ(ArgCompletions(tree, {"set", "level"}, "", more),
            (std::vector<std::string>{"debug", "err", "info", "notice",
                                      "warning"}));
}

}  // namespace einheit::cli
