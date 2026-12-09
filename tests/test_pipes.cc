/// @file test_pipes.cc
/// @brief Output pipes: splitting a line, checking filters, and what
/// each filter does to text and to a real rendered table.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/pipes.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <sstream>
#include <string>
#include <vector>

#include "einheit/cli/render/line_marks.h"
#include "einheit/cli/render/table.h"
#include "einheit/cli/render/terminal_caps.h"

namespace einheit::cli::pipes {
namespace {

auto Data(std::initializer_list<const char *> texts) -> std::vector<Line> {
  std::vector<Line> out;
  for (const auto *t : texts) out.push_back(Line{t, Role::Data});
  return out;
}

auto Texts(const std::vector<Line> &lines) -> std::vector<std::string> {
  std::vector<std::string> out;
  for (const auto &l : lines) out.push_back(l.text);
  return out;
}

auto Must(std::string_view stage_line) -> Filter {
  auto p = Split(std::string("x | ") + std::string(stage_line));
  EXPECT_TRUE(p.has_value()) << stage_line;
  auto f = Compile(p->stages.at(0));
  EXPECT_TRUE(f.has_value()) << stage_line << ": "
                             << (f ? "" : f.error().message);
  return *f;
}

auto Filtered(std::string_view stage_line, std::vector<Line> lines,
         const Highlight &hl = {}) -> std::vector<Line> {
  return Apply(Must(stage_line), std::move(lines), hl);
}

// A small table rendered the way a command renders it while a pipe is
// capturing: marks on.
auto CapturedTable(bool unicode) -> std::vector<Line> {
  render::Table t;
  render::AddColumn(t, "NAME");
  render::AddColumn(t, "STATE");
  render::AddRow(t, {render::Cell{"eth0"}, render::Cell{"up"}});
  render::AddRow(t, {render::Cell{"eth1"}, render::Cell{"down"}});
  render::AddRow(t, {render::Cell{"wg0"}, render::Cell{"up"}});
  render::TerminalCaps caps;
  caps.unicode = unicode;
  caps.width = 80;
  std::ostringstream out;
  {
    render::ScopedLineMarks marks;
    render::Render(t, out, caps);
  }
  return SplitOutput(out.str());
}

// -- splitting --------------------------------------------------------

TEST(PipesSplit, NoPipeIsTheWholeLineUntouched) {
  for (const char *line :
       {"show interfaces", "set description it's mine", "show \"x"}) {
    auto p = Split(line);
    ASSERT_TRUE(p.has_value()) << line;
    EXPECT_EQ(p->command, line);
    EXPECT_TRUE(p->tail.empty());
    EXPECT_TRUE(p->stages.empty());
  }
}

TEST(PipesSplit, OnePipe) {
  auto p = Split("show interfaces | grep up");
  ASSERT_TRUE(p.has_value());
  EXPECT_EQ(p->command, "show interfaces");
  EXPECT_EQ(p->tail, "| grep up");
  ASSERT_EQ(p->stages.size(), 1u);
  EXPECT_EQ(p->stages[0].name, "grep");
  EXPECT_EQ(p->stages[0].args, std::vector<std::string>{"up"});
}

TEST(PipesSplit, SeveralPipesAndNoSpaces) {
  auto p = Split("show config|grep -i rule|head 3 | less");
  ASSERT_TRUE(p.has_value());
  EXPECT_EQ(p->command, "show config");
  ASSERT_EQ(p->stages.size(), 3u);
  EXPECT_EQ(p->stages[0].name, "grep");
  EXPECT_EQ(p->stages[0].args,
            (std::vector<std::string>{"-i", "rule"}));
  EXPECT_EQ(p->stages[1].name, "head");
  EXPECT_EQ(p->stages[2].name, "less");
}

TEST(PipesSplit, APipeInQuotesIsLiteral) {
  auto p = Split("show log | grep \"a | b\" | grep 'c|d'");
  ASSERT_TRUE(p.has_value());
  ASSERT_EQ(p->stages.size(), 2u);
  EXPECT_EQ(p->stages[0].args, std::vector<std::string>{"a | b"});
  EXPECT_EQ(p->stages[1].args, std::vector<std::string>{"c|d"});
}

TEST(PipesSplit, QuotesInTheCommandHideAPipe) {
  auto p = Split("set description \"a | b\" | count");
  ASSERT_TRUE(p.has_value());
  EXPECT_EQ(p->command, "set description \"a | b\"");
  ASSERT_EQ(p->stages.size(), 1u);
  EXPECT_EQ(p->stages[0].name, "count");
}

TEST(PipesSplit, ABackslashMakesAPipeLiteralAndKeepsOtherEscapes) {
  auto p = Split("show x | grep a\\|b | grep 10\\.0\\.");
  ASSERT_TRUE(p.has_value());
  ASSERT_EQ(p->stages.size(), 2u);
  EXPECT_EQ(p->stages[0].args, std::vector<std::string>{"a|b"});
  EXPECT_EQ(p->stages[1].args, std::vector<std::string>{"10\\.0\\."});
}

TEST(PipesSplit, Errors) {
  EXPECT_EQ(Split("| grep x").error().code, PipeError::EmptyCommand);
  EXPECT_EQ(Split("   | grep x").error().code, PipeError::EmptyCommand);
  EXPECT_EQ(Split("show x |").error().code, PipeError::EmptyStage);
  EXPECT_EQ(Split("show x | | grep y").error().code,
            PipeError::EmptyStage);
  EXPECT_EQ(Split("show x | grep \"up").error().code,
            PipeError::UnterminatedQuote);
  EXPECT_EQ(Split("show x | grep 'up").error().code,
            PipeError::UnterminatedQuote);
}

TEST(PipesSplit, TokensFromAHostShell) {
  auto p = SplitTokens({"show", "interfaces", "|", "grep", "a b", "|",
                        "count"});
  ASSERT_TRUE(p.has_value());
  EXPECT_EQ(p->command, "show interfaces");
  ASSERT_EQ(p->stages.size(), 2u);
  EXPECT_EQ(p->stages[0].args, std::vector<std::string>{"a b"});
  EXPECT_EQ(p->stages[1].name, "count");
  EXPECT_TRUE(SplitTokens({"show", "x"})->stages.empty());
  EXPECT_EQ(SplitTokens({"|", "grep", "x"}).error().code,
            PipeError::EmptyCommand);
  EXPECT_EQ(SplitTokens({"show", "|"}).error().code,
            PipeError::EmptyStage);
}

TEST(PipesSplit, HelpAboutPipesIsAQuestionNotABrokenPipe) {
  EXPECT_TRUE(AsksAboutPipes("help |"));
  EXPECT_TRUE(AsksAboutPipes("  ? | "));
  EXPECT_FALSE(AsksAboutPipes("help pipes"));
  EXPECT_FALSE(AsksAboutPipes("show x |"));
}

// -- checking filters -------------------------------------------------

TEST(PipesCompile, GrepFlags) {
  const auto f = Must("grep -iv -E -c 'a+b'");
  EXPECT_EQ(f.kind, FilterKind::Grep);
  EXPECT_TRUE(f.ignore_case);
  EXPECT_TRUE(f.invert);
  EXPECT_TRUE(f.extended);
  EXPECT_TRUE(f.count_only);
  EXPECT_EQ(f.pattern, "a+b");
  const auto g = Must("grep -- -v");
  EXPECT_FALSE(g.invert);
  EXPECT_EQ(g.pattern, "-v");
}

TEST(PipesCompile, JunosWords) {
  const auto m = Must("match \"up|down\"");
  EXPECT_TRUE(m.extended);
  EXPECT_FALSE(m.invert);
  const auto e = Must("except down");
  EXPECT_TRUE(e.invert);
}

TEST(PipesCompile, GrepErrorsSayWhatIsWrong) {
  const auto bad = [](std::vector<std::string> args) {
    return Compile(Stage{"grep", std::move(args)});
  };
  EXPECT_EQ(bad({}).error().code, PipeError::BadArgument);
  EXPECT_EQ(bad({"-x", "a"}).error().code, PipeError::BadArgument);
  EXPECT_EQ(bad({"a", "b"}).error().code, PipeError::BadArgument);
  const auto paren = Compile(Stage{"grep", {"-E", "(up"}});
  ASSERT_FALSE(paren.has_value());
  EXPECT_EQ(paren.error().code, PipeError::BadPattern);
  EXPECT_NE(paren.error().message.find("( without its )"),
            std::string::npos)
      << paren.error().message;
  EXPECT_EQ(Compile(Stage{"grep", {"[up"}}).error().code,
            PipeError::BadPattern);
}

TEST(PipesCompile, HeadAndTailCounts) {
  EXPECT_EQ(Must("head").lines, 10u);
  EXPECT_EQ(Must("head 3").lines, 3u);
  EXPECT_EQ(Must("tail -n 4").lines, 4u);
  EXPECT_EQ(Must("tail -7").lines, 7u);
  for (const char *n : {"0", "-1x", "x", "99999999"}) {
    EXPECT_EQ(Compile(Stage{"head", {n}}).error().code,
              PipeError::BadArgument)
        << n;
  }
  EXPECT_EQ(Compile(Stage{"tail", {"1", "2"}}).error().code,
            PipeError::BadArgument);
  EXPECT_EQ(Compile(Stage{"count", {"x"}}).error().code,
            PipeError::BadArgument);
}

TEST(PipesCompile, Pagers) {
  EXPECT_EQ(Must("less").kind, FilterKind::Less);
  EXPECT_TRUE(Must("less -S").chop);
  EXPECT_FALSE(Must("more -R").chop);
  EXPECT_EQ(Must("more").kind, FilterKind::More);
  EXPECT_EQ(Compile(Stage{"less", {"+F"}}).error().code,
            PipeError::BadArgument);
}

TEST(PipesCompile, APagerGoesLast) {
  const auto ok = CompileAll(Split("x | grep a | less")->stages);
  ASSERT_TRUE(ok.has_value());
  ASSERT_NE(PagerStage(*ok), nullptr);
  EXPECT_EQ(PagerStage(*ok)->kind, FilterKind::Less);
  const auto bad = CompileAll(Split("x | less | grep a")->stages);
  ASSERT_FALSE(bad.has_value());
  EXPECT_EQ(bad.error().code, PipeError::Misplaced);
  EXPECT_EQ(PagerStage(*CompileAll(Split("x | head")->stages)), nullptr);
}

TEST(PipesCompile, NothingAfterAPipeWritesAFileOrRunsAProgram) {
  for (const char *name : {"save", "tee", ">", "write"}) {
    const auto f = Compile(Stage{name, {"/etc/passwd"}});
    ASSERT_FALSE(f.has_value()) << name;
    EXPECT_EQ(f.error().code, PipeError::UnknownFilter);
    EXPECT_NE(f.error().message.find("never writes a file"),
              std::string::npos)
        << f.error().message;
  }
  for (const char *name : {"sh", "bash", "!", "awk", "xargs"}) {
    const auto f = Compile(Stage{name, {"id"}});
    ASSERT_FALSE(f.has_value()) << name;
    EXPECT_NE(f.error().message.find("never as a program"),
              std::string::npos)
        << f.error().message;
  }
  const auto unknown = Compile(Stage{"frob", {}});
  ASSERT_FALSE(unknown.has_value());
  EXPECT_NE(unknown.error().message.find("grep, head, tail"),
            std::string::npos);
}

// The catalogue is what help, completion and the docs list. Every name
// in it must compile, and none of them may take a file.
TEST(PipesCompile, EveryCatalogueEntryIsAFilterThatCompiles) {
  for (const auto &info : Catalogue()) {
    std::vector<std::string> args;
    if (info.name == "grep" || info.name == "match" ||
        info.name == "except") {
      args = {"x"};
    }
    EXPECT_TRUE(Compile(Stage{info.name, args}).has_value()) << info.name;
    EXPECT_EQ(info.usage.find("file"), std::string::npos) << info.usage;
  }
}

// -- what the filters do ----------------------------------------------

TEST(PipesApply, GrepSelectsLines) {
  const auto in = Data({"eth0 up", "eth1 down", "wg0 UP"});
  EXPECT_EQ(Texts(Filtered("grep up", in)),
            std::vector<std::string>{"eth0 up"});
  EXPECT_EQ(Texts(Filtered("grep -i up", in)),
            (std::vector<std::string>{"eth0 up", "wg0 UP"}));
  EXPECT_EQ(Texts(Filtered("grep -v up", in)),
            (std::vector<std::string>{"eth1 down", "wg0 UP"}));
  EXPECT_EQ(Texts(Filtered("grep -c -i up", in)),
            std::vector<std::string>{"2"});
  EXPECT_EQ(Texts(Filtered("grep -E 'eth[01] (up|down)'", in)),
            (std::vector<std::string>{"eth0 up", "eth1 down"}));
  EXPECT_EQ(Texts(Filtered("match 'up|down'", in)),
            (std::vector<std::string>{"eth0 up", "eth1 down"}));
  EXPECT_EQ(Texts(Filtered("except eth", in)),
            std::vector<std::string>{"wg0 UP"});
}

TEST(PipesApply, GrepMatchesWhatIsSeenNotTheColourCodes) {
  // "31" is in the escape sequence, not in what a reader sees.
  const auto in = Data({"\x1b[31mdown\x1b[0m", "port 31"});
  EXPECT_EQ(Texts(Filtered("grep 31", in)),
            std::vector<std::string>{"port 31"});
  EXPECT_EQ(Filtered("grep down", in).size(), 1u);
}

TEST(PipesApply, ATableKeepsItsHeader) {
  for (const bool unicode : {true, false}) {
    const auto table = CapturedTable(unicode);
    std::string dump;
    for (const auto &l : table) {
      dump += std::to_string(static_cast<int>(l.role)) + "[" + l.text + "]\n";
    }
    ASSERT_EQ(table.size(), 4u) << dump;
    EXPECT_EQ(table[0].role, Role::Structure) << dump;
    EXPECT_EQ(table[1].role, Role::Data) << dump;
    EXPECT_NE(table[0].text.find("NAME"), std::string::npos);

    const auto up = Filtered("grep up", table);
    ASSERT_EQ(up.size(), 3u) << unicode;
    EXPECT_NE(up[0].text.find("NAME"), std::string::npos);
    EXPECT_NE(up[1].text.find("eth0"), std::string::npos);
    EXPECT_NE(up[2].text.find("wg0"), std::string::npos);

    // -v and no match at all keep the header too.
    const auto not_up = Filtered("grep -v up", table);
    ASSERT_EQ(not_up.size(), 2u);
    EXPECT_NE(not_up[1].text.find("eth1"), std::string::npos);
    EXPECT_EQ(Filtered("grep nothing", table).size(), 1u);
    // The header's own words are not data.
    EXPECT_EQ(Filtered("grep NAME", table).size(), 1u);

    // The header is not counted, and a table counts rows.
    EXPECT_EQ(Texts(Filtered("count", table)),
              std::vector<std::string>{"3 rows"});
    EXPECT_EQ(Texts(Filtered("grep -c up", table)),
              std::vector<std::string>{"2"});
    const auto first = Filtered("head 1", table);
    ASSERT_EQ(first.size(), 2u);
    EXPECT_NE(first[1].text.find("eth0"), std::string::npos);
    const auto last = Filtered("tail 1", table);
    ASSERT_EQ(last.size(), 2u);
    EXPECT_NE(last[1].text.find("wg0"), std::string::npos);
  }
}

// A rule under the header, where a renderer draws one, is kept with it.
TEST(PipesApply, ARuleUnderTheHeaderIsStructure) {
  std::string text = "NAME  STATE\n";
  text += "\u2500\u2500\u2500\u2500\u253c\u2500\u2500\n";
  text += "eth0  up\n";
  std::ostringstream out;
  {
    render::ScopedLineMarks marks;
    out << render::MarkLines(text, 2);
  }
  const auto lines = SplitOutput(out.str());
  ASSERT_EQ(lines.size(), 3u);
  EXPECT_EQ(Filtered("grep nothing", lines).size(), 2u);
}

TEST(PipesApply, HeadTailCount) {
  const auto in = Data({"1", "2", "3", "4", "5"});
  EXPECT_EQ(Texts(Filtered("head 2", in)),
            (std::vector<std::string>{"1", "2"}));
  EXPECT_EQ(Texts(Filtered("tail 2", in)),
            (std::vector<std::string>{"4", "5"}));
  EXPECT_EQ(Filtered("head 10", in).size(), 5u);
  EXPECT_EQ(Filtered("tail 10", in).size(), 5u);
  EXPECT_EQ(Texts(Filtered("count", in)), std::vector<std::string>{"5 lines"});
  EXPECT_EQ(Texts(Filtered("count", Data({"x"}))),
            std::vector<std::string>{"1 line"});
  EXPECT_EQ(Texts(Filtered("count", {})), std::vector<std::string>{"0 lines"});
}

TEST(PipesApply, AnErrorIsNeverFilteredAway) {
  std::vector<Line> in = {{"error  show_x", Role::Notice},
                          {"daemon unreachable", Role::Notice}};
  for (const char *stage : {"grep up", "grep -v daemon", "head 1", "tail 1",
                            "count", "grep -c x"}) {
    const auto out = Texts(Filtered(stage, in));
    EXPECT_NE(std::find(out.begin(), out.end(), "daemon unreachable"),
              out.end())
        << stage;
  }
}

TEST(PipesApply, FiltersChain) {
  auto lines = Data({"a1", "b1", "a2", "a3", "b2"});
  for (const char *stage : {"grep a", "tail 2"}) {
    lines = Filtered(stage, std::move(lines));
  }
  EXPECT_EQ(Texts(lines), (std::vector<std::string>{"a2", "a3"}));
}

TEST(PipesApply, GrepHighlightsMatchesAndKeepsTheLinesColour) {
  const Highlight hl{"<", ">"};
  EXPECT_EQ(Texts(Filtered("grep up", Data({"up and up"}), hl)),
            std::vector<std::string>{"<up> and <up>"});
  // Inside a coloured cell the colour comes back after the match.
  const auto out =
      Filtered("grep b", Data({"\x1b[32mabc\x1b[0m"}), hl);
  EXPECT_EQ(out.at(0).text, "\x1b[32ma<b>\x1b[32mc\x1b[0m");
  // -v and -c show no matches, and no highlight means none.
  EXPECT_EQ(Texts(Filtered("grep -v x", Data({"up"}), hl)),
            std::vector<std::string>{"up"});
  EXPECT_EQ(Texts(Filtered("grep up", Data({"up"}))),
            std::vector<std::string>{"up"});
}

TEST(PipesOutput, SplitAndJoin) {
  std::string captured = "a\n";
  captured += render::kKeepMark;
  captured += "head\n";
  captured += render::kNoticeMark;
  captured += "err\r\nlast";
  const auto lines = SplitOutput(captured);
  ASSERT_EQ(lines.size(), 4u);
  EXPECT_EQ(lines[0].role, Role::Data);
  EXPECT_EQ(lines[1].role, Role::Structure);
  EXPECT_EQ(lines[1].text, "head");
  EXPECT_EQ(lines[2].role, Role::Notice);
  EXPECT_EQ(lines[2].text, "err");
  EXPECT_EQ(JoinOutput(lines), "a\nhead\nerr\nlast\n");
  EXPECT_TRUE(SplitOutput("").empty());
  EXPECT_EQ(SplitOutput("x\n").size(), 1u);
}

TEST(PipesOutput, MarksAreOffWithoutAPipe) {
  render::TerminalCaps caps;
  render::Table t;
  render::AddColumn(t, "A");
  render::AddRow(t, {render::Cell{"1"}});
  std::ostringstream out;
  render::Render(t, out, caps);
  EXPECT_EQ(out.str().find(render::kKeepMark), std::string::npos);
  EXPECT_EQ(out.str().find(render::kNoticeMark), std::string::npos);
}

TEST(PipesOutput, StripAnsi) {
  EXPECT_EQ(StripAnsi("\x1b[1;31mred\x1b[0m plain"), "red plain");
  EXPECT_EQ(StripAnsi("\x1b]8;;http://x\x1b\\link\x1b]8;;\x1b\\"), "link");
  EXPECT_EQ(StripAnsi("no escapes"), "no escapes");
}

// -- completion -------------------------------------------------------

auto Names(const std::vector<std::pair<std::string, std::string>> &c)
    -> std::vector<std::string> {
  std::vector<std::string> out;
  for (const auto &[n, _] : c) out.push_back(n);
  return out;
}

TEST(PipesCompletion, StageStart) {
  EXPECT_FALSE(StageStart({"show", "x"}).has_value());
  EXPECT_EQ(StageStart({"show", "x", "|"}), 3u);
  EXPECT_EQ(StageStart({"show", "x", "|", "grep", "a", "|", "he"}), 6u);
}

TEST(PipesCompletion, FilterNamesThenFlags) {
  const auto all = Names(Completions({}, ""));
  for (const char *n : {"grep", "head", "tail", "count", "less", "more"}) {
    EXPECT_NE(std::find(all.begin(), all.end(), n), all.end()) << n;
  }
  EXPECT_EQ(Names(Completions({}, "gr")), std::vector<std::string>{"grep"});
  EXPECT_EQ(Names(Completions({}, "m")),
            (std::vector<std::string>{"match", "more"}));
  const auto flags = Names(Completions({"grep"}, "-"));
  EXPECT_EQ(flags, (std::vector<std::string>{"-i", "-v", "-E", "-c"}));
  // A flag already given is not offered again; nothing after a pattern.
  const auto rest = Names(Completions({"grep", "-i"}, "-"));
  EXPECT_EQ(std::find(rest.begin(), rest.end(), "-i"), rest.end());
  EXPECT_TRUE(Completions({"grep", "up"}, "").empty());
  EXPECT_TRUE(Completions({"grep"}, "u").empty());
  EXPECT_EQ(Names(Completions({"less"}, "")),
            std::vector<std::string>{"-S"});
  EXPECT_TRUE(Completions({"nope"}, "").empty());
  // Every candidate carries a line of help.
  for (const auto &[n, h] : Completions({}, "")) {
    EXPECT_FALSE(h.empty()) << n;
  }
}

}  // namespace
}  // namespace einheit::cli::pipes
