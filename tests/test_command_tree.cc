/// @file test_command_tree.cc
/// @brief Tests for registration, parsing, completion.
// Copyright (c) 2026 Einheit Networks

#include <gtest/gtest.h>

#include "einheit/cli/command_tree.h"

namespace einheit::cli {

TEST(CommandTree, RegisterAndParse) {
  CommandTree tree;
  CommandSpec show_tunnels;
  show_tunnels.path = "show tunnels";
  show_tunnels.wire_command = "show_tunnels";
  ASSERT_TRUE(Register(tree, show_tunnels).has_value());

  auto parsed =
      Parse(tree, {"show", "tunnels"}, RoleGate::AnyAuthenticated);
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
  EXPECT_EQ(parsed->spec->wire_command, "show_tunnels");
}

TEST(CommandTree, UnknownCommand) {
  CommandTree tree;
  auto parsed =
      Parse(tree, {"nope"}, RoleGate::AnyAuthenticated);
  EXPECT_FALSE(parsed.has_value());
}

TEST(CommandTree, UnknownCommandSuggestsDidYouMean) {
  CommandTree tree;
  CommandSpec show;
  show.path = "show tunnels";
  show.wire_command = "show_tunnels";
  ASSERT_TRUE(Register(tree, show).has_value());

  auto parsed = Parse(tree, {"shaw"}, RoleGate::AnyAuthenticated);
  ASSERT_FALSE(parsed.has_value());
  EXPECT_NE(parsed.error().message.find("show"),
            std::string::npos);
}

TEST(CommandTree, PrefixExpandsUniqueVerb) {
  CommandTree tree;
  CommandSpec configure;
  configure.path = "configure";
  configure.wire_command = "configure";
  CommandSpec commit;
  commit.path = "commit";
  commit.wire_command = "commit";
  ASSERT_TRUE(Register(tree, configure).has_value());
  ASSERT_TRUE(Register(tree, commit).has_value());

  // "config" is a unique prefix of "configure".
  auto parsed = Parse(tree, {"config"}, RoleGate::AnyAuthenticated);
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
  EXPECT_EQ(parsed->spec->path, "configure");
}

TEST(CommandTree, PrefixExpandsInsideSubcommand) {
  CommandTree tree;
  CommandSpec show_config;
  show_config.path = "show config";
  show_config.wire_command = "show_config";
  CommandSpec show_commits;
  show_commits.path = "show commits";
  show_commits.wire_command = "show_commits";
  ASSERT_TRUE(Register(tree, show_config).has_value());
  ASSERT_TRUE(Register(tree, show_commits).has_value());

  auto parsed = Parse(tree, {"show", "conf"},
                      RoleGate::AnyAuthenticated);
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
  EXPECT_EQ(parsed->spec->path, "show config");
}

TEST(CommandTree, AmbiguousPrefixReportsOptions) {
  CommandTree tree;
  CommandSpec commit;
  commit.path = "commit";
  commit.wire_command = "commit";
  CommandSpec commits;
  commits.path = "show commits";
  commits.wire_command = "show_commits";
  ASSERT_TRUE(Register(tree, commit).has_value());
  ASSERT_TRUE(Register(tree, commits).has_value());

  CommandSpec configure;
  configure.path = "configure";
  configure.wire_command = "configure";
  ASSERT_TRUE(Register(tree, configure).has_value());

  // "co" matches both `commit` and `configure` at length 1.
  auto parsed = Parse(tree, {"co"}, RoleGate::AnyAuthenticated);
  ASSERT_FALSE(parsed.has_value());
  EXPECT_NE(parsed.error().message.find("ambiguous"),
            std::string::npos);
  EXPECT_NE(parsed.error().message.find("commit"),
            std::string::npos);
  EXPECT_NE(parsed.error().message.find("configure"),
            std::string::npos);
}

TEST(CommandTree, ExactMatchWinsOverPrefix) {
  CommandTree tree;
  CommandSpec commit;
  commit.path = "commit";
  commit.wire_command = "commit";
  CommandSpec commits;
  commits.path = "show commits";
  commits.wire_command = "show_commits";
  ASSERT_TRUE(Register(tree, commit).has_value());
  ASSERT_TRUE(Register(tree, commits).has_value());

  auto parsed = Parse(tree, {"commit"}, RoleGate::AnyAuthenticated);
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(parsed->spec->path, "commit");
}

TEST(CommandTree, RoleGate) {
  CommandTree tree;
  CommandSpec configure;
  configure.path = "configure";
  configure.wire_command = "configure";
  configure.role = RoleGate::AdminOnly;
  ASSERT_TRUE(Register(tree, configure).has_value());

  auto denied =
      Parse(tree, {"configure"}, RoleGate::AnyAuthenticated);
  EXPECT_FALSE(denied.has_value());
  EXPECT_EQ(denied.error().code, CommandTreeError::NotAuthorised);

  auto allowed = Parse(tree, {"configure"}, RoleGate::AdminOnly);
  ASSERT_TRUE(allowed.has_value());
}

TEST(CommandTree, Completions) {
  CommandTree tree;
  CommandSpec a, b;
  a.path = "show tunnels";
  a.wire_command = "show_tunnels";
  b.path = "show routes";
  b.wire_command = "show_routes";
  ASSERT_TRUE(Register(tree, a).has_value());
  ASSERT_TRUE(Register(tree, b).has_value());

  auto c = SuggestCompletions(tree, {"show"}, "t");
  ASSERT_EQ(c.size(), 1u);
  EXPECT_EQ(c[0], "tunnels");
}

TEST(CommandTree, SurplusTokensAreRejectedByDefault) {
  // The property `variadic` opts out of. `commit 5` must not commit
  // and silently drop the 5 -- the operator meant `commit confirmed
  // 5` or `rollback to 5`, and guessing which is worse than refusing.
  CommandTree tree;
  CommandSpec spec;
  spec.path = "commit";
  spec.wire_command = "commit";
  ASSERT_TRUE(Register(tree, spec).has_value());

  auto parsed = Parse(tree, {"commit", "5"}, RoleGate::AnyAuthenticated);
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code, CommandTreeError::UnknownCommand);
}

TEST(CommandTree, VariadicCommandKeepsTrailingTokens) {
  // A match filter has no knowable arity: `show firewall rules match
  // src 10.0.0.0/8 proto tcp` is one command with an open expression
  // on the end. Declaring `variadic` makes those tokens payload, and
  // they must arrive in order rather than being counted and dropped.
  CommandTree tree;
  CommandSpec spec;
  spec.path = "show firewall rules";
  spec.wire_command = "show_firewall_rules";
  spec.variadic = true;
  ASSERT_TRUE(Register(tree, spec).has_value());

  auto parsed = Parse(tree,
                      {"show", "firewall", "rules", "match", "src",
                       "10.0.0.0/8"},
                      RoleGate::AnyAuthenticated);
  ASSERT_TRUE(parsed.has_value());
  ASSERT_EQ(parsed->args.size(), 3u);
  EXPECT_EQ(parsed->args[0], "match");
  EXPECT_EQ(parsed->args[1], "src");
  EXPECT_EQ(parsed->args[2], "10.0.0.0/8");
}

TEST(CommandTree, VariadicStillEnforcesRequiredArguments) {
  // Opting out of the surplus check must not opt out of the arity
  // check underneath it -- a required argument is still required.
  CommandTree tree;
  CommandSpec spec;
  spec.path = "show firewall rules";
  spec.wire_command = "show_firewall_rules";
  spec.variadic = true;
  spec.args.push_back(ArgSpec{.name = "zone", .required = true});
  ASSERT_TRUE(Register(tree, spec).has_value());

  auto missing =
      Parse(tree, {"show", "firewall", "rules"}, RoleGate::AnyAuthenticated);
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().code, CommandTreeError::MissingArgument);
}

TEST(CommandTree, VariadicCommandsKeepTheirTail) {
  CommandTree tree;
  CommandSpec c;
  c.path = "set rule";
  c.wire_command = "set_rule";
  c.variadic = true;
  ArgSpec zone;
  zone.name = "zone";
  zone.required = true;
  ArgSpec action;
  action.name = "action";
  action.required = true;
  c.args = {zone, action};
  ASSERT_TRUE(Register(tree, c).has_value());

  auto parsed = Parse(tree,
                      {"set", "rule", "lan", "allow", "tcp", "443",
                       "from", "10.0.0.0/8"},
                      RoleGate::AnyAuthenticated);
  ASSERT_TRUE(parsed.has_value()) << parsed.error().message;
  ASSERT_EQ(parsed->args.size(), 6u);
  EXPECT_EQ(parsed->args[0], "lan");
  EXPECT_EQ(parsed->args[5], "10.0.0.0/8");
}

// A variadic command still has required arguments.
TEST(CommandTree, VariadicStillRequiresItsRequiredArguments) {
  CommandTree tree;
  CommandSpec c;
  c.path = "set rule";
  c.wire_command = "set_rule";
  c.variadic = true;
  ArgSpec zone;
  zone.name = "zone";
  zone.required = true;
  ArgSpec action;
  action.name = "action";
  action.required = true;
  c.args = {zone, action};
  ASSERT_TRUE(Register(tree, c).has_value());
  auto parsed =
      Parse(tree, {"set", "rule", "lan"}, RoleGate::AnyAuthenticated);
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code, CommandTreeError::MissingArgument);
}

// A real verb with a noun nobody registered used to answer "no
// matching command", which is the least useful thing to say to
// somebody who has most of the command right. Listing what the verb
// takes is the answer; suggesting the verb they already typed is not.
TEST(CommandTree, AKnownVerbListsWhatItTakes) {
  CommandTree tree;
  CommandSpec a, b;
  a.path = "set zone";
  a.wire_command = "zone_set";
  b.path = "set address";
  b.wire_command = "iface_set_address";
  ASSERT_TRUE(Register(tree, a).has_value());
  ASSERT_TRUE(Register(tree, b).has_value());

  auto parsed = Parse(tree, {"set", "frobnicate", "7"},
                      RoleGate::AnyAuthenticated);
  ASSERT_FALSE(parsed.has_value());
  const auto &msg = parsed.error().message;
  EXPECT_NE(msg.find("set address"), std::string::npos) << msg;
  EXPECT_NE(msg.find("set zone"), std::string::npos) << msg;
}

// A word that is not a verb has nothing to list under it, and must
// not borrow another verb's nouns.
TEST(CommandTree, AnUnknownVerbListsNothing) {
  CommandTree tree;
  CommandSpec a;
  a.path = "show zones";
  a.wire_command = "show_zones";
  ASSERT_TRUE(Register(tree, a).has_value());
  auto parsed =
      Parse(tree, {"frobnicate", "zones"}, RoleGate::AnyAuthenticated);
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().message.find("takes:"), std::string::npos)
      << parsed.error().message;
}

}  // namespace einheit::cli
