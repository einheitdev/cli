/// @file line_reader.h
/// @brief Abstraction over interactive line input.
///
/// Two implementations exist behind this interface: one backed by
/// GNU readline (tab completion, Ctrl-R, line editing) and a
/// fallback backed by `std::getline`. The fallback is always
/// available; the readline backend is compiled in when
/// `EINHEIT_HAVE_READLINE` is defined.
///
/// Completion candidates are supplied through a caller-provided
/// callback rather than global state, so the same reader can be
/// reused across different shell contexts.
// Copyright (c) 2026 Einheit Networks

#ifndef INCLUDE_EINHEIT_CLI_LINE_READER_H_
#define INCLUDE_EINHEIT_CLI_LINE_READER_H_

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "einheit/cli/render/terminal_caps.h"
#include "einheit/cli/render/theme.h"

namespace einheit::cli {

/// How the completion hint (the rest of the word, shown ahead of the
/// cursor before it is typed) is drawn.
struct HintStyle {
  /// xterm-256 colour index, or nothing for the terminal's own
  /// foreground.
  std::optional<int> xterm;
  /// Underlined: what tells the hint from typed text where there is
  /// no colour that can be trusted to do it.
  bool underline = false;

  auto operator==(const HintStyle &) const -> bool = default;
};

/// Choose the hint's style for a terminal.
///
/// It was ANSI colour 8 for everybody, and colour 8 is the background
/// of Solarized dark and close to it in many other themes: the hint
/// was drawn and could not be seen. At 256 colours or more it is the
/// fixed mid grey of `render::kMutedXterm`, readable on dark and on
/// light. At sixteen there is no grey that is not the terminal
/// theme's to define, so the hint is the terminal's own foreground,
/// underlined to set it apart from what was typed.
/// @param depth What the terminal can show.
/// @returns The style; plain for `ColorDepth::None`.
auto HintStyleFor(render::ColorDepth depth) -> HintStyle;

/// The hint in a theme's `dim`, the colour of everything else that is
/// muted. At 256 colours or more it is the xterm index of `dim`
/// (kMutedXterm when `dim` is the terminal's foreground); below that,
/// as HintStyleFor(depth).
/// @param depth What the terminal can show.
/// @param theme The session's theme.
/// @returns The style.
auto HintStyleFor(render::ColorDepth depth, const render::Theme &theme)
    -> HintStyle;

/// Called on tab-complete with the tokens already entered and the
/// partial token being typed. Returns the candidate list.
using CompletionFn = std::function<std::vector<std::string>(
    const std::vector<std::string> &preceding,
    const std::string &partial)>;

/// One line of inline help: a candidate next token and an optional
/// one-line description. `help` may be empty.
struct HelpCandidate {
  std::string name;
  std::string help;
};

/// Called when the user presses `?` at any point in the line.
/// Returns the set of candidate next tokens (with help) for the
/// current cursor position. Unlike CompletionFn it includes help
/// strings so readers can render Junos-style inline help.
using HelpFn = std::function<std::vector<HelpCandidate>(
    const std::vector<std::string> &preceding,
    const std::string &partial)>;

/// Abstract reader. Owns prompt + history + completion + help
/// behaviour.
class LineReader {
 public:
  virtual ~LineReader() = default;

  /// Read one line. Returns nullopt on EOF.
  virtual auto ReadLine(const std::string &prompt)
      -> std::optional<std::string> = 0;

  /// Record a line in history. No-op for the fallback reader when
  /// history isn't persisted.
  virtual auto AddHistory(const std::string &line) -> void = 0;

  /// Load previously persisted lines, oldest first, before the first
  /// ReadLine. Without this the reader's Ctrl-R and its arrow keys
  /// see only the CURRENT session, which makes a persistent history
  /// file something the operator can read and not something they can
  /// search — the gap that made "persistent history" true on disk and
  /// false at the prompt.
  /// @param lines Command lines in chronological order.
  virtual auto SeedHistory(const std::vector<std::string> &lines)
      -> void = 0;

  /// Install or replace the tab-completion callback.
  virtual auto SetCompletion(CompletionFn fn) -> void = 0;

  /// Install the `?` inline-help callback. No-op for readers that
  /// can't bind individual keys.
  virtual auto SetHelp(HelpFn fn) -> void = 0;

  /// Install what `?` prints on an EMPTY line: the same overview that
  /// `help` prints, so that the two first things an operator tries
  /// give one answer. Without it `?` on an empty line lists every
  /// first word through the HelpFn. No-op by default.
  /// @param fn Returns the text, lines ending in `\n`.
  virtual auto SetOverview(std::function<std::string()> fn) -> void {
    (void)fn;
  }
};

/// Construct the best available line reader. Prefers readline when
/// compiled in; otherwise returns a fallback that uses `std::cin`
/// with no line editing.
/// @param no_color Suppress the reader's own colouring (completion
///   menus, hints) — pass the renderer's plain-mode verdict so
///   NO_COLOR / ColorDepth::None terminals never receive raw SGR.
/// @returns Owned LineReader.
auto NewLineReader(bool no_color = false)
    -> std::unique_ptr<LineReader>;

/// Construct the best available line reader for a terminal. The
/// reader's own colouring follows the caps: none when they say plain,
/// and a hint style chosen by `HintStyleFor`.
/// @param caps The terminal, as the renderer sees it.
/// @returns Owned LineReader.
auto NewLineReader(const render::TerminalCaps &caps)
    -> std::unique_ptr<LineReader>;

/// The same, with the hint in the theme's `dim` (HintStyleFor(depth,
/// theme)).
/// @param caps The terminal, as the renderer sees it.
/// @param theme The session's theme.
/// @returns Owned LineReader.
auto NewLineReader(const render::TerminalCaps &caps,
                   const render::Theme &theme)
    -> std::unique_ptr<LineReader>;

}  // namespace einheit::cli

#endif  // INCLUDE_EINHEIT_CLI_LINE_READER_H_
