/// @file theme.h
/// @brief Semantic → colour mapping for the whole rendering stack.
///
/// Colours are ftxui::Color values so truecolor terminals get the
/// real 24-bit RGB and older terminals get FTXUI's automatic
/// degradation to 256 / 16 / none. We always assume a dark
/// background; the curated RGB palette is the primary theme and
/// the ANSI-16 fallback is used only when caps can't do truecolor.
///
/// Per-user overrides live in `~/.einheit/theme.yaml`; colour values
/// accept either FTXUI enum names ("GreenLight") or `#RRGGBB` hex
/// literals.
// Copyright (c) 2026 Einheit Networks

#ifndef INCLUDE_EINHEIT_CLI_RENDER_THEME_H_
#define INCLUDE_EINHEIT_CLI_RENDER_THEME_H_

#include <expected>
#include <optional>
#include <string>
#include <vector>

#include <ftxui/screen/color.hpp>

#include "einheit/cli/error.h"
#include "einheit/cli/render/terminal_caps.h"

namespace einheit::cli::render {

/// Semantic palette. Every field maps one Semantic (or rendering
/// role) to a concrete ftxui::Color.
struct Theme {
  ftxui::Color good;
  ftxui::Color warn;
  ftxui::Color bad;
  ftxui::Color dim;
  ftxui::Color emphasis;
  ftxui::Color info;
  ftxui::Color border;
  ftxui::Color accent;       // logo + prompt glyph
  ftxui::Color prompt_user;  // the `user` part of user@target
  ftxui::Color prompt_at;    // the `@` separator
  ftxui::Color prompt_host;  // the `target` / `host` part
  /// A product's own colour, drawn bold on the prompt's glyph and on
  /// the first word of the product's name in the banner (the "f" of
  /// "f firewall"). Unset, as in every theme the framework ships, the
  /// glyph is `accent` and the name `emphasis`: a product adds its
  /// colour to a theme, a theme does not carry one.
  std::optional<ftxui::Color> brand;
};

/// Rich 24-bit dark palette — primary theme on dark terminals.
/// Named "psychotropic" — loosely after karl's nvim colourscheme.
/// @returns Truecolor dark theme.
auto DefaultDarkTrueColor() -> Theme;

/// ANSI-16 dark palette — used when caps don't report truecolor.
/// @returns ANSI dark theme.
auto DefaultDarkAnsi() -> Theme;

/// Named dark themes — shipped alternatives to psychotropic.
/// Each returns a Truecolor palette; callers can check caps and
/// fall back to DefaultDarkAnsi when the terminal doesn't support
/// RGB.
/// @returns The "ocean" theme (cool blue-teal).
auto OceanTheme() -> Theme;

/// @returns The "forest" theme (earthy greens + moss).
auto ForestTheme() -> Theme;

/// @returns The "solarized-dark" theme (Ethan Schoonover's palette).
auto SolarizedDarkTheme() -> Theme;

/// @returns The "high-contrast" theme (max legibility, minimal
/// hue — good for projectors or accessibility).
auto HighContrastTheme() -> Theme;

/// The "einheit" theme on a dark terminal: mono with signals. Ink
/// and greys for everything structural (the logo, the prompt, labels,
/// rules, headers in bold foreground), and a hue only for state:
/// good, warn and bad, in the web console's own green, amber and red
/// (assets/console/console.css in einheit-ui). It has no `brand`:
/// red is a product's colour, which the product adds.
/// @returns Truecolor dark theme.
auto EinheitDarkTheme() -> Theme;

/// The "einheit" theme on a light terminal, the console's paper.
/// @returns Truecolor light theme.
auto EinheitLightTheme() -> Theme;

/// The "einheit" theme as ANSI colour indices only, for a terminal
/// that paints its sixteen colours from the console's palette (the
/// web console's terminal does, from its CSS): the output then is the
/// page's colours, dark or light, and follows the page when it
/// switches. Its greys are colours 7 (labels, the host), 8 (dim, the
/// `@`) and 0 (rules), which only such a terminal makes greys; in any
/// other terminal of sixteen colours PickEinheitTheme draws them in
/// the terminal's foreground.
/// @returns ANSI theme.
auto EinheitAnsiTheme() -> Theme;

/// The einheit theme variant that suits this terminal.
/// @param caps Terminal capabilities.
/// @param prefer_light The terminal has a light background.
/// @param palette_terminal The terminal's sixteen colours are the
///   console's (the web console's terminal): use the ANSI variant
///   whatever the depth.
/// @returns EinheitAnsiTheme() for a palette terminal or one without
///   256 colours, else EinheitLightTheme() or EinheitDarkTheme().
auto PickEinheitTheme(const TerminalCaps &caps, bool prefer_light,
                      bool palette_terminal = false) -> Theme;

/// Look up a named theme. Known names (case-insensitive): einheit,
/// einheit-dark, einheit-light, einheit-ansi, psycho, psychotropic,
/// ocean, forest, solarized, solarized-dark, contrast, high-contrast.
/// @param name Theme name.
/// @returns Populated Theme, or std::nullopt if the name is
/// unknown.
auto NamedTheme(const std::string &name) -> std::optional<Theme>;

/// @returns Every name understood by NamedTheme(), sorted
/// alphabetically. Useful for `help` / `theme list` output.
auto NamedThemeList() -> std::vector<std::string>;

/// Rich 24-bit light palette — mirror of the dark palette with
/// darker foregrounds chosen to read on a white / cream background.
/// @returns Truecolor light theme.
auto DefaultLightTrueColor() -> Theme;

/// ANSI-16 light palette — non-bright variants so colours carry
/// enough contrast on a light terminal.
/// @returns ANSI light theme.
auto DefaultLightAnsi() -> Theme;

/// Best-effort detection: does the terminal have a light background?
/// Reads COLORFGBG (e.g. "0;15") — values of 7, 15, or >= 10 in the
/// background slot indicate a light terminal.
/// @returns True when the terminal likely uses a light background.
auto DetectLightTerminal() -> bool;

/// Pick a sensible theme based on caps + environment. When
/// `prefer_light` is true, picks a light palette; otherwise dark.
/// @param caps Terminal capabilities.
/// @param prefer_light Force the light variant.
/// @returns The theme that best matches the current terminal.
auto PickTheme(const TerminalCaps &caps, bool prefer_light = false)
    -> Theme;

/// The xterm-256 index nearest an RGB colour, from the 6x6x6 cube
/// or the grey ramp.
/// @param r Red, 0 to 255.
/// @param g Green, 0 to 255.
/// @param b Blue, 0 to 255.
/// @returns An index from 16 to 255.
auto NearestXterm(int r, int g, int b) -> int;

/// The xterm-256 index a colour is drawn in: its own for one of the
/// sixteen or of the cube, the nearest for RGB.
/// @param c Colour.
/// @returns The index, or nothing for `Color::Default`.
auto XtermIndex(ftxui::Color c) -> std::optional<int>;

/// The SGR sequence for muted text written without the FTXUI screen
/// layer (JSON punctuation): the theme's `dim` where the terminal has
/// 256 colours or more, else nothing, as MutedSgr decides.
/// @param theme The session's theme.
/// @param depth What the terminal can show.
/// @returns An SGR sequence, or "" for the terminal's own foreground.
auto DimSgr(const Theme &theme, ColorDepth depth) -> std::string;

/// Produce a raw ANSI SGR sequence for the given foreground colour,
/// suitable for use in prompts and status lines drawn without the
/// FTXUI screen layer. Returns "" when the colour is Default.
/// @param c Foreground colour.
/// @returns ANSI escape, e.g. "\x1b[38;2;122;162;247m".
auto FgAnsi(ftxui::Color c) -> std::string;

/// The one grey muted text is drawn in where the terminal has 256
/// colours or more: xterm 244, #808080.
///
/// Muted text used to be ANSI colour 8, "bright black", and what
/// colour 8 looks like is the terminal theme's to decide. Solarized
/// and a good many other dark themes make it the background or one
/// shade off it, so the completion hint, a table's dim cells and the
/// punctuation of `--format json` were there and could not be read.
/// A colour from the 256 cube is the same grey whatever the palette,
/// and this one is as far from black as it is from white (contrast
/// 5.3 and 3.9).
inline constexpr int kMutedXterm = 244;

/// The xterm-256 index muted text is drawn in.
/// @param depth What the terminal can show.
/// @returns `kMutedXterm` at 256 colours or more. Nothing at sixteen
///   colours or none, where the only foreground that cannot coincide
///   with the background is the terminal's own.
auto MutedXterm(ColorDepth depth) -> std::optional<int>;

/// The same choice as an ftxui colour.
/// @param depth What the terminal can show.
/// @returns The grey, or `Color::Default`.
auto MutedColor(ColorDepth depth) -> ftxui::Color;

/// The same choice as an SGR sequence, for text written without the
/// FTXUI screen layer.
/// @param depth What the terminal can show.
/// @returns `ESC[38;5;244m`, or "" for the terminal's own foreground.
auto MutedSgr(ColorDepth depth) -> std::string;

/// A theme with nothing in it that a terminal of this depth could
/// draw in its background colour.
///
/// At sixteen colours every grey there is belongs to the terminal
/// theme (colours 0, 7, 8 and 15), and an RGB grey from a named theme
/// or a theme file is mapped to the nearest of them on the way out.
/// So the roles that are greys by nature (`dim`, `border`,
/// `emphasis`, `prompt_at`) become the terminal's own foreground
/// there; emphasis is carried by bold. At 256 colours or more the
/// theme is returned as it is.
/// @param theme The theme the session asked for.
/// @param depth What the terminal can show.
/// @returns The theme to render with.
auto ForDepth(Theme theme, ColorDepth depth) -> Theme;

/// Errors raised by theme loading.
enum class ThemeError {
  /// File missing or unreadable.
  NotFound,
  /// YAML malformed.
  ParseFailed,
};

/// Parse "GreenLight" / "green-light" / "#9CE66E" / "9CE66E"
/// (case-insensitive). On failure, returns the provided fallback.
/// @param name Colour name or hex literal.
/// @param fallback Value returned on parse failure.
/// @returns Parsed ftxui::Color or fallback.
auto ParseColor(const std::string &name, ftxui::Color fallback)
    -> ftxui::Color;

/// Load a theme file. Missing keys keep their values from `base`.
/// @param path Absolute path to the YAML file.
/// @param base Starting theme (overrides merge onto this).
/// @returns Merged Theme or ThemeError.
auto LoadTheme(const std::string &path, Theme base)
    -> std::expected<Theme, Error<ThemeError>>;

}  // namespace einheit::cli::render

#endif  // INCLUDE_EINHEIT_CLI_RENDER_THEME_H_
