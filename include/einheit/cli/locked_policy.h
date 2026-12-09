/// @file locked_policy.h
/// @brief Which of the shell's own commands `--locked` refuses.
///
/// Locked mode is for a CLI whose user must not reach the host: a
/// restricted login, or a product's web terminal (f's runs einheit-f
/// --locked as root for a person the web console vouched for). The
/// shell already keeps no history on disk, runs no `$PAGER`, loads no
/// legacy alias file and follows no `include:` there. These are the
/// commands that still reach outside the CLI, and are refused:
///
/// - `shell`: a host shell, whatever it does today.
/// - `alias <name> ...`, `alias delete <name>`: they write the
///   per-user alias file (listing them is fine).
/// - `macro record`, `macro run`, `macro list`, `macro show`,
///   `macro delete`: macros are files under the user's home, and a
///   macro's name goes into that path.
/// - `daemon start`, `daemon status`: they run systemctl through a
///   shell.
/// - `pager external`: `$PAGER` is a program.
///
/// Output pipes (`| grep`, `| less`; pipes.h) are not refused: every
/// filter runs inside the CLI, none names a file, and the pager is
/// the built-in one.
///
/// `theme use` and `statusbar` are not refused: they change this
/// session, and in locked mode they are not written to disk.
// Copyright (c) 2026 Einheit Networks

#ifndef INCLUDE_EINHEIT_CLI_LOCKED_POLICY_H_
#define INCLUDE_EINHEIT_CLI_LOCKED_POLICY_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace einheit::cli {

/// Why `--locked` refuses a shell command, or nullopt.
/// @param path The command's path, as parsed (`macro list`).
/// @param args Its arguments.
auto LockedRefusal(std::string_view path,
                   const std::vector<std::string> &args)
    -> std::optional<std::string>;

}  // namespace einheit::cli

#endif  // INCLUDE_EINHEIT_CLI_LOCKED_POLICY_H_
