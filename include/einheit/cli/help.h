/// @file help.h
/// @brief What `help` says: an overview that fits on one screen, the
/// commands under a prefix, one command's page, and what to answer a
/// word that matches nothing.
///
/// `help` used to print one table row for every registered command.
/// For a product with a hundred and forty of them that is six screens
/// of an alphabetical index, which answers "what is there" and never
/// "where do I start". The index still exists (`help all`); what
/// `help` alone prints is the handful of commands a product says an
/// operator reaches for, in the groups it names, and how to find the
/// rest.
///
/// Everything here is a pure function of the command tree: text comes
/// back as lines of styled spans, and `Paint` turns them into bytes
/// for a terminal. Nothing here reads the environment.
// Copyright (c) 2026 Einheit Networks

#ifndef INCLUDE_EINHEIT_CLI_HELP_H_
#define INCLUDE_EINHEIT_CLI_HELP_H_

#include <cstddef>
#include <string>
#include <vector>

#include "einheit/cli/command_tree.h"
#include "einheit/cli/render/terminal_caps.h"
#include "einheit/cli/render/theme.h"

namespace einheit::cli::help {

/// One group of the overview, in the order the product wants them.
struct Group {
  /// What a CommandSpec names in its `group` field ("look").
  std::string id;
  /// What the operator reads ("Look").
  std::string title;
};

/// The id of the group the framework's own verbs are in.
inline constexpr const char *kShellGroup = "shell";

/// What a piece of text is, so that the painter can colour it.
enum class Style {
  /// Running text, in the terminal's own foreground.
  Plain,
  /// A heading.
  Title,
  /// Something the operator can type.
  Command,
  /// Something that will stop the operator.
  Warn,
};

/// A run of text in one style.
struct Span {
  std::string text;
  Style style = Style::Plain;
};

/// One output line.
using Line = std::vector<Span>;

/// What the text is laid out for.
struct Layout {
  /// Columns available. Lines are clipped or wrapped to it.
  std::size_t width = 80;
  /// False where the ellipsis has to be three dots.
  bool unicode = true;
  /// The role of whoever asked, so that a command they may not run
  /// says so.
  RoleGate caller = RoleGate::AdminOnly;
};

/// What `help <words>` turned out to be asking for.
enum class Kind {
  /// `help` alone.
  Overview,
  /// `help all`.
  Index,
  /// One command.
  Command,
  /// Several commands that start with the words.
  Listing,
  /// Nothing starts with the words.
  NoMatch,
};

/// The answer to one `help` line.
struct Answer {
  Kind kind = Kind::Overview;
  /// The text, for every kind but Index and NoMatch.
  std::vector<Line> lines;
  /// The commands the words matched, sorted by path. Empty for
  /// Overview, Index and NoMatch.
  std::vector<const CommandSpec *> matches;
  /// NoMatch: what was not found.
  std::string message;
  /// NoMatch: what to try instead.
  std::string hint;
};

/// The usage line of a command: its path and its arguments in order,
/// optional ones in brackets, a variadic tail marked with `...`. A
/// spec that carries its own `usage` gets that.
/// @param spec The command.
/// @returns One line, without a trailing newline.
auto Usage(const CommandSpec &spec) -> std::string;

/// One line about a command, for a list: its `brief`, or else the
/// first sentence of its help. A dash set as a pause becomes a comma.
/// @param spec The command.
/// @returns The line, unclipped.
auto Brief(const CommandSpec &spec) -> std::string;

/// The commands whose path starts with `words`, word by word. Every
/// word may be an abbreviation of the path's word at that position,
/// as at the prompt.
/// @param tree Registered commands.
/// @param words What was typed after `help`.
/// @returns The matches, sorted by path.
auto Matching(const CommandTree &tree,
              const std::vector<std::string> &words)
    -> std::vector<const CommandSpec *>;

/// What `help` alone prints: each group with the commands marked for
/// the overview, and how to find the rest. With no group that has
/// such a command, the first words of the tree with how many commands
/// start with each. At 80 columns it is at most 23 lines, so that it
/// and the two prompts around it fit on a 25-row screen, as long as
/// the product marks no more than eighteen commands.
/// @param tree Registered commands.
/// @param groups The product's groups, in order. May be empty.
/// @param layout Width and character set.
/// @returns The lines.
auto Overview(const CommandTree &tree, const std::vector<Group> &groups,
              const Layout &layout) -> std::vector<Line>;

/// A list of commands, one line each. Past ten of them, and when they
/// are in more than one group, they are listed under their groups.
/// @param specs The commands, sorted by path.
/// @param groups The product's groups, in order.
/// @param layout Width, character set, and the caller's role.
/// @returns The lines, without a heading.
auto Listing(const std::vector<const CommandSpec *> &specs,
             const std::vector<Group> &groups, const Layout &layout)
    -> std::vector<Line>;

/// One command's page: usage, what it does, each argument with its
/// help, flags, what it needs, the role when it is not everybody's
/// (and that the caller lacks it, when they do), and its examples.
/// @param spec The command.
/// @param layout Width, character set, and the caller's role.
/// @returns The lines.
auto CommandPage(const CommandSpec &spec, const Layout &layout)
    -> std::vector<Line>;

/// What `help pipes` (and `help |`) says: the filters that can follow
/// any command, the pager's keys, and how long output is paged.
/// @param layout Width and character set.
/// @returns The page.
auto PipesPage(const Layout &layout) -> std::vector<Line>;

/// Answer `help <words>`.
///
/// No words is the overview and `all` is the index. Words that are a
/// command's whole path, or that only one command starts with, are
/// that command's page, followed by whatever else starts with them.
/// Words several commands start with are a listing. Words nothing
/// starts with are a NoMatch whose hint is the nearest word there is.
/// `pipes` and `|`, when no command is called that, are PipesPage.
/// @param tree Registered commands.
/// @param groups The product's groups, in order.
/// @param words What was typed after `help`.
/// @param layout Width, character set, and the caller's role.
/// @returns The answer.
auto Resolve(const CommandTree &tree, const std::vector<Group> &groups,
             const std::vector<std::string> &words, const Layout &layout)
    -> Answer;

/// Lines as plain text, one `\n` after each.
/// @param lines The lines.
/// @returns The text.
auto PlainText(const std::vector<Line> &lines) -> std::string;

/// Lines as text for a terminal: headings bold, commands in the
/// theme's `info` colour, warnings in its `warn` colour, and running
/// text in the terminal's own foreground. Plain when the caps say no
/// colour.
/// @param lines The lines.
/// @param theme The session's palette.
/// @param caps The terminal.
/// @returns The text, one `\n` after each line.
auto Paint(const std::vector<Line> &lines, const render::Theme &theme,
           const render::TerminalCaps &caps) -> std::string;

}  // namespace einheit::cli::help

#endif  // INCLUDE_EINHEIT_CLI_HELP_H_
