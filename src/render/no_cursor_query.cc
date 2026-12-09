/// @file no_cursor_query.cc
/// @brief The cursor-shape query filter. See no_cursor_query.h.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/render/no_cursor_query.h"

#include <cstddef>

namespace einheit::cli::render {

auto NoCursorQuery::overflow(int_type c) -> int_type {
  if (traits_type::eq_int_type(c, traits_type::eof())) {
    return traits_type::not_eof(c);
  }
  return out_->sputc(traits_type::to_char_type(c));
}

auto NoCursorQuery::xsputn(const char *s, std::streamsize n)
    -> std::streamsize {
  const std::string_view chunk(s, static_cast<std::size_t>(n));
  if (chunk == kCursorShapeQuery || chunk == kCursorShapeRestore) {
    return n;
  }
  return out_->sputn(s, n);
}

auto NoCursorQuery::sync() -> int { return out_->pubsync(); }

}  // namespace einheit::cli::render
