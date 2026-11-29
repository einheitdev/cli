/// @file test_editor.cc
/// @brief Editor preference: resolution, probing, persistence.
///
/// The probe is injected in every case here, because a test that
/// depends on what is installed on the machine running it cannot
/// distinguish "nano is chosen because it is the right answer" from
/// "nano is chosen because this workstation has nano". The one case
/// that uses the real filesystem probes a path it created itself.
// Copyright (c) 2026 Einheit Networks

#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "einheit/cli/editor.h"

namespace einheit::cli {
namespace {

namespace fs = std::filesystem;

// A probe that knows about exactly the editors it was told about.
auto Have(std::set<std::string> present) -> WhichFn {
  return [present = std::move(present)](const std::string &name) {
    const auto sp = name.find(' ');
    const auto cmd = sp == std::string::npos ? name : name.substr(0, sp);
    return present.count(cmd) ? "/usr/bin/" + cmd : std::string();
  };
}

struct TempDir {
  fs::path path;
  explicit TempDir(const std::string &name)
      : path(fs::temp_directory_path() /
             ("einheit_editor_test_" + name + "_" +
              std::to_string(::getpid()))) {
    fs::remove_all(path);
    fs::create_directories(path);
  }
  ~TempDir() {
    fs::remove_all(path);
  }
  auto file(const std::string &n) const -> std::string {
    return (path / n).string();
  }
};

TEST(Editor, StoredPreferenceWinsOverTheEnvironment) {
  EditorInputs in;
  in.stored = "nano";
  in.visual = "vim";
  in.environment = "emacs";
  const auto c = ResolveEditor(in, Have({"nano", "vim", "emacs"}));
  EXPECT_EQ(c.chosen, "nano");
  EXPECT_EQ(c.source, EditorSource::kStored);
  EXPECT_FALSE(c.needs_prompt);
}

TEST(Editor, VisualBeatsEditorWhenNothingIsStored) {
  EditorInputs in;
  in.visual = "vim";
  in.environment = "emacs";
  const auto c = ResolveEditor(in, Have({"vim", "emacs"}));
  EXPECT_EQ(c.chosen, "vim");
  EXPECT_EQ(c.source, EditorSource::kVisual);
}

TEST(Editor, EditorIsUsedWhenItIsTheOnlyThingSet) {
  EditorInputs in;
  in.environment = "emacs";
  const auto c = ResolveEditor(in, Have({"nano", "emacs"}));
  EXPECT_EQ(c.chosen, "emacs");
  EXPECT_EQ(c.source, EditorSource::kEnvironment);
  EXPECT_FALSE(c.needs_prompt);
}

TEST(Editor, NothingSetIsTheOnlyCaseThatPrompts) {
  // Prompting when $EDITOR is set would override a preference the
  // operator already expressed, every single session.
  const auto c = ResolveEditor({}, Have({"nano", "vi"}));
  EXPECT_TRUE(c.needs_prompt);
  EXPECT_TRUE(c.chosen.empty());
  EXPECT_EQ(c.source, EditorSource::kUnset);
}

TEST(Editor, AMissingEditorIsNotSilentlySubstituted) {
  // The rehearsal's defect, from the other side: running nano when the
  // operator configured vim is how somebody ends up in an editor they
  // did not ask for and cannot leave.
  EditorInputs in;
  in.stored = "vim";
  const auto c = ResolveEditor(in, Have({"nano", "vi"}));
  EXPECT_TRUE(c.chosen.empty());
  EXPECT_TRUE(c.asked_missing);
  EXPECT_EQ(c.asked, "vim");
  // And it can say what IS there, so the refusal is also the menu.
  EXPECT_NE(std::find(c.installed.begin(), c.installed.end(), "nano"),
            c.installed.end());
}

TEST(Editor, AMissingEditorAndAnEmptyBoxAreDifferentFindings) {
  EditorInputs in;
  in.stored = "vim";
  const auto typo = ResolveEditor(in, Have({"nano"}));
  const auto bare = ResolveEditor(in, Have({}));
  EXPECT_TRUE(typo.asked_missing);
  EXPECT_TRUE(bare.asked_missing);
  // "you named something that is not here, but here is what is" is a
  // typo; "nothing at all is here" is an image problem.
  EXPECT_FALSE(typo.installed.empty());
  EXPECT_TRUE(bare.installed.empty());
}

TEST(Editor, TheOfferedListIsProbedNotHardcoded) {
  // A BusyBox image: `vi` only. The list an operator is shown must be
  // that, not the shipped candidate set.
  const auto busybox = ResolveEditor({}, Have({"vi"}));
  EXPECT_EQ(busybox.installed, std::vector<std::string>{"vi"});
  const auto debian = ResolveEditor({}, Have({"nano", "vi"}));
  EXPECT_EQ(debian.installed, (std::vector<std::string>{"nano", "vi"}));
  // The two boxes must not be told the same thing.
  EXPECT_NE(busybox.installed, debian.installed);
}

TEST(Editor, AnEditorNoCandidateListKnowsIsStillOffered) {
  // The point of probing: a box carrying something this list never
  // heard of must not be told it has no editor.
  EditorInputs in;
  in.environment = "kakoune";
  const auto c = ResolveEditor(in, Have({"kakoune"}));
  EXPECT_EQ(c.chosen, "kakoune");
  EXPECT_NE(std::find(c.installed.begin(), c.installed.end(), "kakoune"),
            c.installed.end());
}

TEST(Editor, AnEditorWithArgumentsIsProbedByItsCommandWord) {
  // `EDITOR="nano -w"` is ordinary. Probing the whole string finds no
  // file and reports a present editor as absent.
  EditorInputs in;
  in.environment = "nano -w";
  const auto c = ResolveEditor(in, Have({"nano"}));
  EXPECT_EQ(c.chosen, "nano");
  EXPECT_FALSE(c.asked_missing);
}

TEST(Editor, ThePreferenceRoundTripsThroughTheFile) {
  TempDir d("roundtrip");
  const auto path = d.file("editor.yaml");
  EXPECT_FALSE(LoadEditorPreference(path).has_value());
  ASSERT_TRUE(
      SaveEditorPreference(path, "nano", Have({"nano"})).has_value());
  auto got = LoadEditorPreference(path);
  ASSERT_TRUE(got.has_value());
  EXPECT_EQ(*got, "nano");
}

TEST(Editor, StoringAnEditorThatIsNotThereIsRefused) {
  // Storing it only moves the failure to the next `edit`, where it
  // arrives as exit code 127 and reads as a program that ran and
  // failed rather than one that is not installed.
  TempDir d("refuse");
  const auto path = d.file("editor.yaml");
  auto r = SaveEditorPreference(path, "vim", Have({"nano"}));
  ASSERT_FALSE(r.has_value());
  EXPECT_EQ(r.error().code, EditorError::NotInstalled);
  EXPECT_NE(r.error().message.find("vim"), std::string::npos);
  EXPECT_FALSE(fs::exists(path));
}

TEST(Editor, AMalformedPreferenceFileDoesNotStopTheOperatorEditing) {
  TempDir d("malformed");
  const auto path = d.file("editor.yaml");
  {
    std::ofstream f(path);
    f << "editor: [this is not a scalar\n";
  }
  EXPECT_FALSE(LoadEditorPreference(path).has_value());
}

TEST(Editor, WhichBinaryAnswersAboutTheRealFilesystem) {
  // One case that does not inject the probe, so the probe itself is
  // tested rather than only the logic above it.
  TempDir d("which");
  const auto exe = d.file("fake-editor");
  {
    std::ofstream f(exe);
    f << "#!/bin/sh\n";
  }
  fs::permissions(exe, fs::perms::owner_all);
  const std::string saved = std::getenv("PATH") ? std::getenv("PATH") : "";
  ::setenv("PATH", d.path.string().c_str(), 1);
  EXPECT_EQ(WhichBinary("fake-editor"), exe);
  EXPECT_TRUE(WhichBinary("definitely-not-an-editor-9f3a").empty());
  ::setenv("PATH", saved.c_str(), 1);
}

}  // namespace
}  // namespace einheit::cli
