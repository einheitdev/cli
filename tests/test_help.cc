/// @file test_help.cc
/// @brief Tests for `help`: the index and the per-command text of
/// command_tree.h, and the overview, listings and pages of help.h.
// Copyright (c) 2026 Einheit Networks

#include <format>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "einheit/cli/command_tree.h"
#include "einheit/cli/globals.h"
#include "einheit/cli/help.h"
#include "einheit/cli/render/terminal_caps.h"
#include "einheit/cli/render/theme.h"

namespace einheit::cli {
namespace {

auto Spec(std::string path, std::string text, std::string group = "",
          int overview = 0) -> CommandSpec {
  CommandSpec s;
  s.path = std::move(path);
  s.wire_command = "x";
  s.help = std::move(text);
  s.group = std::move(group);
  s.overview = overview;
  return s;
}

// A small product: two groups, a few commands on the overview.
auto Product() -> CommandTree {
  CommandTree tree;
  (void)RegisterGlobals(tree, GlobalsOptions{.config_verbs = false});
  (void)Register(tree, Spec("show status", "Daemon status. And more.",
                            "look", 1));
  (void)Register(tree, Spec("show policy", "The loaded rules", "look", 2));
  (void)Register(tree, Spec("show table", "One table", "look"));
  (void)Register(tree, Spec("show tables", "All tables", "look"));
  auto rule = Spec("set rule", "Add a rule \xe2\x80\x94 or replace one.",
                   "change", 1);
  rule.role = RoleGate::OperatorOrAdmin;
  rule.requires_session = true;
  rule.variadic = true;
  rule.args = {{.name = "zone", .help = "Zone to edit", .required = true},
               {.name = "match", .help = "What to match",
                .required = false}};
  rule.examples = {"set rule lan allow tcp 443"};
  (void)Register(tree, rule);
  (void)Register(tree, Spec("set route", "Add a route", "change"));
  (void)Register(tree, Spec("set zone", "Declare a zone", "change", 2));
  return tree;
}

auto Groups() -> std::vector<help::Group> {
  return {{"look", "Look"}, {"change", "Change things"}};
}

auto Lines(const std::string &text) -> std::vector<std::string> {
  std::vector<std::string> out;
  std::istringstream in(text);
  for (std::string line; std::getline(in, line);) out.push_back(line);
  return out;
}

auto Has(const std::string &text, const std::string &needle) -> bool {
  return text.find(needle) != std::string::npos;
}

}  // namespace

TEST(Help, IndexListsEveryPath) {
  CommandTree tree;
  ASSERT_TRUE(RegisterGlobals(tree).has_value());
  const auto txt = FormatHelpIndex(tree);
  EXPECT_NE(txt.find("show config"), std::string::npos);
  EXPECT_NE(txt.find("commit"), std::string::npos);
  EXPECT_NE(txt.find("exit"), std::string::npos);
  // Sorted: "alias" precedes "commit".
  EXPECT_LT(txt.find("alias"), txt.find("commit"));
}

TEST(Help, PerCommandShowsRoleAndArgs) {
  CommandSpec s;
  s.path = "restart tunnel";
  s.wire_command = "restart_tunnel";
  s.help = "Restart a single tunnel by name";
  s.role = RoleGate::OperatorOrAdmin;
  ArgSpec name;
  name.name = "name";
  name.help = "Tunnel name";
  name.required = true;
  s.args.push_back(name);
  s.flags.push_back("force");

  const auto txt = FormatCommandHelp(s);
  EXPECT_NE(txt.find("restart tunnel"), std::string::npos);
  EXPECT_NE(txt.find("Restart a single tunnel"),
            std::string::npos);
  EXPECT_NE(txt.find("role: operator"), std::string::npos);
  EXPECT_NE(txt.find("<name>"), std::string::npos);
  EXPECT_NE(txt.find("--force"), std::string::npos);
}

TEST(Help, SessionRequiringCommandNoted) {
  CommandSpec s;
  s.path = "commit";
  s.wire_command = "commit";
  s.role = RoleGate::AdminOnly;
  s.requires_session = true;
  const auto txt = FormatCommandHelp(s);
  EXPECT_NE(txt.find("configure session"), std::string::npos);
  EXPECT_NE(txt.find("role: admin"), std::string::npos);
}

TEST(HelpUsage, ArgumentsInOrderOptionalOnesBracketedTailMarked) {
  const auto tree = Product();
  EXPECT_EQ(help::Usage(tree.by_path.at("set rule")),
            "set rule <zone> [match]...");
  CommandSpec own = tree.by_path.at("set rule");
  own.usage = "set rule <zone> allow|drop";
  EXPECT_EQ(help::Usage(own), "set rule <zone> allow|drop");
}

TEST(HelpBrief, FirstSentenceWithTheDashAsAComma) {
  const auto tree = Product();
  EXPECT_EQ(help::Brief(tree.by_path.at("show status")), "Daemon status");
  EXPECT_EQ(help::Brief(tree.by_path.at("set rule")),
            "Add a rule, or replace one");
  CommandSpec s = tree.by_path.at("set rule");
  s.brief = "Short";
  EXPECT_EQ(help::Brief(s), "Short");
}

TEST(HelpMatching, WordByWordAndAbbreviated) {
  const auto tree = Product();
  const auto set = help::Matching(tree, {"set"});
  ASSERT_EQ(set.size(), 3U);
  EXPECT_EQ(set[0]->path, "set route");
  EXPECT_EQ(help::Matching(tree, {"se", "r"}).size(), 2U);
  EXPECT_EQ(help::Matching(tree, {"show", "table"}).size(), 2U);
  EXPECT_TRUE(help::Matching(tree, {"nosuch"}).empty());
}

TEST(HelpOverview, ShowsTheMarkedCommandsUnderTheirGroupsInRankOrder) {
  const auto text = help::PlainText(
      help::Overview(Product(), Groups(), help::Layout{}));
  EXPECT_TRUE(Has(text, "Look")) << text;
  EXPECT_TRUE(Has(text, "Change things")) << text;
  EXPECT_LT(text.find("show status"), text.find("show policy"));
  EXPECT_LT(text.find("set rule"), text.find("set zone"));
  // Not marked for the overview.
  EXPECT_FALSE(Has(text, "show tables")) << text;
  EXPECT_FALSE(Has(text, "set route")) << text;
  // How to find what is not here.
  EXPECT_TRUE(Has(text, "Finding more"));
  EXPECT_TRUE(Has(text, "help <word>"));
  EXPECT_TRUE(Has(text, "help <command>"));
  EXPECT_TRUE(Has(text, "help all"));
  EXPECT_TRUE(Has(text, "Tab"));
  // Group titles are said once, on the group's first line.
  EXPECT_EQ(text.find("Look"), text.rfind("Look"));
}

TEST(HelpOverview, WithoutGroupsCountsTheCommandsUnderEachFirstWord) {
  CommandTree tree;
  ASSERT_TRUE(RegisterGlobals(tree).has_value());
  const auto text =
      help::PlainText(help::Overview(tree, {}, help::Layout{}));
  EXPECT_TRUE(Has(text, "Commands")) << text;
  EXPECT_TRUE(Has(text, "show")) << text;
  EXPECT_TRUE(Has(text, "commands, `help show`")) << text;
  EXPECT_TRUE(Has(text, "also")) << text;
  EXPECT_TRUE(Has(text, "Finding more")) << text;
}

// The point of the overview: it, the line it was asked on and the
// next prompt are one 25-row screen.
TEST(HelpOverview, FitsOnOneScreenAtEightyColumns) {
  CommandTree plain;
  ASSERT_TRUE(RegisterGlobals(plain).has_value());
  for (const auto &text :
       {help::PlainText(help::Overview(plain, {}, help::Layout{})),
        help::PlainText(
            help::Overview(Product(), Groups(), help::Layout{}))}) {
    const auto lines = Lines(text);
    EXPECT_LE(lines.size(), 23U) << text;
    for (const auto &line : lines) EXPECT_LE(line.size(), 82U) << line;
  }
}

TEST(HelpOverview, ANarrowTerminalGetsTheHeadingsOnTheirOwnLines) {
  help::Layout narrow;
  narrow.width = 44;
  const auto text =
      help::PlainText(help::Overview(Product(), Groups(), narrow));
  for (const auto &line : Lines(text)) {
    EXPECT_LE(line.size(), 46U) << line;
  }
  EXPECT_TRUE(Has(text, "Look\n  show status")) << text;
}

TEST(HelpResolve, NoWordsIsTheOverviewAndAllIsTheIndex) {
  const auto tree = Product();
  EXPECT_EQ(help::Resolve(tree, Groups(), {}, {}).kind,
            help::Kind::Overview);
  EXPECT_EQ(help::Resolve(tree, Groups(), {"all"}, {}).kind,
            help::Kind::Index);
}

TEST(HelpResolve, PipesAndTheBarAreThePipesPage) {
  for (const char *word : {"pipes", "|"}) {
    const auto answer = help::Resolve(Product(), Groups(), {word}, {});
    EXPECT_EQ(answer.kind, help::Kind::Command) << word;
    const auto text = help::PlainText(answer.lines);
    for (const char *needle :
         {"<command> | <filter>", "grep [-i] [-v] [-E] [-c] <pattern>",
          "head [<lines>]", "count", "less [-S]", "--format json",
          "pager off", "n N"}) {
      EXPECT_TRUE(Has(text, needle)) << word << ": " << needle << "\n"
                                     << text;
    }
    for (const auto &line : Lines(text)) {
      EXPECT_LE(line.size(), 80U) << line;
    }
  }
}

TEST(HelpOverview, PointsAtThePipes) {
  const auto text =
      help::PlainText(help::Overview(Product(), Groups(), help::Layout{}));
  EXPECT_TRUE(Has(text, "help pipes")) << text;
}

TEST(HelpResolve, APrefixListsWhatStartsWithIt) {
  const auto answer = help::Resolve(Product(), Groups(), {"set"}, {});
  ASSERT_EQ(answer.kind, help::Kind::Listing);
  EXPECT_EQ(answer.matches.size(), 3U);
  const auto text = help::PlainText(answer.lines);
  EXPECT_TRUE(Has(text, "3 commands start with `set`")) << text;
  EXPECT_TRUE(Has(text, "set rule")) << text;
  EXPECT_TRUE(Has(text, "set route")) << text;
  EXPECT_TRUE(Has(text, "Add a route")) << text;
}

TEST(HelpResolve, AFullPathIsThatCommandAndWhatElseStartsWithIt) {
  const auto answer =
      help::Resolve(Product(), Groups(), {"show", "table"}, {});
  ASSERT_EQ(answer.kind, help::Kind::Command);
  const auto text = help::PlainText(answer.lines);
  EXPECT_TRUE(text.starts_with("show table\n")) << text;
  EXPECT_TRUE(Has(text, "Also starting with `show table`")) << text;
  EXPECT_TRUE(Has(text, "show tables")) << text;
}

TEST(HelpResolve, AnAbbreviationOnlyOneCommandFitsIsThatCommand) {
  const auto answer =
      help::Resolve(Product(), Groups(), {"set", "ru"}, {});
  ASSERT_EQ(answer.kind, help::Kind::Command);
  EXPECT_TRUE(help::PlainText(answer.lines).starts_with("set rule "));
}

TEST(HelpResolve, AWordNothingStartsWithGetsTheNearestAndTheWayBack) {
  const auto typo = help::Resolve(Product(), Groups(), {"shwo"}, {});
  ASSERT_EQ(typo.kind, help::Kind::NoMatch);
  EXPECT_EQ(typo.message, "no command starts with 'shwo'");
  EXPECT_TRUE(Has(typo.hint, "did you mean `show`?")) << typo.hint;
  EXPECT_TRUE(Has(typo.hint, "`help` alone")) << typo.hint;

  const auto none = help::Resolve(Product(), Groups(), {"zzzzzz"}, {});
  ASSERT_EQ(none.kind, help::Kind::NoMatch);
  EXPECT_FALSE(Has(none.hint, "did you mean")) << none.hint;
  EXPECT_TRUE(Has(none.hint, "`help` alone")) << none.hint;

  const auto under =
      help::Resolve(Product(), Groups(), {"set", "rlue"}, {});
  ASSERT_EQ(under.kind, help::Kind::NoMatch);
  EXPECT_EQ(under.message, "nothing under `set` starts with 'rlue'");
  EXPECT_TRUE(Has(under.hint, "did you mean `set rule`?")) << under.hint;
  EXPECT_TRUE(Has(under.hint, "`help set`")) << under.hint;
}

TEST(HelpPage, UsageArgumentsNeedsAndExamples) {
  const auto tree = Product();
  const auto text = help::PlainText(
      help::CommandPage(tree.by_path.at("set rule"), help::Layout{}));
  EXPECT_TRUE(text.starts_with("set rule <zone> [match]...\n")) << text;
  EXPECT_TRUE(Has(text, "Arguments\n")) << text;
  EXPECT_TRUE(Has(text, "<zone>")) << text;
  EXPECT_TRUE(Has(text, "Zone to edit")) << text;
  EXPECT_TRUE(Has(text, "What to match (optional)")) << text;
  EXPECT_TRUE(Has(text, "a configure session")) << text;
  EXPECT_TRUE(Has(text, "Example\n  set rule lan allow tcp 443"))
      << text;
  // An admin may run it: the role is named, and nothing is refused.
  EXPECT_TRUE(Has(text, "operator")) << text;
  EXPECT_FALSE(Has(text, "refused")) << text;
}

TEST(HelpPage, SaysSoWhenTheCallerLacksTheRole) {
  const auto tree = Product();
  help::Layout layout;
  layout.caller = RoleGate::AnyAuthenticated;
  const auto text = help::PlainText(
      help::CommandPage(tree.by_path.at("set rule"), layout));
  EXPECT_TRUE(Has(text, "operator. You are `any`, so this will be "
                        "refused"))
      << text;
  // And in a listing the command is marked.
  const auto list = help::PlainText(
      help::Resolve(tree, Groups(), {"set"}, layout).lines);
  EXPECT_TRUE(Has(list, "(operator) Add a rule")) << list;
}

TEST(HelpPage, LongHelpIsWrappedNotClipped) {
  CommandSpec s = Spec("do", std::string(30, 'w') + " " +
                                 std::string(30, 'x') + " " +
                                 std::string(30, 'y') + " end.");
  help::Layout layout;
  layout.width = 40;
  const auto text = help::PlainText(help::CommandPage(s, layout));
  EXPECT_TRUE(Has(text, "end.")) << text;
  for (const auto &line : Lines(text)) EXPECT_LE(line.size(), 40U);
}

TEST(HelpListing, PastTenCommandsInTwoGroupsIsSplitByGroup) {
  CommandTree tree;
  for (int i = 0; i < 6; ++i) {
    (void)Register(tree, Spec(std::format("set a{}", i), "A", "look"));
    (void)Register(tree, Spec(std::format("set b{}", i), "B", "change"));
  }
  (void)Register(tree, Spec("set c", "C"));
  const auto text = help::PlainText(
      help::Resolve(tree, Groups(), {"set"}, {}).lines);
  EXPECT_LT(text.find("Look"), text.find("set a0")) << text;
  EXPECT_LT(text.find("set a5"), text.find("Change things")) << text;
  EXPECT_LT(text.find("Change things"), text.find("set b0")) << text;
  EXPECT_LT(text.find("Other"), text.find("set c\n")) << text;
}

TEST(HelpListing, TheShellsOwnVerbsGetTheirOwnHeading) {
  CommandTree tree;
  ASSERT_TRUE(RegisterGlobals(tree, GlobalsOptions{.config_verbs = false})
                  .has_value());
  for (int i = 0; i < 12; ++i) {
    (void)Register(tree, Spec(std::format("show x{}", i), "X", "look"));
  }
  const auto text = help::PlainText(
      help::Resolve(tree, Groups(), {"show"}, {}).lines);
  EXPECT_TRUE(Has(text, "The shell\n")) << text;
  EXPECT_LT(text.find("The shell"), text.find("show schema")) << text;
}

TEST(HelpPaint, PlainWithoutColourAndNeverAPaletteGreyWithIt) {
  const auto lines = help::Overview(Product(), Groups(), help::Layout{});
  render::TerminalCaps plain;
  plain.force_plain = true;
  EXPECT_EQ(help::Paint(lines, render::DefaultDarkAnsi(), plain),
            help::PlainText(lines));

  for (const auto depth : {render::ColorDepth::Ansi16,
                           render::ColorDepth::Ansi256}) {
    render::TerminalCaps caps;
    caps.colors = depth;
    const auto theme = render::PickTheme(caps);
    const auto text = help::Paint(lines, theme, caps);
    // Headings are bold.
    EXPECT_TRUE(Has(text, "\x1b[1mLook")) << text;
    // Nothing is drawn in colour 8 or colour 0.
    EXPECT_FALSE(Has(text, "\x1b[90m"));
    EXPECT_FALSE(Has(text, "\x1b[30m"));
  }
}

TEST(HelpGlobals, HelpItselfHasAPageWithExamples) {
  CommandTree tree;
  ASSERT_TRUE(RegisterGlobals(tree).has_value());
  const auto answer = help::Resolve(tree, {}, {"help"}, {});
  ASSERT_EQ(answer.kind, help::Kind::Command);
  const auto text = help::PlainText(answer.lines);
  EXPECT_TRUE(Has(text, "help <word>")) << text;
  EXPECT_TRUE(Has(text, "help all")) << text;
  EXPECT_TRUE(Has(text, "Examples")) << text;
}

}  // namespace einheit::cli
