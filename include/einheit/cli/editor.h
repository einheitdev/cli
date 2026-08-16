// Copyright (c) 2026 Einheit Networks
/// @file editor.h
/// @brief Which editor this operator gets, and where that preference
/// lives.
///
/// APPLIANCE_PLAN Tier 1 item 8 puts the rule plainly: the editor is an
/// OPERATOR PREFERENCE, not device configuration. It belongs beside
/// `~/.einheit/theme.yaml` and `~/.einheit/aliases.yaml` — per user, not
/// per box, never in the committed config and never in a backup of it.
/// Resolution order is stored preference → `$VISUAL` → `$EDITOR` →
/// first-use prompt.
///
/// The prompt PROBES. An appliance image is not a workstation: `vim`
/// is a workstation habit and is not installed, `nano` usually is, and
/// on a BusyBox image `vi` is a symlink. The office-deployment
/// rehearsal found `set editor` accepting a hardcoded `vim|nano|emacs`
/// while `vim` was absent, and reporting the missing binary as
/// `exited with code 127` — a program that ran and failed, rather than
/// a program that is not there. So every list this module produces is
/// the result of asking the filesystem, and a name is never offered,
/// stored, or run without that question having been asked.

#ifndef INCLUDE_EINHEIT_CLI_EDITOR_H_
#define INCLUDE_EINHEIT_CLI_EDITOR_H_

#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "einheit/cli/error.h"

namespace einheit::cli {

/// Why an editor-preference operation failed.
enum class EditorError {
  /// No `$HOME`, so there is no per-user preference file to use.
  NoHome,
  /// The preference file could not be written.
  WriteFailed,
  /// The preference file exists but could not be parsed.
  Malformed,
  /// The requested editor is not installed on this box.
  NotInstalled,
};

/// Editor names worth ASKING about on an appliance image, in the order
/// a first-use prompt should offer whichever of them are there.
///
/// This is a list of questions, never a list of answers: nothing here
/// is offered or stored without `WhichBinary` having confirmed it, and
/// anything the operator or the environment names is probed too, so a
/// box carrying an editor nobody thought of is not told it has none.
/// `nano` leads because it is what a Debian base installs and what a
/// person who has never used vi can leave again.
auto EditorCandidates() -> std::vector<std::string>;

/// Absolute path of `name` on `$PATH`, or empty when it is not there.
/// A name containing '/' is taken as a path and tested directly.
/// @param name Command name or path.
/// @returns The resolved path, or empty.
auto WhichBinary(const std::string &name) -> std::string;

/// A filesystem probe. Injected so the resolution logic is testable
/// without depending on what happens to be installed on the machine
/// running the tests.
using WhichFn = std::function<std::string(const std::string &)>;

/// Where the editor preference is resolved from.
enum class EditorSource {
  /// Nothing said anything; the operator has to be asked.
  kUnset,
  /// `~/.einheit/editor.yaml`.
  kStored,
  /// `$VISUAL`.
  kVisual,
  /// `$EDITOR`.
  kEnvironment,
};

/// Human word for a source, so the CLI and the tests spell it once.
/// @param s Source.
/// @returns "the stored preference", "$VISUAL", "$EDITOR" or "nothing".
auto EditorSourceWord(EditorSource s) -> std::string;

/// The inputs a resolution is made from. Passed explicitly rather than
/// read from the environment inside the resolver, so a test can state
/// the whole situation.
struct EditorInputs {
  /// Name from `~/.einheit/editor.yaml`, empty when none is stored.
  std::string stored;
  /// `$VISUAL`, empty when unset.
  std::string visual;
  /// `$EDITOR`, empty when unset.
  std::string environment;
};

/// What `edit` will actually run, and why.
struct EditorChoice {
  /// The name that was asked for; empty when nothing named one.
  std::string asked;
  /// Where `asked` came from.
  EditorSource source = EditorSource::kUnset;
  /// The name that will be run. Empty means nothing will be: either
  /// the operator has to be prompted, or this box has no editor.
  std::string chosen;
  /// Editors actually found on this box, in candidate order.
  std::vector<std::string> installed;
  /// True when a name was asked for and is not installed. The
  /// difference between "vim is not on this box" and "no editor is on
  /// this box" is the difference between a typo and an image problem.
  bool asked_missing = false;
  /// True when nothing named an editor and the operator must be asked.
  /// A first-use prompt is only correct here; prompting when `$EDITOR`
  /// is set would override a preference the operator already expressed.
  bool needs_prompt = false;
};

/// Resolve which editor to run.
///
/// Never silently substitutes: when the asked-for editor is missing,
/// `chosen` stays empty and `asked_missing` is set, because running a
/// different program from the one configured is how an operator ends
/// up in `vi` believing they are in `nano`. The caller decides whether
/// to refuse or to offer `installed`.
/// @param in What the preference file and environment say.
/// @param which Filesystem probe.
/// @returns The choice and everything needed to explain it.
auto ResolveEditor(const EditorInputs &in, const WhichFn &which)
    -> EditorChoice;

/// `EditorInputs` read from the environment and `path`.
/// @param path Preference file; empty means the default path.
/// @returns The inputs, with unreadable/absent sources left empty.
auto ReadEditorInputs(const std::string &path) -> EditorInputs;

/// Absolute path of the per-user preference file:
/// `$HOME/.einheit/editor.yaml`, beside `theme.yaml` and
/// `aliases.yaml`.
/// @returns The path, or empty when `$HOME` is unset.
auto EditorPreferencePath() -> std::string;

/// Read the stored editor name.
/// @param path Preference file path.
/// @returns The stored name, nullopt when the file has none.
auto LoadEditorPreference(const std::string &path)
    -> std::optional<std::string>;

/// Store `name` as this operator's editor.
///
/// Refuses a name nothing on the box answers to: storing one only
/// moves the failure to the next `edit`, where it arrives as an exit
/// code and reads as a program that ran and failed.
/// @param path Preference file path.
/// @param name Editor command name.
/// @param which Filesystem probe.
/// @returns void, or an EditorError.
auto SaveEditorPreference(const std::string &path, const std::string &name,
                          const WhichFn &which)
    -> std::expected<void, Error<EditorError>>;

/// The editors on this box, probed. Includes anything `in` names that
/// is actually installed, so an operator whose `$EDITOR` is `mcedit`
/// sees `mcedit` offered rather than being told to pick from a list
/// that never heard of it.
/// @param in What the preference file and environment say.
/// @param which Filesystem probe.
/// @returns Installed editor names, candidates first.
auto InstalledEditors(const EditorInputs &in, const WhichFn &which)
    -> std::vector<std::string>;

}  // namespace einheit::cli

#endif  // INCLUDE_EINHEIT_CLI_EDITOR_H_
