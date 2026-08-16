/// @file editor.cc
/// @brief Editor preference — probe, resolve, persist.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/editor.h"

#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include <yaml-cpp/yaml.h>

namespace einheit::cli {
namespace {

auto MakeError(EditorError code, std::string message) -> Error<EditorError> {
  return Error<EditorError>{code, std::move(message)};
}

// Take the command word out of an $EDITOR that carries arguments
// ("nano -w", "code --wait"). Probing "nano -w" as a filename finds
// nothing and reports a perfectly present editor as absent.
auto CommandWord(const std::string &s) -> std::string {
  const auto sp = s.find(' ');
  return sp == std::string::npos ? s : s.substr(0, sp);
}

}  // namespace

auto EditorCandidates() -> std::vector<std::string> {
  return {"nano", "vi", "vim", "vim.tiny", "emacs", "mcedit",
          "joe",  "ne", "micro", "ed"};
}

auto WhichBinary(const std::string &name) -> std::string {
  const auto cmd = CommandWord(name);
  if (cmd.empty()) return {};
  if (cmd.find('/') != std::string::npos) {
    return ::access(cmd.c_str(), X_OK) == 0 ? cmd : std::string();
  }
  const char *path = std::getenv("PATH");
  // An empty PATH is a box with no PATH, not a box with the default
  // one; searching a guessed list would report an editor the operator's
  // shell cannot run.
  if (!path || *path == '\0') return {};
  std::string dirs(path);
  std::size_t pos = 0;
  while (pos <= dirs.size()) {
    const auto sep = dirs.find(':', pos);
    auto dir = dirs.substr(
        pos, sep == std::string::npos ? std::string::npos : sep - pos);
    if (dir.empty()) dir = ".";
    const auto full = dir + "/" + cmd;
    if (::access(full.c_str(), X_OK) == 0) return full;
    if (sep == std::string::npos) break;
    pos = sep + 1;
  }
  return {};
}

auto EditorSourceWord(EditorSource s) -> std::string {
  switch (s) {
    case EditorSource::kStored:
      return "the stored preference";
    case EditorSource::kVisual:
      return "$VISUAL";
    case EditorSource::kEnvironment:
      return "$EDITOR";
    case EditorSource::kUnset:
      break;
  }
  return "nothing";
}

auto InstalledEditors(const EditorInputs &in, const WhichFn &which)
    -> std::vector<std::string> {
  std::vector<std::string> out;
  const auto add = [&](const std::string &raw) {
    const auto name = CommandWord(raw);
    if (name.empty()) return;
    if (std::find(out.begin(), out.end(), name) != out.end()) return;
    if (which(name).empty()) return;
    out.push_back(name);
  };
  for (const auto &c : EditorCandidates()) add(c);
  // Anything the operator or the environment named, so a box carrying
  // an editor this list never heard of is not told it has none.
  add(in.stored);
  add(in.visual);
  add(in.environment);
  return out;
}

auto ResolveEditor(const EditorInputs &in, const WhichFn &which)
    -> EditorChoice {
  EditorChoice out;
  out.installed = InstalledEditors(in, which);
  if (!in.stored.empty()) {
    out.asked = in.stored;
    out.source = EditorSource::kStored;
  } else if (!in.visual.empty()) {
    out.asked = in.visual;
    out.source = EditorSource::kVisual;
  } else if (!in.environment.empty()) {
    out.asked = in.environment;
    out.source = EditorSource::kEnvironment;
  } else {
    // Nothing said anything. This — and only this — is a first use.
    out.needs_prompt = true;
    return out;
  }
  if (!which(out.asked).empty()) {
    out.chosen = CommandWord(out.asked);
    return out;
  }
  // Asked for something that is not here. `chosen` stays empty on
  // purpose: quietly running a different editor is how an operator ends
  // up in vi believing they are in nano, and the operator is the one
  // who has to choose the replacement.
  out.asked_missing = true;
  return out;
}

auto EditorPreferencePath() -> std::string {
  const char *home = std::getenv("HOME");
  if (!home || *home == '\0') return {};
  return std::format("{}/.einheit/editor.yaml", home);
}

auto LoadEditorPreference(const std::string &path)
    -> std::optional<std::string> {
  if (path.empty()) return std::nullopt;
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) return std::nullopt;
  try {
    auto doc = YAML::LoadFile(path);
    if (!doc["editor"]) return std::nullopt;
    auto name = doc["editor"].as<std::string>();
    if (name.empty()) return std::nullopt;
    return name;
  } catch (const std::exception &) {
    // A malformed preference file must not stop the operator editing.
    // It is a preference, not a configuration.
    return std::nullopt;
  }
}

auto ReadEditorInputs(const std::string &path) -> EditorInputs {
  EditorInputs in;
  const auto file = path.empty() ? EditorPreferencePath() : path;
  if (auto stored = LoadEditorPreference(file)) in.stored = *stored;
  if (const char *v = std::getenv("VISUAL"); v && *v) {
    in.visual = v;
  }
  if (const char *e = std::getenv("EDITOR"); e && *e) {
    in.environment = e;
  }
  return in;
}

auto SaveEditorPreference(const std::string &path, const std::string &name,
                          const WhichFn &which)
    -> std::expected<void, Error<EditorError>> {
  if (path.empty()) {
    return std::unexpected(MakeError(
        EditorError::NoHome,
        "no $HOME, so there is nowhere to keep a per-user preference"));
  }
  if (which(name).empty()) {
    return std::unexpected(MakeError(
        EditorError::NotInstalled,
        std::format("there is no '{}' on this box", CommandWord(name))));
  }
  std::error_code ec;
  std::filesystem::create_directories(
      std::filesystem::path(path).parent_path(), ec);
  const auto tmp = std::format("{}.tmp.{}", path,
                               static_cast<long>(::getpid()));
  {
    std::ofstream f(tmp, std::ios::trunc);
    if (!f.is_open()) {
      return std::unexpected(MakeError(
          EditorError::WriteFailed,
          std::format("cannot write {}", path)));
    }
    f << "# einheit operator preference — per user, not device config\n";
    f << "editor: " << name << "\n";
    f.flush();
    if (!f) {
      return std::unexpected(MakeError(EditorError::WriteFailed,
                                       "short write to preference file"));
    }
  }
  std::filesystem::rename(tmp, path, ec);
  if (ec) {
    std::filesystem::remove(tmp, ec);
    return std::unexpected(MakeError(
        EditorError::WriteFailed,
        std::format("cannot replace {}: {}", path, ec.message())));
  }
  return {};
}

}  // namespace einheit::cli
