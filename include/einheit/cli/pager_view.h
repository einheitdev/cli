/// @file pager_view.h
/// @brief The built-in pager: `| less`, `| more`, and long output.
///
/// A pager that is a program (`$PAGER`, `less`) is a shell to anyone
/// who knows its escapes, which is why a `--locked` CLI (the web
/// console's terminal, a restricted login) never ran one and printed a
/// long answer straight past the top of the screen instead. This one
/// is part of the CLI: it can scroll, search and quit, and that is all
/// it can do.
///
/// It is split the way history_explorer.h is: every decision (which
/// rows are on screen, where a search lands, what a key does) is a
/// pure function over PagerModel, unit-tested without a terminal, and
/// RunPager only draws the answers with FTXUI and turns key presses
/// into key names.
// Copyright (c) 2026 Einheit Networks

#ifndef INCLUDE_EINHEIT_CLI_PAGER_VIEW_H_
#define INCLUDE_EINHEIT_CLI_PAGER_VIEW_H_

#include <cstddef>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "einheit/cli/render/terminal_caps.h"
#include "einheit/cli/render/theme.h"

namespace einheit::cli::pager {

/// How long output is shown when nobody typed `| less`.
enum class PagerMode {
  /// Printed, however long.
  Off,
  /// In the built-in pager.
  Builtin,
  /// Through `$PAGER` (default `less -R`): a program, so never in a
  /// locked session.
  External,
};

/// Parse `off`, `builtin` (or `on`), `external`.
/// @param word As typed.
/// @returns The mode, or nullopt for anything else.
auto ParsePagerMode(std::string_view word) -> std::optional<PagerMode>;

/// The word for a mode, as `pager` reports it.
/// @param mode Mode.
/// @returns `off`, `builtin` or `external`.
auto PagerModeName(PagerMode mode) -> std::string;

/// What the keyboard is doing.
enum class Input {
  /// Keys are commands.
  Normal,
  /// Typing a pattern after `/`.
  SearchForward,
  /// Typing a pattern after `?`.
  SearchBackward,
  /// After `-`: the next key names an option (`S`).
  Option,
};

/// The pager's whole state. Plain data; every transition below is a
/// free function over it.
struct PagerModel {
  /// The text, one entry per line, colours included.
  std::vector<std::string> lines;
  /// The same lines as a reader sees them, for searching.
  std::vector<std::string> plain;
  /// Screen columns.
  std::size_t width = 80;
  /// Screen rows, the status line included.
  std::size_t height = 24;
  /// Long lines are cut, not wrapped (`-S`).
  bool chop = false;
  /// First display row on screen.
  std::size_t top = 0;
  /// Columns scrolled sideways, when chopping.
  std::size_t left = 0;
  /// `more`: going forward from the last page leaves.
  bool quit_at_end = false;
  /// The last pattern searched for, as typed.
  std::string pattern;
  /// It, compiled.
  std::optional<std::regex> regex;
  /// The last search went backwards (`?`), so `n` does too.
  bool backward = false;
  /// The line the last search landed on.
  std::optional<std::size_t> match_line;
  /// What the keyboard is doing.
  Input input = Input::Normal;
  /// The pattern being typed.
  std::string typed;
  /// One message for the status line, cleared by the next key.
  std::string status;
  /// Set when the pager should close.
  bool quit = false;
};

/// One screen row: a piece of one line.
struct Row {
  /// Index into `lines`.
  std::size_t line = 0;
  /// First column of the line on this row (code points).
  std::size_t begin = 0;
  /// One past the last column on this row.
  std::size_t end = 0;
};

/// A model over `text`, laid out for a screen.
/// @param text What to show; lines end in '\n'.
/// @param width Screen columns.
/// @param height Screen rows.
/// @returns The model, at the top.
auto MakeModel(std::string_view text, std::size_t width,
               std::size_t height) -> PagerModel;

/// Every display row, top to bottom. A wrapped line takes several, a
/// chopped one exactly one, an empty one one.
/// @param m Model.
/// @returns Rows.
auto Rows(const PagerModel &m) -> std::vector<Row>;

/// Rows of text on one screen: the height less the status line.
/// @param m Model.
auto PageRows(const PagerModel &m) -> std::size_t;

/// The furthest `top` can go: the last page is a full page.
/// @param m Model.
auto MaxTop(const PagerModel &m) -> std::size_t;

/// True when the last row is on screen.
/// @param m Model.
auto AtEnd(const PagerModel &m) -> bool;

/// Scroll by `delta` rows, clamped.
/// @param m Model to change.
/// @param delta Rows; negative is up.
auto ScrollBy(PagerModel &m, long delta) -> void;

/// A new screen size; the line at the top stays at the top.
/// @param m Model to change.
/// @param width Columns.
/// @param height Rows.
auto Resize(PagerModel &m, std::size_t width, std::size_t height)
    -> void;

/// Switch between wrapping and chopping long lines (`-S`).
/// @param m Model to change.
auto ToggleChop(PagerModel &m) -> void;

/// Search for `pattern` and go to the first line that has it.
/// Patterns are extended regular expressions; one with no capital
/// letter ignores case, as `less -i` does.
/// @param m Model to change.
/// @param pattern As typed; empty repeats the last one.
/// @param backward `?` rather than `/`.
/// @returns False when the pattern does not compile (the status says
///   why).
auto Search(PagerModel &m, std::string_view pattern, bool backward)
    -> bool;

/// `n` (again, the same way) or `N` (the other way).
/// @param m Model to change.
/// @param reverse True for `N`.
auto SearchAgain(PagerModel &m, bool reverse) -> void;

/// Where the pattern matches in one line, as column ranges (code
/// points) of what a reader sees.
/// @param m Model.
/// @param line Index into `lines`.
/// @returns Sorted, disjoint ranges; empty with no pattern.
auto MatchColumns(const PagerModel &m, std::size_t line)
    -> std::vector<std::pair<std::size_t, std::size_t>>;

/// What one key does. Keys are named the way RunPager names them:
/// a printable character as itself, and `Up`, `Down`, `PageUp`,
/// `PageDown`, `Home`, `End`, `Left`, `Right`, `Return`, `Escape`,
/// `Backspace`, `CtrlC`, `CtrlD`, `CtrlU`, `CtrlF`, `CtrlB`.
/// @param m Model to change.
/// @param key Key name.
auto HandleKey(PagerModel &m, std::string_view key) -> void;

/// The bottom line: where the reader is, a message, or the pattern
/// being typed.
/// @param m Model.
/// @returns Text, at most `width` columns.
auto StatusLine(const PagerModel &m) -> std::string;

/// One run of text in one style, parsed from a rendered line.
struct Span {
  /// The text, without escape sequences.
  std::string text;
  /// SGR state: foreground, as an index or RGB; -1 for the default.
  int fg = -1;
  /// Foreground is 24-bit (`fg` holds 0xRRGGBB).
  bool fg_rgb = false;
  /// Background, the same way.
  int bg = -1;
  /// Background is 24-bit.
  bool bg_rgb = false;
  /// Bold.
  bool bold = false;
  /// Dim.
  bool dim = false;
  /// Underlined.
  bool underline = false;
  /// Reverse video.
  bool inverse = false;
};

/// Split a rendered line into styled runs, reading its SGR escapes.
/// Other escape sequences are dropped.
/// @param raw The line.
/// @returns Runs, in order; their text joined is StripAnsi(raw).
auto ParseSgr(std::string_view raw) -> std::vector<Span>;

/// Whether the built-in pager can draw here: stdin and stdout are a
/// terminal and TERM is one that moves a cursor. NO_COLOR is not a
/// reason to refuse; the pager draws without colour.
/// @param caps Terminal capabilities.
/// @param term $TERM, or null.
/// @param stdin_tty Whether stdin is a terminal.
/// @returns True when RunPager may be called.
auto CanPage(const render::TerminalCaps &caps, const char *term,
             bool stdin_tty) -> bool;

/// Show `text` full-screen until the reader quits. Ctrl-C quits too.
/// @param text What to show.
/// @param caps Terminal capabilities (colour).
/// @param theme Colours for the status line and search matches.
/// @param chop Start with long lines cut rather than wrapped.
/// @param quit_at_end `more`: leave when paging past the end.
auto RunPager(std::string_view text, const render::TerminalCaps &caps,
              const render::Theme &theme, bool chop, bool quit_at_end)
    -> void;

}  // namespace einheit::cli::pager

#endif  // INCLUDE_EINHEIT_CLI_PAGER_VIEW_H_
