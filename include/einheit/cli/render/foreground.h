/// @file foreground.h
/// @brief A foreground colour that does not inherit.
///
/// ftxui::color(Color::Default) is transparent: the text keeps the
/// colour of the element around it. A table or a banner stains its
/// frame with the theme's `border`, and so every cell and logo line
/// whose role is the terminal's own foreground (Default) was drawn in
/// the border colour too, which in a theme with dark rules is text
/// that can hardly be read. Foreground() draws Default as the
/// terminal's foreground, whatever the parent.
// Copyright (c) 2026 Einheit Networks

#ifndef INCLUDE_EINHEIT_CLI_RENDER_FOREGROUND_H_
#define INCLUDE_EINHEIT_CLI_RENDER_FOREGROUND_H_

#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/color.hpp>

namespace einheit::cli::render {

/// Draw an element in a foreground colour, Default included.
/// @param c Colour; Default is the terminal's own foreground.
/// @returns A decorator.
auto Foreground(ftxui::Color c) -> ftxui::Decorator;

}  // namespace einheit::cli::render

#endif  // INCLUDE_EINHEIT_CLI_RENDER_FOREGROUND_H_
