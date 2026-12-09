/// @file theme.cc
/// @brief Theme palette loading + selection.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/render/theme.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <yaml-cpp/yaml.h>

namespace einheit::cli::render {
namespace {

auto MakeError(ThemeError code, std::string message)
    -> Error<ThemeError> {
  return Error<ThemeError>{code, std::move(message)};
}

auto RGB(std::uint8_t r, std::uint8_t g, std::uint8_t b)
    -> ftxui::Color {
  return ftxui::Color::RGB(r, g, b);
}

auto Rgb(std::uint32_t hex) -> ftxui::Color {
  return RGB(static_cast<std::uint8_t>((hex >> 16) & 0xFF),
             static_cast<std::uint8_t>((hex >> 8) & 0xFF),
             static_cast<std::uint8_t>(hex & 0xFF));
}

auto Lower(std::string s) -> std::string {
  for (auto &c : s) c = static_cast<char>(std::tolower(c));
  return s;
}

auto NamedColor(const std::string &lower_name,
                ftxui::Color fallback) -> ftxui::Color {
  static const std::unordered_map<std::string, ftxui::Color> kMap = {
      {"default",      ftxui::Color::Default},
      {"black",        ftxui::Color::Black},
      {"red",          ftxui::Color::Red},
      {"green",        ftxui::Color::Green},
      {"yellow",       ftxui::Color::Yellow},
      {"blue",         ftxui::Color::Blue},
      {"magenta",      ftxui::Color::Magenta},
      {"cyan",         ftxui::Color::Cyan},
      {"white",        ftxui::Color::White},
      {"graydark",     ftxui::Color::GrayDark},
      {"graylight",    ftxui::Color::GrayLight},
      {"redlight",     ftxui::Color::RedLight},
      {"greenlight",   ftxui::Color::GreenLight},
      {"yellowlight",  ftxui::Color::YellowLight},
      {"bluelight",    ftxui::Color::BlueLight},
      {"magentalight", ftxui::Color::MagentaLight},
      {"cyanlight",    ftxui::Color::CyanLight},
  };
  auto it = kMap.find(lower_name);
  return it == kMap.end() ? fallback : it->second;
}

auto HexDigit(char c, int &out) -> bool {
  if (c >= '0' && c <= '9') { out = c - '0'; return true; }
  if (c >= 'a' && c <= 'f') { out = c - 'a' + 10; return true; }
  if (c >= 'A' && c <= 'F') { out = c - 'A' + 10; return true; }
  return false;
}

auto TryParseHex(const std::string &s, ftxui::Color &out) -> bool {
  std::string hex = s;
  if (!hex.empty() && hex.front() == '#') hex.erase(0, 1);
  if (hex.size() != 6) return false;
  int vals[6];
  for (int i = 0; i < 6; ++i) {
    if (!HexDigit(hex[i], vals[i])) return false;
  }
  out = RGB(static_cast<std::uint8_t>(vals[0] * 16 + vals[1]),
            static_cast<std::uint8_t>(vals[2] * 16 + vals[3]),
            static_cast<std::uint8_t>(vals[4] * 16 + vals[5]));
  return true;
}

auto ReadColor(const YAML::Node &n, const std::string &key,
               ftxui::Color &out) -> void {
  if (!n[key]) return;
  out = ParseColor(n[key].as<std::string>(), out);
}

}  // namespace

auto DefaultDarkTrueColor() -> Theme {
  // Psychotropic palette — hues lifted from karl's nvim colourscheme
  // (psychotropic.nvim). Louder and more playful than a typical
  // terminal theme, but each semantic stays distinct against a
  // near-black background.
  Theme t;
  t.good        = Rgb(0x99DA3D);  // lime — success, additions
  t.warn        = Rgb(0xF9CB52);  // khaki — caution, changes
  t.bad         = Rgb(0xFF5454);  // red — failure, removals
  // The three below are not hues, and this theme is what a terminal
  // gets whose background nobody could ask about (COLORFGBG is rarely
  // set). So they are the ones that must read on any background: the
  // mid grey of kMutedXterm, and for emphasis the terminal's own
  // foreground, which the renderer sets bold. Near-white headers on
  // a white terminal were not there at all.
  t.dim         = Rgb(0x808080);  // xterm 244, muted context
  t.emphasis    = ftxui::Color::Default;
  t.info        = Rgb(0x4DB9F4);  // electric blue — labels
  t.border      = Rgb(0x808080);  // xterm 244, table rules
  t.accent      = Rgb(0xE061F9);  // violet — logo + prompt glyph
  t.prompt_user = Rgb(0xADADF3);  // lavender — the `user` part
  t.prompt_at   = Rgb(0x808080);  // grey50 — the `@` separator
  t.prompt_host = Rgb(0x7FD3A5);  // turquoise — the host part
  return t;
}

auto DefaultDarkAnsi() -> Theme {
  Theme t;
  t.good        = ftxui::Color::GreenLight;
  t.warn        = ftxui::Color::YellowLight;
  t.bad         = ftxui::Color::RedLight;
  // No grey at all: colours 0, 7, 8 and 15 are whatever the terminal
  // theme says, and each of them is some theme's background. Colour 8
  // ("bright black", GrayDark) is the background of Solarized dark.
  t.dim         = ftxui::Color::Default;
  t.emphasis    = ftxui::Color::Default;
  t.info        = ftxui::Color::CyanLight;
  t.border      = ftxui::Color::Default;
  t.accent      = ftxui::Color::CyanLight;
  t.prompt_user = ftxui::Color::MagentaLight;
  t.prompt_at   = ftxui::Color::Default;
  t.prompt_host = ftxui::Color::CyanLight;
  return t;
}

auto DefaultLightTrueColor() -> Theme {
  // Darker foregrounds so each semantic carries enough contrast on
  // a near-white background. Same hues as the dark theme but lower
  // L* values.
  Theme t;
  t.good        = Rgb(0x3E7F2B);  // deep forest lime
  t.warn        = Rgb(0xB06B00);  // burnt amber
  t.bad         = Rgb(0xBF3C4F);  // wine coral
  t.dim         = Rgb(0x737B85);  // mid-slate
  t.emphasis    = Rgb(0x1C1D22);  // near-black, slight warm
  t.info        = Rgb(0x0077AA);  // ocean blue
  t.border      = Rgb(0xC3C7D0);  // pale steel
  t.accent      = Rgb(0x3351A9);  // royal blue
  t.prompt_user = Rgb(0x8839EF);  // royal purple — user
  t.prompt_at   = Rgb(0x9AA0A6);  // mid grey — @
  t.prompt_host = Rgb(0x005BAA);  // deep blue — host
  return t;
}

auto OceanTheme() -> Theme {
  Theme t;
  t.good        = Rgb(0x4EC9B0);  // teal
  t.warn        = Rgb(0xF5C971);  // sandy
  t.bad         = Rgb(0xE26D6D);  // coral
  t.dim         = Rgb(0x5A6A7A);  // deep slate
  t.emphasis    = Rgb(0xE4F0FA);  // sea-foam white
  t.info        = Rgb(0x6BB6FF);  // bright blue
  t.border      = Rgb(0x2A3A4A);  // deep navy
  t.accent      = Rgb(0x3FA9F5);  // azure
  t.prompt_user = Rgb(0x5BC8FF);  // cyan
  t.prompt_at   = Rgb(0x4A5A6A);  // muted navy
  t.prompt_host = Rgb(0x8FD8C8);  // pale teal
  return t;
}

auto ForestTheme() -> Theme {
  Theme t;
  t.good        = Rgb(0x85C46C);  // fresh leaf
  t.warn        = Rgb(0xD4A84B);  // mustard
  t.bad         = Rgb(0xCB6565);  // rust
  t.dim         = Rgb(0x5E6A50);  // moss
  t.emphasis    = Rgb(0xEAE6D8);  // parchment
  t.info        = Rgb(0x7FB876);  // fern
  t.border      = Rgb(0x38402E);  // bark
  t.accent      = Rgb(0xBDD364);  // lime
  t.prompt_user = Rgb(0xD1B875);  // honey
  t.prompt_at   = Rgb(0x6A725A);  // grey-green
  t.prompt_host = Rgb(0x95C89C);  // sage
  return t;
}

auto SolarizedDarkTheme() -> Theme {
  // Ethan Schoonover's Solarized palette mapped to our semantics.
  Theme t;
  t.good        = Rgb(0x859900);  // green
  t.warn        = Rgb(0xB58900);  // yellow
  t.bad         = Rgb(0xDC322F);  // red
  t.dim         = Rgb(0x586E75);  // base01
  t.emphasis    = Rgb(0xFDF6E3);  // base3
  t.info        = Rgb(0x268BD2);  // blue
  t.border      = Rgb(0x073642);  // base02
  t.accent      = Rgb(0x6C71C4);  // violet
  t.prompt_user = Rgb(0xD33682);  // magenta
  t.prompt_at   = Rgb(0x657B83);  // base0
  t.prompt_host = Rgb(0x2AA198);  // cyan
  return t;
}

auto HighContrastTheme() -> Theme {
  // Near-monochromatic — foregrounds are bright, hues muted. Good
  // on projectors, photocopiers, or for colour-vision-deficient
  // operators who need maximum legibility.
  Theme t;
  t.good        = Rgb(0xFFFFFF);  // pure white
  t.warn        = Rgb(0xFFD700);  // gold
  t.bad         = Rgb(0xFF6B6B);  // soft red
  t.dim         = Rgb(0xA0A0A0);  // mid-grey
  t.emphasis    = Rgb(0xFFFFFF);
  t.info        = Rgb(0xE0E0E0);  // near-white
  t.border      = Rgb(0x808080);
  t.accent      = Rgb(0xFFFFFF);
  t.prompt_user = Rgb(0xFFFFFF);
  t.prompt_at   = Rgb(0xA0A0A0);
  t.prompt_host = Rgb(0xE0E0E0);
  return t;
}

auto EinheitDarkTheme() -> Theme {
  // Mono with signals: ink and greys for everything structural, a hue
  // only where something is good, changing or wrong. The ground is
  // einheit black (#111111) under white (#f2f1ec), the terminal's
  // own foreground; emphasis, the logo, the prompt's user and glyph
  // are that foreground. The signals are the console's own
  // (console.css: --c-green, --c-amber, --c-red-text). No red but
  // `bad`: red is a product's colour (`brand`), not einheit's.
  Theme t;
  t.good = Rgb(0x7FD6A8);
  t.warn = Rgb(0xE6C07B);
  t.bad = Rgb(0xFF7A70);
  t.dim = Rgb(0x8A8A85);
  t.emphasis = ftxui::Color::Default;
  t.info = Rgb(0xB8B7B1);
  t.border = Rgb(0x4A4A47);
  t.accent = ftxui::Color::Default;
  t.prompt_user = ftxui::Color::Default;
  t.prompt_at = Rgb(0x8A8A85);
  t.prompt_host = Rgb(0xB8B7B1);
  return t;
}

auto EinheitLightTheme() -> Theme {
  // The same on the console's paper (#f6f6f3 under #111111).
  Theme t;
  t.good = Rgb(0x1A7F52);
  t.warn = Rgb(0x8A5A00);
  t.bad = Rgb(0xC9302A);
  t.dim = Rgb(0x6E6E6A);
  t.emphasis = ftxui::Color::Default;
  t.info = Rgb(0x3D3D3A);
  t.border = Rgb(0xB9B9B3);
  t.accent = ftxui::Color::Default;
  t.prompt_user = ftxui::Color::Default;
  t.prompt_at = Rgb(0x6E6E6A);
  t.prompt_host = Rgb(0x3D3D3A);
  return t;
}

auto EinheitAnsiTheme() -> Theme {
  // Plain indices, never an RGB value: the terminal's palette decides
  // what each looks like. The web console's terminal paints them from
  // the page: 1, 2 and 3 are --c-red-text, --c-green and --c-amber;
  // the greys are 7 (--c-text2: labels, the host), 8 (--c-muted:
  // dim, the `@`) and 0 (--c-border-strong: rules).
  Theme t;
  t.good = ftxui::Color::Green;
  t.warn = ftxui::Color::Yellow;
  t.bad = ftxui::Color::Red;
  t.dim = ftxui::Color::GrayDark;
  t.emphasis = ftxui::Color::Default;
  t.info = ftxui::Color::GrayLight;
  t.border = ftxui::Color::Black;
  t.accent = ftxui::Color::Default;
  t.prompt_user = ftxui::Color::Default;
  t.prompt_at = ftxui::Color::GrayDark;
  t.prompt_host = ftxui::Color::GrayLight;
  return t;
}

auto PickEinheitTheme(const TerminalCaps &caps, bool prefer_light,
                      bool palette_terminal) -> Theme {
  const bool rgb = !caps.force_plain &&
                   (caps.colors == ColorDepth::TrueColor ||
                    caps.colors == ColorDepth::Ansi256);
  if (palette_terminal) return EinheitAnsiTheme();
  if (!rgb) {
    // A terminal of sixteen colours whose palette is its own: any of
    // its greys may be its background, so every grey role is its
    // foreground and only the signals keep a colour.
    auto t = ForDepth(EinheitAnsiTheme(), caps.colors);
    t.info = ftxui::Color::Default;
    t.prompt_host = ftxui::Color::Default;
    return t;
  }
  return prefer_light ? EinheitLightTheme() : EinheitDarkTheme();
}

auto NamedTheme(const std::string &name)
    -> std::optional<Theme> {
  const std::string n = Lower(name);
  if (n == "einheit" || n == "einheit-dark") return EinheitDarkTheme();
  if (n == "einheit-light") return EinheitLightTheme();
  if (n == "einheit-ansi") return EinheitAnsiTheme();
  if (n == "psycho" || n == "psychotropic" || n == "default") {
    return DefaultDarkTrueColor();
  }
  if (n == "ansi" || n == "dark-ansi") return DefaultDarkAnsi();
  if (n == "ocean") return OceanTheme();
  if (n == "forest") return ForestTheme();
  if (n == "solarized" || n == "solarized-dark") {
    return SolarizedDarkTheme();
  }
  if (n == "contrast" || n == "high-contrast") {
    return HighContrastTheme();
  }
  return std::nullopt;
}

auto NamedThemeList() -> std::vector<std::string> {
  return {
      "einheit",      "einheit-ansi",  "einheit-light",
      "forest",       "high-contrast", "ocean",
      "psychotropic", "solarized-dark",
  };
}

auto DefaultLightAnsi() -> Theme {
  Theme t;
  t.good        = ftxui::Color::Green;
  t.warn        = ftxui::Color::Yellow;
  t.bad         = ftxui::Color::Red;
  // No grey, for the reason DefaultDarkAnsi gives: colour 7
  // (GrayLight) on a light terminal is the background or next to it.
  t.dim         = ftxui::Color::Default;
  t.emphasis    = ftxui::Color::Default;
  t.info        = ftxui::Color::Blue;
  t.border      = ftxui::Color::Default;
  t.accent      = ftxui::Color::Blue;
  t.prompt_user = ftxui::Color::Magenta;
  t.prompt_at   = ftxui::Color::Default;
  t.prompt_host = ftxui::Color::Blue;
  return t;
}

auto DetectLightTerminal() -> bool {
  const char *env = std::getenv("COLORFGBG");
  if (!env) return false;
  std::string s(env);
  const auto last = s.find_last_of(';');
  if (last == std::string::npos) return false;
  try {
    const int bg = std::stoi(s.substr(last + 1));
    return bg == 7 || bg >= 10;
  } catch (...) {
    return false;
  }
}

auto PickTheme(const TerminalCaps &caps, bool prefer_light) -> Theme {
  const bool truecolor =
      !caps.force_plain &&
      (caps.colors == ColorDepth::TrueColor ||
       caps.colors == ColorDepth::Ansi256);
  if (prefer_light) {
    return truecolor ? DefaultLightTrueColor() : DefaultLightAnsi();
  }
  if (caps.force_plain || caps.colors == ColorDepth::None) {
    return DefaultDarkAnsi();
  }
  return truecolor ? DefaultDarkTrueColor() : DefaultDarkAnsi();
}

auto MutedXterm(ColorDepth depth) -> std::optional<int> {
  if (depth == ColorDepth::Ansi256 || depth == ColorDepth::TrueColor) {
    return kMutedXterm;
  }
  return std::nullopt;
}

auto MutedColor(ColorDepth depth) -> ftxui::Color {
  if (!MutedXterm(depth)) return ftxui::Color::Default;
  return ftxui::Color::Palette256::Grey50;
}

auto MutedSgr(ColorDepth depth) -> std::string {
  const auto index = MutedXterm(depth);
  if (!index) return "";
  return std::format("\x1b[38;5;{}m", *index);
}

auto ForDepth(Theme theme, ColorDepth depth) -> Theme {
  if (MutedXterm(depth)) return theme;
  theme.dim = ftxui::Color::Default;
  theme.border = ftxui::Color::Default;
  theme.emphasis = ftxui::Color::Default;
  theme.prompt_at = ftxui::Color::Default;
  return theme;
}

auto XtermIndex(ftxui::Color c) -> std::optional<int> {
  // FTXUI says what a colour is only by how it prints it: "39" for
  // the default, "3N"/"9N" for the sixteen, "38;5;N" for the cube and
  // "38;2;R;G;B" for RGB.
  const std::string p = c.Print(/*is_background_color=*/false);
  std::vector<int> n;
  std::size_t at = 0;
  while (at < p.size()) {
    const auto semi = p.find(';', at);
    const auto part = p.substr(at, semi == std::string::npos
                                       ? std::string::npos
                                       : semi - at);
    try {
      n.push_back(std::stoi(part));
    } catch (...) {
      return std::nullopt;
    }
    if (semi == std::string::npos) break;
    at = semi + 1;
  }
  if (n.size() == 1 && n[0] >= 30 && n[0] <= 37) return n[0] - 30;
  if (n.size() == 1 && n[0] >= 90 && n[0] <= 97) return n[0] - 90 + 8;
  if (n.size() == 3 && n[0] == 38 && n[1] == 5) return n[2];
  if (n.size() == 5 && n[0] == 38 && n[1] == 2) {
    return NearestXterm(n[2], n[3], n[4]);
  }
  return std::nullopt;
}

auto NearestXterm(int r, int g, int b) -> int {
  // The 6x6x6 cube (16 to 231) and the grey ramp (232 to 255), as
  // xterm defines them; whichever is closer.
  constexpr int kLevels[] = {0, 95, 135, 175, 215, 255};
  auto level = [&](int v) {
    int best = 0;
    for (int i = 1; i < 6; ++i) {
      if (std::abs(kLevels[i] - v) < std::abs(kLevels[best] - v)) {
        best = i;
      }
    }
    return best;
  };
  auto dist = [&](int x, int y, int z) {
    return (x - r) * (x - r) + (y - g) * (y - g) + (z - b) * (z - b);
  };
  const int cr = level(r), cg = level(g), cb = level(b);
  const int cube = 16 + 36 * cr + 6 * cg + cb;
  const int cube_d = dist(kLevels[cr], kLevels[cg], kLevels[cb]);
  const int mean = (r + g + b) / 3;
  const int step = std::clamp((mean - 8 + 5) / 10, 0, 23);
  const int grey = 8 + 10 * step;
  return dist(grey, grey, grey) < cube_d ? 232 + step : cube;
}

auto DimSgr(const Theme &theme, ColorDepth depth) -> std::string {
  if (!MutedXterm(depth)) return "";
  if (theme.dim == ftxui::Color::Default) return MutedSgr(depth);
  return FgAnsi(theme.dim);
}

auto FgAnsi(ftxui::Color c) -> std::string {
  // FTXUI has Color::Print(background) returning an SGR. Wrap it in
  // ESC[..m brackets — Print returns only the payload digits.
  std::string payload = c.Print(/*is_background_color=*/false);
  if (payload.empty()) return "";
  return std::format("\x1b[{}m", payload);
}

auto ParseColor(const std::string &name, ftxui::Color fallback)
    -> ftxui::Color {
  if (name.empty()) return fallback;
  ftxui::Color parsed;
  if (TryParseHex(name, parsed)) return parsed;
  std::string l = Lower(name);
  l.erase(std::remove(l.begin(), l.end(), '-'), l.end());
  l.erase(std::remove(l.begin(), l.end(), '_'), l.end());
  return NamedColor(l, fallback);
}

auto LoadTheme(const std::string &path, Theme base)
    -> std::expected<Theme, Error<ThemeError>> {
  if (!std::filesystem::exists(path)) {
    return std::unexpected(MakeError(
        ThemeError::NotFound,
        std::format("theme file not found: {}", path)));
  }
  try {
    auto doc = YAML::LoadFile(path);
    Theme t = base;
    ReadColor(doc, "good", t.good);
    ReadColor(doc, "warn", t.warn);
    ReadColor(doc, "bad", t.bad);
    ReadColor(doc, "dim", t.dim);
    ReadColor(doc, "emphasis", t.emphasis);
    ReadColor(doc, "info", t.info);
    ReadColor(doc, "border", t.border);
    ReadColor(doc, "accent", t.accent);
    ReadColor(doc, "prompt_user", t.prompt_user);
    ReadColor(doc, "prompt_at", t.prompt_at);
    ReadColor(doc, "prompt_host", t.prompt_host);
    if (doc["brand"]) {
      t.brand = ParseColor(doc["brand"].as<std::string>(),
                           t.brand.value_or(t.accent));
    }
    return t;
  } catch (const YAML::Exception &e) {
    return std::unexpected(
        MakeError(ThemeError::ParseFailed, e.what()));
  } catch (const std::exception &e) {
    return std::unexpected(
        MakeError(ThemeError::ParseFailed, e.what()));
  }
}

}  // namespace einheit::cli::render
