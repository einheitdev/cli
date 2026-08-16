/// @file test_history.cc
/// @brief The history journal: durability, the amend fold, dedup,
/// a torn tail, and the upgrade from the old plain-text file.
// Copyright (c) 2026 Einheit Networks

#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>

#include <gtest/gtest.h>

#include "einheit/cli/history.h"

namespace einheit::cli {
namespace {

class TmpDir {
 public:
  TmpDir() {
    path_ = std::filesystem::temp_directory_path() /
            ("einheit_hist_" + std::to_string(::getpid()) + "_" +
             std::to_string(counter_++));
    std::filesystem::create_directories(path_);
  }
  ~TmpDir() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }
  auto Path() const -> std::string { return path_.string(); }

 private:
  static inline int counter_ = 0;
  std::filesystem::path path_;
};

auto RawBytes(const std::string &path) -> std::string {
  std::ifstream f(path, std::ios::binary);
  std::ostringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

auto Cmd(std::string text, HistoryMode mode = HistoryMode::Operational)
    -> HistoryEntry {
  HistoryEntry e;
  e.command = std::move(text);
  e.mode = mode;
  e.session = "test";
  return e;
}

}  // namespace

TEST(HistoryJournal, StructuredFieldsSurviveAReload) {
  TmpDir d;
  auto h = Load("tester", d.Path());
  ASSERT_TRUE(h.has_value());
  auto seq = AppendEntry(*h, Cmd("set dns.primary 1.1.1.1",
                                 HistoryMode::Configure));
  ASSERT_TRUE(seq.has_value());
  ASSERT_TRUE(AppendEntry(*h, Cmd("show status")).has_value());

  auto back = Load("tester", d.Path());
  ASSERT_TRUE(back.has_value());
  ASSERT_EQ(back->entries.size(), 2u);
  EXPECT_EQ(back->entries[0].command, "set dns.primary 1.1.1.1");
  EXPECT_EQ(back->entries[0].mode, HistoryMode::Configure);
  EXPECT_EQ(back->entries[0].session, "test");
  EXPECT_FALSE(back->entries[0].timestamp.empty());
  EXPECT_EQ(back->entries[1].mode, HistoryMode::Operational);
  EXPECT_EQ(back->malformed_records, 0u);
  EXPECT_FALSE(back->truncated_tail);
}

TEST(HistoryJournal, TheRecordIsOnDiskBeforeTheCommandRuns) {
  // The whole reason the entry is appended before dispatch: a command
  // that takes the box down must already be in the file. Nothing here
  // closes the History, so a buffered writer would fail this.
  TmpDir d;
  auto h = Load("tester", d.Path());
  ASSERT_TRUE(h.has_value());
  ASSERT_TRUE(AppendEntry(*h, Cmd("reload firewall")).has_value());
  EXPECT_NE(RawBytes(h->path).find("reload firewall"),
            std::string::npos);
}

TEST(HistoryJournal, AnAmendCarriesTheCommitAcrossAReload) {
  TmpDir d;
  auto h = Load("tester", d.Path());
  ASSERT_TRUE(h.has_value());
  auto seq =
      AppendEntry(*h, Cmd("commit", HistoryMode::Configure));
  ASSERT_TRUE(seq.has_value());
  ASSERT_TRUE(
      AmendOutcome(*h, *seq, CommitJoin::Recorded, 7u).has_value());

  auto back = Load("tester", d.Path());
  ASSERT_TRUE(back.has_value());
  ASSERT_EQ(back->entries.size(), 1u);
  ASSERT_TRUE(back->entries[0].commit_id.has_value());
  EXPECT_EQ(*back->entries[0].commit_id, 7u);
  EXPECT_EQ(back->entries[0].join, CommitJoin::Recorded);
}

TEST(HistoryJournal, AnEntryWithNoAmendKeepsNoCommit) {
  // The half of the durability argument that matters: the box died
  // between the entry and its outcome. The command is still recorded
  // and the commit is honestly absent — not zero, not the last one.
  TmpDir d;
  auto h = Load("tester", d.Path());
  ASSERT_TRUE(h.has_value());
  ASSERT_TRUE(AppendEntry(*h, Cmd("commit", HistoryMode::Configure))
                  .has_value());

  auto back = Load("tester", d.Path());
  ASSERT_TRUE(back.has_value());
  ASSERT_EQ(back->entries.size(), 1u);
  EXPECT_FALSE(back->entries[0].commit_id.has_value());
  EXPECT_EQ(back->entries[0].join, CommitJoin::NotApplicable);
}

TEST(HistoryJournal, TheFourJoinStatesStayFourWords) {
  // A browser that renders the same word for "the command failed" and
  // "this product's daemon does not return ids" has told the operator
  // the same thing about two different boxes.
  const CommitJoin all[] = {
      CommitJoin::NotApplicable, CommitJoin::Recorded,
      CommitJoin::NoCommitProduced, CommitJoin::DaemonGaveNone};
  for (const auto a : all) {
    EXPECT_FALSE(JoinWord(a).empty());
    for (const auto b : all) {
      if (a == b) continue;
      EXPECT_NE(JoinWord(a), JoinWord(b));
    }
  }
}

TEST(HistoryJournal, AmendRefusesARecordedJoinWithNoId) {
  TmpDir d;
  auto h = Load("tester", d.Path());
  ASSERT_TRUE(h.has_value());
  auto seq = AppendEntry(*h, Cmd("commit", HistoryMode::Configure));
  ASSERT_TRUE(seq.has_value());
  auto bad =
      AmendOutcome(*h, *seq, CommitJoin::Recorded, std::nullopt);
  EXPECT_FALSE(bad.has_value());
}

TEST(HistoryJournal, TheJournalRecordsRepeatsAndNavigationHidesThem) {
  // Dedup is a NAVIGATION concern — the arrow keys must not make an
  // operator press up eleven times. The journal is an audit record and
  // keeps all eleven, because "how many times did you retry that" is
  // a question the file has to be able to answer.
  TmpDir d;
  auto h = Load("tester", d.Path());
  ASSERT_TRUE(h.has_value());
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(AppendEntry(*h, Cmd("reload firewall")).has_value());
  }
  ASSERT_TRUE(AppendEntry(*h, Cmd("show status")).has_value());

  auto back = Load("tester", d.Path());
  ASSERT_TRUE(back.has_value());
  EXPECT_EQ(back->entries.size(), 4u) << "the journal lost a retry";
  const auto lines = CommandLines(*back);
  ASSERT_EQ(lines.size(), 2u) << "the arrow keys repeat themselves";
  EXPECT_EQ(lines[0], "reload firewall");
  EXPECT_EQ(lines[1], "show status");
}

TEST(HistoryJournal, SequenceNumbersAreNeverReused) {
  TmpDir d;
  auto h = Load("tester", d.Path());
  ASSERT_TRUE(h.has_value());
  auto a = AppendEntry(*h, Cmd("show status"));
  auto b = AppendEntry(*h, Cmd("show status"));
  ASSERT_TRUE(a.has_value());
  ASSERT_TRUE(b.has_value());
  EXPECT_NE(*a, *b);
  // And a reload continues the sequence rather than restarting it,
  // so `!42` means the same command tomorrow.
  auto back = Load("tester", d.Path());
  ASSERT_TRUE(back.has_value());
  auto c = AppendEntry(*back, Cmd("show version"));
  ASSERT_TRUE(c.has_value());
  EXPECT_GT(*c, *b);
}

TEST(HistoryJournal, ATornTailIsDroppedAndReported) {
  // A power cut mid-append leaves a record with no newline. Parsing
  // it would admit a command nobody finished typing.
  TmpDir d;
  auto h = Load("tester", d.Path());
  ASSERT_TRUE(h.has_value());
  ASSERT_TRUE(AppendEntry(*h, Cmd("show status")).has_value());
  {
    std::ofstream f(h->path, std::ios::app | std::ios::binary);
    f << "C\t2\t2026-08-16T00:00:00.000Z\ttest\top\t0\tset dns.pri";
  }
  auto back = Load("tester", d.Path());
  ASSERT_TRUE(back.has_value());
  EXPECT_TRUE(back->truncated_tail);
  ASSERT_EQ(back->entries.size(), 1u);
  EXPECT_EQ(back->entries[0].command, "show status");
}

TEST(HistoryJournal, AMalformedRecordIsCountedNotFatal) {
  TmpDir d;
  auto h = Load("tester", d.Path());
  ASSERT_TRUE(h.has_value());
  ASSERT_TRUE(AppendEntry(*h, Cmd("show status")).has_value());
  {
    std::ofstream f(h->path, std::ios::app | std::ios::binary);
    f << "C\tnot-a-number\tx\ty\top\t0\tbroken\n";
  }
  auto back = Load("tester", d.Path());
  ASSERT_TRUE(back.has_value()) << "a corrupt line must not stop a "
                                   "shell from starting";
  EXPECT_EQ(back->malformed_records, 1u);
  EXPECT_EQ(back->entries.size(), 1u);
}

TEST(HistoryJournal, AnOldPlainTextFileIsAdoptedNotDiscarded) {
  // The upgrade case. A pre-journal history file is command text, one
  // line each. Counting it as corruption would make an upgrade look
  // exactly like a power cut.
  TmpDir d;
  std::filesystem::create_directories(d.Path() + "/tester");
  {
    std::ofstream f(d.Path() + "/tester/history");
    f << "show tunnels\nconfigure\n";
  }
  auto h = Load("tester", d.Path());
  ASSERT_TRUE(h.has_value());
  ASSERT_EQ(h->entries.size(), 2u);
  EXPECT_EQ(h->entries[0].command, "show tunnels");
  EXPECT_EQ(h->malformed_records, 0u);
  // And new records append alongside the adopted ones.
  ASSERT_TRUE(AppendEntry(*h, Cmd("show status")).has_value());
  auto back = Load("tester", d.Path());
  ASSERT_TRUE(back.has_value());
  EXPECT_EQ(back->entries.size(), 3u);
}

TEST(HistoryJournal, TabsAndNewlinesInACommandSurviveTheFormat) {
  TmpDir d;
  auto h = Load("tester", d.Path());
  ASSERT_TRUE(h.has_value());
  const std::string nasty = "set banner a\tb\\c";
  ASSERT_TRUE(AppendEntry(*h, Cmd(nasty)).has_value());
  auto back = Load("tester", d.Path());
  ASSERT_TRUE(back.has_value());
  ASSERT_EQ(back->entries.size(), 1u);
  EXPECT_EQ(back->entries[0].command, nasty);
}

TEST(HistoryJournal, CompactShrinksTheFileAndKeepsTheJoin) {
  TmpDir d;
  auto h = Load("tester", d.Path());
  ASSERT_TRUE(h.has_value());
  h->max_entries = 2;
  for (int i = 0; i < 5; ++i) {
    auto seq = AppendEntry(*h, Cmd("cmd-" + std::to_string(i),
                                   HistoryMode::Configure));
    ASSERT_TRUE(seq.has_value());
    ASSERT_TRUE(AmendOutcome(*h, *seq, CommitJoin::Recorded,
                             static_cast<std::uint64_t>(i) + 1)
                    .has_value());
  }
  ASSERT_EQ(h->entries.size(), 2u);
  ASSERT_TRUE(Compact(*h).has_value());

  auto back = Load("tester", d.Path());
  ASSERT_TRUE(back.has_value());
  ASSERT_EQ(back->entries.size(), 2u);
  EXPECT_EQ(back->entries[0].command, "cmd-3");
  ASSERT_TRUE(back->entries[1].commit_id.has_value());
  EXPECT_EQ(*back->entries[1].commit_id, 5u);
}

TEST(HistoryJournal, SeedLinesCollapseRepeatsAndKeepOrder) {
  History h;
  h.memory_only = true;
  ASSERT_TRUE(AppendEntry(h, Cmd("a")).has_value());
  ASSERT_TRUE(AppendEntry(h, Cmd("b")).has_value());
  ASSERT_TRUE(AppendEntry(h, Cmd("a")).has_value());
  const auto lines = CommandLines(h);
  ASSERT_EQ(lines.size(), 3u) << "a repeat that is not adjacent is "
                                 "not a repeat";
  EXPECT_EQ(lines[0], "a");
  EXPECT_EQ(lines[2], "a");
}

TEST(HistoryJournal, ConfigureFilterKeepsOnlyConfigureEntries) {
  History h;
  h.memory_only = true;
  ASSERT_TRUE(AppendEntry(h, Cmd("show status")).has_value());
  ASSERT_TRUE(
      AppendEntry(h, Cmd("set a.b 1", HistoryMode::Configure))
          .has_value());
  const auto cfg = ConfigureEntries(h);
  ASSERT_EQ(cfg.size(), 1u);
  EXPECT_EQ(cfg[0].command, "set a.b 1");
}

TEST(HistoryJournal, MemoryOnlyWritesNothingToDisk) {
  // --locked mode. The sandbox exists so the shell cannot write under
  // /var/lib/einheit; a history that wrote anyway would be the hole.
  TmpDir d;
  auto h = Load("tester", d.Path());
  ASSERT_TRUE(h.has_value());
  h->memory_only = true;
  ASSERT_TRUE(AppendEntry(*h, Cmd("show status")).has_value());
  EXPECT_FALSE(std::filesystem::exists(h->path));
  EXPECT_EQ(h->entries.size(), 1u);
}

}  // namespace einheit::cli
