/// @file line_reader.cc
/// @brief LineReader backed by replxx, with a minimal std::cin
/// fallback for non-TTY input (pipes, --replay, tests).
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/line_reader.h"

#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <format>
#include <functional>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <replxx.hxx>

#include "einheit/cli/no_throw.h"
#include "einheit/cli/render/theme.h"

namespace einheit::cli {
namespace {

// Words, with a `|` always a word of its own: `show x|gr` is four
// words, so what comes after a pipe completes as a filter.
auto Tokenize(const std::string &line)
    -> std::vector<std::string> {
  std::vector<std::string> out;
  std::string word;
  for (const char c : line) {
    if (c == ' ' || c == '\t' || c == '|') {
      if (!word.empty()) out.push_back(std::move(word));
      word.clear();
      if (c == '|') out.emplace_back("|");
    } else {
      word += c;
    }
  }
  if (!word.empty()) out.push_back(std::move(word));
  return out;
}

// Non-TTY fallback: replxx prints its prompt via stdout + raw
// terminal control, which is wrong when stdin is a pipe. The
// getline path just echoes the prompt and reads a line.
class StdinReader : public LineReader {
 public:
  auto ReadLine(const std::string &prompt)
      -> std::optional<std::string> override {
    std::cout << prompt << std::flush;
    std::string line;
    if (!std::getline(std::cin, line)) return std::nullopt;
    return line;
  }
  auto AddHistory(const std::string &) -> void override {}
  auto SeedHistory(const std::vector<std::string> &) -> void override {}
  auto SetCompletion(CompletionFn) -> void override {}
  auto SetHelp(HelpFn) -> void override {}
};

// replxx-backed reader. replxx exposes modern hooks we use:
//  * set_completion_callback — tab completion candidates
//  * set_hint_callback       — grey right-side "ghost" hints
//  * bind_key('?')           — inline help popup
class ReplxxReader : public LineReader {
 public:
  ReplxxReader(bool no_color, HintStyle hint)
      : no_color_(no_color), hint_color_(ToReplxx(hint)) {
    // replxx colours its completion menu and hints on its own,
    // bypassing the renderer's capability gate. When the caps say
    // plain (NO_COLOR, dumb pipe, ColorDepth::None), replxx must
    // go plain too or "no colour" terminals get raw SGR garbage.
    rx_.set_no_color(no_color);
    // `|` ends a word too, so `show x |gr<Tab>` completes the filter.
    rx_.set_word_break_characters(" \t|");
    // Every callback handed to replxx is wrapped in NoThrow at the
    // registration site (gap #7). An exception must NEVER cross back
    // into replxx's C input loop — it would std::terminate the whole
    // CLI. The guard is applied once, here, so a new callback can't
    // silently reintroduce the crash by forgetting a try/catch.
    rx_.set_completion_callback(NoThrow(
        [this](const std::string &ctx, int &len)
            -> replxx::Replxx::completions_t {
          if (!completion_fn_) return {};
          const auto preceding = Tokenize(std::string(
              ctx.data(), ctx.data() + ctx.size() - len));
          const std::string partial(
              ctx.data() + ctx.size() - len, len);
          replxx::Replxx::completions_t out;
          for (const auto &cand :
               completion_fn_(preceding, partial)) {
            out.emplace_back(cand.c_str());
          }
          return out;
        }));
    rx_.set_hint_callback(NoThrow(
        [this](const std::string &ctx, int &len,
               replxx::Replxx::Color &color)
            -> replxx::Replxx::hints_t {
          color = hint_color_;
          if (!help_fn_) return {};
          // Empty buffer — don't hint. Otherwise the completion
          // set expands to every registered verb and we'd pick
          // an arbitrary one, which reads as noise.
          if (ctx.empty() && len == 0) return {};
          const auto preceding = Tokenize(std::string(
              ctx.data(), ctx.data() + ctx.size() - len));
          const std::string partial(
              ctx.data() + ctx.size() - len, len);
          // No partial at the cursor (trailing whitespace) —
          // user isn't asking for a specific completion yet.
          if (partial.empty()) return {};
          auto candidates = help_fn_(preceding, partial);
          if (candidates.empty()) return {};
          replxx::Replxx::hints_t out;
          out.emplace_back(candidates.front().name.c_str());
          return out;
        }));
    // `?` mid-line opens an inline help popup via the HelpFn.
    rx_.bind_key('?', NoThrow(
        [this](char32_t) -> replxx::Replxx::ACTION_RESULT {
          ShowHelpOverlay();
          return replxx::Replxx::ACTION_RESULT::CONTINUE;
        }));
    // zsh-style menu completion: TAB extends the common prefix,
    // then lists the candidates below the line and each further
    // TAB steps the highlight through them, rewriting the token in
    // place (Shift-TAB steps back; one step past the end restores
    // the typed prefix).
    rx_.bind_key(replxx::Replxx::KEY::TAB, NoThrow(
        [this](char32_t) -> replxx::Replxx::ACTION_RESULT {
          MenuStep(+1);
          return replxx::Replxx::ACTION_RESULT::CONTINUE;
        }));
    rx_.bind_key(
        replxx::Replxx::KEY::shift(replxx::Replxx::KEY::TAB),
        NoThrow([this](char32_t)
                    -> replxx::Replxx::ACTION_RESULT {
          MenuStep(-1);
          return replxx::Replxx::ACTION_RESULT::CONTINUE;
        }));
    // Enter while a candidate is highlighted ACCEPTS it (zsh menu
    // select) — the line is not executed; editing continues after
    // the completed token. A plain Enter commits, wiping any grid
    // first so command output doesn't land on stale candidates.
    rx_.bind_key(replxx::Replxx::KEY::ENTER, NoThrow(
        [this](char32_t code) -> replxx::Replxx::ACTION_RESULT {
          if (AcceptMenuSelection()) {
            return replxx::Replxx::ACTION_RESULT::CONTINUE;
          }
          ClearMenu();
          return rx_.invoke(
              replxx::Replxx::ACTION::COMMIT_LINE, code);
        }));
    // Prefix-filtered history on the arrow keys. Typing `show` and
    // pressing UP must walk only the `show …` lines: on a box whose
    // history is dominated by one verb, an unfiltered UP is a key you
    // hold down rather than a key you use. replxx has the search but
    // binds it to meta-p/meta-n, which nobody discovers; the arrows
    // are where an operator looks for it.
    //
    // Direction is carried in the code point the action receives —
    // meta-p searches backwards, anything else forwards — so the
    // bindings pass those through rather than inventing a flag. With
    // an empty line the prefix is empty and the behaviour degrades
    // exactly to plain history-previous/next.
    rx_.bind_key(replxx::Replxx::KEY::UP, NoThrow(
        [this](char32_t) -> replxx::Replxx::ACTION_RESULT {
          ClearMenu();
          return rx_.invoke(
              replxx::Replxx::ACTION::HISTORY_COMMON_PREFIX_SEARCH,
              replxx::Replxx::KEY::meta('p'));
        }));
    rx_.bind_key(replxx::Replxx::KEY::DOWN, NoThrow(
        [this](char32_t) -> replxx::Replxx::ACTION_RESULT {
          ClearMenu();
          return rx_.invoke(
              replxx::Replxx::ACTION::HISTORY_COMMON_PREFIX_SEARCH,
              replxx::Replxx::KEY::meta('n'));
        }));
    // The grid must be painted AFTER replxx's own post-key refresh
    // (whose erase-below would wipe it). MenuStep schedules this
    // synthetic key; its handler runs on the next loop iteration,
    // once the line has been redrawn, and paints without dirtying
    // the state so no further refresh follows.
    rx_.bind_key(kMenuPaintKey, NoThrow(
        [this](char32_t) -> replxx::Replxx::ACTION_RESULT {
          if (menu_active_) RenderMenu();
          return replxx::Replxx::ACTION_RESULT::CONTINUE;
        }));
  }

  auto ReadLine(const std::string &prompt)
      -> std::optional<std::string> override {
    errno = 0;
    const char *line = rx_.input(prompt.c_str());
    if (!line) {
      // replxx returns nullptr for BOTH end-of-input (Ctrl-D) and
      // a cancelled line (Ctrl-C, errno == EAGAIN). Only the
      // former may end the shell — an operator's reflex Ctrl-C
      // over SSH must clear the line, never log the session out.
      if (errno == EAGAIN) return std::string();
      return std::nullopt;
    }
    return std::string(line);
  }

  auto AddHistory(const std::string &line) -> void override {
    if (!line.empty()) rx_.history_add(line);
  }

  auto SeedHistory(const std::vector<std::string> &lines)
      -> void override {
    // Oldest first, so replxx's own notion of "previous" matches the
    // operator's. The seed is what makes Ctrl-R search yesterday's
    // session and not just this one.
    rx_.set_max_history_size(
        std::max<int>(1000, static_cast<int>(lines.size()) + 1));
    for (const auto &l : lines) {
      if (!l.empty()) rx_.history_add(l);
    }
  }

  auto SetCompletion(CompletionFn fn) -> void override {
    completion_fn_ = std::move(fn);
  }

  auto SetHelp(HelpFn fn) -> void override {
    help_fn_ = std::move(fn);
  }

  auto SetOverview(std::function<std::string()> fn) -> void override {
    overview_fn_ = std::move(fn);
  }

 private:
  /// A HintStyle as the colour replxx draws hints in.
  static auto ToReplxx(const HintStyle &style) -> replxx::Replxx::Color {
    auto color = replxx::Replxx::Color::DEFAULT;
    if (style.xterm) {
      // An index of the grey ramp, 232 to 255, is a level of it.
      color = *style.xterm >= 232 && *style.xterm <= 255
                  ? replxx::color::grayscale(*style.xterm - 232)
                  : static_cast<replxx::Replxx::Color>(*style.xterm);
    }
    return style.underline ? replxx::color::underline(color) : color;
  }

  /// Synthetic key used to sequence grid painting after replxx's
  /// own refresh — a private-use codepoint no terminal emits.
  static constexpr char32_t kMenuPaintKey = 0x10FFFD;

  /// One TAB / Shift-TAB press of the zsh-style completion menu.
  /// First press extends the common prefix and (when ambiguous)
  /// lists the candidates; further presses move the highlight and
  /// rewrite the token in place. dir is +1 for TAB, -1 for
  /// Shift-TAB; stepping past either end restores the typed
  /// prefix.
  auto MenuStep(int dir) -> void {
    if (!completion_fn_) return;
    const std::string text(rx_.get_state().text());
    const auto cursor = static_cast<std::size_t>(
        rx_.get_state().cursor_position());
    if (menu_active_ && (text != menu_expected_text_ ||
                         cursor != menu_expected_cursor_)) {
      // The operator edited the line since the menu went up.
      menu_active_ = false;
    }
    if (!menu_active_) {
      const std::string before =
          text.substr(0, std::min(cursor, text.size()));
      auto preceding = Tokenize(before);
      std::string partial;
      if (!before.empty() &&
          !std::isspace(
              static_cast<unsigned char>(before.back())) &&
          !preceding.empty()) {
        partial = preceding.back();
        preceding.pop_back();
      }
      auto cands = completion_fn_(preceding, partial);
      if (cands.empty()) return;
      // Dotted config paths complete segment by segment: the
      // provider consumes the full dotted partial but returns
      // candidates for its LAST segment, so only that segment is
      // replaced. Plain command words have no dot — the segment
      // is the whole token.
      const auto token_start = before.size() - partial.size();
      const auto last_dot = partial.find_last_of('.');
      const auto seg_off =
          last_dot == std::string::npos ? 0 : last_dot + 1;
      const std::string segment = partial.substr(seg_off);
      const auto replace_start = token_start + seg_off;
      if (cands.size() == 1) {
        // A unique match completes outright — WITH a trailing
        // space, so the next TAB moves on to the next token
        // instead of re-completing this one (`show<TAB>` must not
        // need a hand-typed space to continue). A container path
        // ("dns.") keeps completing in place, and an existing
        // space after the cursor is not doubled.
        std::string token = cands.front();
        const bool mid_path = !token.empty() && token.back() == '.';
        const bool space_follows =
            cursor < text.size() && text[cursor] == ' ';
        if (!mid_path && !space_follows) token += ' ';
        ReplaceToken(text, replace_start, cursor, token);
        menu_active_ = false;
        return;
      }
      std::string lcp = cands.front();
      for (const auto &c : cands) {
        std::size_t i = 0;
        while (i < lcp.size() && i < c.size() && lcp[i] == c[i]) {
          ++i;
        }
        lcp.resize(i);
      }
      menu_items_ = std::move(cands);
      menu_index_ = -1;
      menu_token_start_ = replace_start;
      menu_rows_ = 0;
      menu_active_ = true;
      if (lcp.size() > segment.size()) {
        // The prefix grew — land there first, list the options,
        // and leave selection to the next press (zsh AUTO_MENU).
        menu_base_ = lcp;
        ReplaceToken(text, replace_start, cursor, lcp);
        rx_.emulate_key_press(kMenuPaintKey);
        return;
      }
      menu_base_ = segment;
      menu_expected_text_ = text;
      menu_expected_cursor_ = cursor;
    }
    const int n = static_cast<int>(menu_items_.size());
    menu_index_ += dir;
    if (menu_index_ >= n) {
      menu_index_ = -1;
    } else if (menu_index_ < -1) {
      menu_index_ = n - 1;
    }
    const std::string &token = menu_index_ == -1
                                   ? menu_base_
                                   : menu_items_[menu_index_];
    ReplaceToken(menu_expected_text_, menu_token_start_,
                 menu_expected_cursor_, token);
    rx_.emulate_key_press(kMenuPaintKey);
  }

  /// Replace [start, end) of `text` with `token`, park the cursor
  /// after it, and remember the resulting state so a later TAB can
  /// tell whether the menu is still current.
  auto ReplaceToken(const std::string &text, std::size_t start,
                    std::size_t end, const std::string &token)
      -> void {
    const std::string next =
        text.substr(0, start) + token + text.substr(end);
    const auto pos = static_cast<int>(start + token.size());
    rx_.set_state(replxx::Replxx::State(next.c_str(), pos));
    menu_expected_text_ = next;
    menu_expected_cursor_ = start + token.size();
  }

  /// Print the candidate grid BELOW the input line — zsh-style:
  /// the prompt stays put — highlighting the selection (reverse
  /// video; a `>` gutter when colour is off). Draws by dropping
  /// under the prompt line and climbing back, so replxx repaints
  /// the prompt exactly where it was; relative moves keep this
  /// correct even when drawing at the bottom of the screen
  /// scrolls it.
  auto RenderMenu() -> void {
    int width = 80;
    struct winsize ws {};
    if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 &&
        ws.ws_col > 0) {
      width = ws.ws_col;
    }
    // Container path candidates carry a functional trailing dot
    // ("dns." descends on the next pass); the grid shows the bare
    // name.
    const auto display = [](const std::string &item)
        -> std::string {
      if (!item.empty() && item.back() == '.') {
        return item.substr(0, item.size() - 1);
      }
      return item;
    };
    std::size_t cell = 1;
    for (const auto &it : menu_items_) {
      cell = std::max(cell, display(it).size());
    }
    // One-char selection gutter + two-space separator per cell.
    const int per_row = std::max(
        1, (width - 1) / static_cast<int>(cell + 3));
    const int n = static_cast<int>(menu_items_.size());
    const int rows = (n + per_row - 1) / per_row;

    std::string block = "\r\n";
    for (int row = 0; row < rows; ++row) {
      block += "\x1b[K";
      for (int col = 0; col < per_row; ++col) {
        const int i = row * per_row + col;
        if (i >= n) break;
        const bool sel = i == menu_index_;
        const std::string item = display(menu_items_[i]);
        const std::string pad(cell - item.size() + 2, ' ');
        if (sel && !no_color_) {
          block += " \x1b[7m" + item + "\x1b[27m" + pad;
        } else {
          block += (sel ? ">" : " ") + item + pad;
        }
      }
      if (row + 1 < rows) block += "\r\n";
    }
    // Clear anything below (a previous, taller grid), then climb
    // back to the input line for replxx's in-place repaint.
    block += "\x1b[0J";
    block += std::format("\x1b[{}A", rows);
    menu_rows_ = rows;
    rx_.print("%s", block.c_str());
  }

  /// Accept the currently highlighted menu candidate: keep it in
  /// the line, close the menu, and (for leaves) append the
  /// trailing space so typing/TAB continues with the next token.
  /// @returns true when a selection was accepted — the caller
  ///   must NOT commit the line.
  auto AcceptMenuSelection() -> bool {
    if (!menu_active_ || menu_index_ < 0) return false;
    const std::string text(rx_.get_state().text());
    const auto cursor = static_cast<std::size_t>(
        rx_.get_state().cursor_position());
    if (text != menu_expected_text_ ||
        cursor != menu_expected_cursor_) {
      // The line changed since the menu went up — stale menu,
      // normal Enter semantics apply.
      menu_active_ = false;
      return false;
    }
    std::string token = menu_items_[menu_index_];
    const bool mid_path = !token.empty() && token.back() == '.';
    const bool space_follows =
        cursor < text.size() && text[cursor] == ' ';
    if (!mid_path && !space_follows) {
      token += ' ';
      // set_state dirties the editor, so replxx's post-key
      // refresh runs and its erase-below wipes the grid for us.
      ReplaceToken(menu_expected_text_, menu_token_start_,
                   menu_expected_cursor_, token);
      menu_rows_ = 0;
      menu_active_ = false;
    } else {
      // Nothing to rewrite — wipe the grid ourselves.
      ClearMenu();
    }
    return true;
  }

  /// Wipe a visible menu grid from below the input line (used
  /// before the line is committed, so command output doesn't land
  /// on top of stale candidates).
  auto ClearMenu() -> void {
    if (menu_rows_ <= 0) return;
    rx_.print("%s", "\n\x1b[0J\x1b[1A");
    menu_rows_ = 0;
    menu_active_ = false;
  }

  auto ShowHelpOverlay() -> void {
    if (!help_fn_) return;
    const std::string raw_ctx(rx_.get_state().text());
    const auto cursor =
        static_cast<std::size_t>(rx_.get_state().cursor_position());
    const std::string before = raw_ctx.substr(
        0, std::min(cursor, raw_ctx.size()));
    std::vector<std::string> preceding;
    std::string partial;
    {
      preceding = Tokenize(before);
      if (!before.empty() &&
          !std::isspace(
              static_cast<unsigned char>(before.back())) &&
          before.back() != '|' && !preceding.empty()) {
        partial = preceding.back();
        preceding.pop_back();
      }
    }
    // Lead with CR + ESC[K so the overlay starts at column
    // 0 and the prompt line we were typing on gets cleared
    // before the block; replxx redraws the prompt + buffer
    // after we return, which otherwise starts wherever the
    // cursor happened to be and renders as an indented
    // orphan.
    std::string block;
    block += "\r\x1b[K\n";
    // Nothing typed yet: `?` is the question `help` answers, and it
    // gets the same answer rather than every first word there is.
    if (preceding.empty() && partial.empty() && overview_fn_) {
      block += overview_fn_();
      rx_.print("%s", block.c_str());
      return;
    }
    auto candidates = help_fn_(preceding, partial);
    if (candidates.empty()) {
      block += "  (no candidates)\n";
    } else {
      int width = 80;
      struct winsize ws {};
      if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 &&
          ws.ws_col > 0) {
        width = ws.ws_col;
      }
      std::size_t w = 4;
      for (const auto &c : candidates) {
        w = std::max(w, c.name.size());
      }
      // A description longer than the line would wrap under the
      // names; it is cut instead, and `help <command>` has all of it.
      const std::size_t used = 2 + w + 3;
      const std::size_t room =
          static_cast<std::size_t>(width) > used + 4
              ? static_cast<std::size_t>(width) - used - 1
              : 0;
      for (const auto &c : candidates) {
        block += "  ";
        block += c.name;
        block += std::string(w - c.name.size() + 3, ' ');
        if (room > 0 && c.help.size() > room) {
          // Cut between characters, not inside one.
          std::size_t cut = room - 3;
          while (cut > 0 &&
                 (static_cast<unsigned char>(c.help[cut]) & 0xC0) ==
                     0x80) {
            --cut;
          }
          block += c.help.substr(0, cut) + "...";
        } else {
          block += c.help;
        }
        block += '\n';
      }
    }
    rx_.print("%s", block.c_str());
  }

  replxx::Replxx rx_;
  CompletionFn completion_fn_;
  HelpFn help_fn_;
  std::function<std::string()> overview_fn_;
  bool no_color_ = false;
  replxx::Replxx::Color hint_color_ = replxx::Replxx::Color::DEFAULT;
  // zsh-style completion-menu state (see MenuStep).
  bool menu_active_ = false;
  std::vector<std::string> menu_items_;
  int menu_index_ = -1;
  std::string menu_base_;
  std::size_t menu_token_start_ = 0;
  std::string menu_expected_text_;
  std::size_t menu_expected_cursor_ = 0;
  int menu_rows_ = 0;
};

}  // namespace

auto HintStyleFor(render::ColorDepth depth) -> HintStyle {
  switch (depth) {
    case render::ColorDepth::Ansi256:
    case render::ColorDepth::TrueColor:
      return {.xterm = render::kMutedXterm, .underline = false};
    case render::ColorDepth::Ansi16:
      return {.xterm = std::nullopt, .underline = true};
    case render::ColorDepth::None:
      break;
  }
  return {};
}

auto HintStyleFor(render::ColorDepth depth, const render::Theme &theme)
    -> HintStyle {
  auto style = HintStyleFor(depth);
  if (!style.xterm) return style;
  if (const auto index = render::XtermIndex(theme.dim)) {
    style.xterm = *index;
  }
  return style;
}

auto NewLineReader(bool no_color) -> std::unique_ptr<LineReader> {
  render::TerminalCaps caps;
  // Nothing is known about the terminal but that it has colour: the
  // sixteen-colour choices are the ones safe everywhere.
  caps.colors = no_color ? render::ColorDepth::None
                         : render::ColorDepth::Ansi16;
  caps.force_plain = no_color;
  return NewLineReader(caps);
}

auto NewLineReader(const render::TerminalCaps &caps)
    -> std::unique_ptr<LineReader> {
  if (::isatty(STDIN_FILENO) == 0) {
    return std::make_unique<StdinReader>();
  }
  const bool no_color =
      caps.force_plain || caps.colors == render::ColorDepth::None;
  return std::make_unique<ReplxxReader>(
      no_color, no_color ? HintStyle{} : HintStyleFor(caps.colors));
}

auto NewLineReader(const render::TerminalCaps &caps,
                   const render::Theme &theme)
    -> std::unique_ptr<LineReader> {
  if (::isatty(STDIN_FILENO) == 0) {
    return std::make_unique<StdinReader>();
  }
  const bool no_color =
      caps.force_plain || caps.colors == render::ColorDepth::None;
  return std::make_unique<ReplxxReader>(
      no_color, no_color ? HintStyle{} : HintStyleFor(caps.colors, theme));
}

}  // namespace einheit::cli
