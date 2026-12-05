/// @file terminal_caps.h
/// @brief Terminal capability detection. Probed once at CLI startup,
/// passed to every renderer.
// Copyright (c) 2026 Einheit Networks

#ifndef INCLUDE_EINHEIT_CLI_RENDER_TERMINAL_CAPS_H_
#define INCLUDE_EINHEIT_CLI_RENDER_TERMINAL_CAPS_H_

#include <cstdint>

namespace einheit::cli::render {

/// Colour depth supported by the current terminal.
enum class ColorDepth {
  None,
  Ansi16,
  Ansi256,
  TrueColor,
};

/// What the renderer knows about the output destination.
struct TerminalCaps {
  /// Colour depth.
  ColorDepth colors = ColorDepth::None;
  /// True if the terminal can render Unicode box / block chars.
  bool unicode = false;
  /// True if stdout is a real TTY.
  bool is_tty = false;
  /// True if the user (or pipe context) forced plain output.
  bool force_plain = false;
  /// Terminal width in columns. Always non-zero; 80 when unknown.
  std::uint16_t width = 80;
  /// Terminal height in rows.
  std::uint16_t height = 24;
  /// True when nothing said how wide the output is: stdout is not a
  /// terminal and neither $COLUMNS nor --width gave a width. Tables
  /// then render at their natural width instead of clipping to the
  /// 80-column guess in `width`, which prose wrapping still uses.
  bool unbounded_width = false;
};

/// Probe env, isatty(), ioctl(TIOCGWINSZ), $COLUMNS, locale.
/// @returns A populated TerminalCaps.
auto DetectTerminal() -> TerminalCaps;

/// Decide the output width from what detection found.
/// @param tty_cols Columns reported by ioctl(TIOCGWINSZ); 0 if none.
/// @param is_tty True if stdout is a terminal.
/// @param columns_env Value of $COLUMNS, or nullptr if unset.
/// @returns `tty_cols` when non-zero, else $COLUMNS when it is a
///   positive integer that fits, else 80 on a terminal and 0 when
///   stdout is not one (DetectTerminal() reports that as
///   `unbounded_width`).
auto ResolveWidth(std::uint16_t tty_cols, bool is_tty,
                  const char *columns_env) -> std::uint16_t;

/// Flags mirrored from the argv (--color=always|never|auto,
/// --ascii, --width=N). Overrides applied on top of DetectTerminal().
struct CapOverrides {
  /// -1 = auto, 0 = never, 1 = always.
  int color = -1;
  /// Force ASCII-only box drawing regardless of unicode support.
  bool force_ascii = false;
  /// If non-zero, override detected width.
  std::uint16_t width = 0;
};

/// Apply the overrides to a base TerminalCaps.
/// @param base Detected capabilities.
/// @param overrides Values from argv.
/// @returns Effective TerminalCaps after overrides.
auto ApplyOverrides(TerminalCaps base, const CapOverrides &overrides)
    -> TerminalCaps;

}  // namespace einheit::cli::render

#endif  // INCLUDE_EINHEIT_CLI_RENDER_TERMINAL_CAPS_H_
