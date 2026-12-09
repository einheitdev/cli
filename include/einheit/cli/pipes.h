/// @file pipes.h
/// @brief Output filters: `<command> | grep up | head 5`.
///
/// Every command's output can be passed through filters typed after
/// it, the way a Unix shell or a Junos CLI does it, and a long answer
/// read in the built-in pager (`| less`). The filters are the
/// framework's own and run in this process on the text the command
/// rendered. None of them is a program, none of them names a file,
/// and nothing typed after a `|` ever reaches a shell, which is what
/// lets a `--locked` session (a web terminal, a restricted login) have
/// them too.
///
/// A filter works on lines. The renderer marks the lines that are
/// structure rather than data (a table's header and its rule, an
/// error; render/line_marks.h) and every filter passes those through,
/// so `show interfaces | grep up` is still a table with its header.
///
/// Everything here is pure: splitting a line, checking a filter's
/// arguments, applying it to text. The shell does the capturing.
// Copyright (c) 2026 Einheit Networks

#ifndef INCLUDE_EINHEIT_CLI_PIPES_H_
#define INCLUDE_EINHEIT_CLI_PIPES_H_

#include <cstddef>
#include <expected>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "einheit/cli/error.h"

namespace einheit::cli::pipes {

/// Why a pipeline was refused.
enum class PipeError {
  /// Nothing before the first `|`.
  EmptyCommand,
  /// `| |`, or a `|` at the end of the line.
  EmptyStage,
  /// A quote opened and never closed.
  UnterminatedQuote,
  /// A name after `|` that is not a filter.
  UnknownFilter,
  /// A filter's argument or flag is wrong.
  BadArgument,
  /// A grep pattern that does not compile.
  BadPattern,
  /// A filter where it cannot go (`less` before another filter).
  Misplaced,
};

/// One stage after a `|`, as typed.
struct Stage {
  /// The filter's name (`grep`).
  std::string name;
  /// Its arguments, quotes removed.
  std::vector<std::string> args;
};

/// A command line split at its pipes.
struct Pipeline {
  /// Everything before the first `|` outside quotes, as typed, with
  /// the space before the `|` trimmed. The whole line when there is
  /// no pipe.
  std::string command;
  /// From the first `|` to the end of the line, as typed. Empty when
  /// there is no pipe. Kept so the line can be recorded whole.
  std::string tail;
  /// The filters, in order.
  std::vector<Stage> stages;
};

/// Split a typed line at its pipes. A `|` inside single or double
/// quotes is literal, and so is one after a backslash. A line with no
/// `|` is returned unchanged as the command, whatever its quotes: a
/// stray apostrophe in a description is not this function's business
/// unless it hides a pipe.
/// @param line The line as typed (after alias expansion).
/// @returns The command and its stages, or why the line is wrong.
auto Split(std::string_view line)
    -> std::expected<Pipeline, Error<PipeError>>;

/// Split argv-style tokens at `|` tokens. One-shot use:
/// `einheit-f show interfaces '|' grep up`, where the host shell has
/// already removed the quotes.
/// @param tokens The command line, one argument per token.
/// @returns The command (tokens joined by spaces) and its stages.
auto SplitTokens(const std::vector<std::string> &tokens)
    -> std::expected<Pipeline, Error<PipeError>>;

/// True for `help |` and `? |`: a question about pipes, typed the way
/// a pipe is, which Split would refuse as a pipe with no filter.
/// @param line The line as typed.
auto AsksAboutPipes(std::string_view line) -> bool;

/// What a filter does.
enum class FilterKind {
  /// Lines matching a pattern (or not, with -v).
  Grep,
  /// The first n lines.
  Head,
  /// The last n lines.
  Tail,
  /// How many lines (or table rows) there are.
  Count,
  /// The built-in pager.
  Less,
  /// The built-in pager, leaving at the end.
  More,
};

/// A stage whose arguments have been checked.
struct Filter {
  /// What it does.
  FilterKind kind = FilterKind::Grep;
  /// The name it was typed as (`match` is a grep).
  std::string name;
  /// grep: the pattern as typed.
  std::string pattern;
  /// grep -i.
  bool ignore_case = false;
  /// grep -v.
  bool invert = false;
  /// grep -E: extended regular expressions.
  bool extended = false;
  /// grep -c: print how many lines matched instead of the lines.
  bool count_only = false;
  /// grep: the compiled pattern.
  std::optional<std::regex> regex;
  /// head / tail: how many lines.
  std::size_t lines = 10;
  /// less / more -S: do not wrap long lines.
  bool chop = false;
};

/// Check one stage and compile its pattern.
/// @param stage As typed.
/// @returns The filter, or why it is wrong.
auto Compile(const Stage &stage)
    -> std::expected<Filter, Error<PipeError>>;

/// Check every stage, and that a pager is the last of them.
/// @param stages As typed.
/// @returns The filters in order, or the first thing wrong.
auto CompileAll(const std::vector<Stage> &stages)
    -> std::expected<std::vector<Filter>, Error<PipeError>>;

/// What a line of captured output is.
enum class Role {
  /// A line of data: what the filters select from.
  Data,
  /// A table's header or rule: grep, head and tail pass it through,
  /// `count` does not count it.
  Structure,
  /// An error or a note: passed through by every filter, `count` and
  /// `grep -c` included, so that a failure is never filtered away.
  Notice,
};

/// One line of captured output.
struct Line {
  /// The text as rendered, colours included, without the newline.
  std::string text;
  /// What the renderer said it is.
  Role role = Role::Data;
};

/// Split captured output into lines and take the marks off them.
/// @param captured Everything the command printed.
/// @returns One entry per line; a final newline does not make an
///   empty last line.
auto SplitOutput(std::string_view captured) -> std::vector<Line>;

/// Lines back to text, each ending in a newline.
/// @param lines Lines.
/// @returns Text ready for a terminal.
auto JoinOutput(const std::vector<Line> &lines) -> std::string;

/// How a match is shown. Both empty: it is not.
struct Highlight {
  /// Escape sequence that starts a highlighted match.
  std::string on;
  /// Escape sequence that ends it (a reset; the line's own colour is
  /// put back after it).
  std::string off;
};

/// Run one filter over lines. The pagers pass lines through unchanged:
/// paging is the shell's to do.
/// @param filter A compiled filter.
/// @param lines Input.
/// @param highlight How grep marks what it matched.
/// @returns Output lines.
auto Apply(const Filter &filter, std::vector<Line> lines,
           const Highlight &highlight) -> std::vector<Line>;

/// The pager stage, if the pipeline ends in one.
/// @param filters Compiled pipeline.
/// @returns The last filter when it is `less` or `more`, else null.
auto PagerStage(const std::vector<Filter> &filters) -> const Filter *;

/// Text without its escape sequences (SGR colours, OSC links).
/// @param text Rendered text.
/// @returns What a reader sees.
auto StripAnsi(std::string_view text) -> std::string;

/// Wrap ranges of what a reader sees in `on`/`off`, keeping the
/// line's own colours outside them.
/// @param raw The line as rendered.
/// @param ranges Byte ranges into StripAnsi(raw), sorted, disjoint.
/// @param highlight The sequences to wrap them in.
/// @returns The line with the ranges highlighted.
auto HighlightRanges(std::string_view raw,
                     const std::vector<std::pair<std::size_t,
                                                 std::size_t>> &ranges,
                     const Highlight &highlight) -> std::string;

/// One flag a filter takes.
struct FlagInfo {
  /// As typed (`-i`).
  std::string flag;
  /// One line about it.
  std::string help;
};

/// One filter, as help and completion describe it.
struct FilterInfo {
  /// Its name.
  std::string name;
  /// How it is typed (`grep [-i] [-v] [-E] [-c] <pattern>`).
  std::string usage;
  /// One line about it.
  std::string help;
  /// The flags it takes.
  std::vector<FlagInfo> flags;
};

/// Every filter, in the order help lists them. Aliases (`match`,
/// `except`) are included, after the names they stand for.
/// @returns The catalogue.
auto Catalogue() -> const std::vector<FilterInfo> &;

/// Where the filter being typed starts: the index just past the last
/// `|` token in `preceding`, or nullopt when the line has no pipe yet.
/// @param preceding Tokens before the cursor.
/// @returns The index of the stage's first token.
auto StageStart(const std::vector<std::string> &preceding)
    -> std::optional<std::size_t>;

/// What Tab offers inside a stage: filter names, then that filter's
/// flags.
/// @param stage Tokens of the stage before the cursor (after the `|`).
/// @param partial The word being typed.
/// @returns Candidates with their one-line help, sorted.
auto Completions(const std::vector<std::string> &stage,
                 std::string_view partial)
    -> std::vector<std::pair<std::string, std::string>>;

}  // namespace einheit::cli::pipes

#endif  // INCLUDE_EINHEIT_CLI_PIPES_H_
