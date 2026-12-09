/// @file locked_policy.cc
/// @brief Which of the shell's own commands `--locked` refuses. See
/// locked_policy.h.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/locked_policy.h"

#include <format>

namespace einheit::cli {

auto LockedRefusal(std::string_view path,
                   const std::vector<std::string> &args)
    -> std::optional<std::string> {
  if (path == "shell") {
    return std::string("shell escape disabled by --locked");
  }
  if (path == "alias" && !args.empty()) {
    return std::string(
        "aliases are not written in a locked shell: `alias` lists them");
  }
  if (path.starts_with("macro ")) {
    return std::format("`{}` is disabled by --locked: macros are files",
                       std::string(path));
  }
  if (path == "pager" && !args.empty() && args[0] == "external") {
    return std::string(
        "$PAGER is a program, and a locked shell runs none: long "
        "output goes to the built-in pager (`pager builtin`), or "
        "`pager off` prints it");
  }
  if (path.starts_with("daemon ")) {
    return std::format("`{}` is disabled by --locked", std::string(path));
  }
  return std::nullopt;
}

}  // namespace einheit::cli
