/// @file test_history_explorer.cc
/// @brief The explorer's model — everything the browser decides,
/// decided where a test can reach it.
// Copyright (c) 2026 Einheit Networks

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "einheit/cli/history.h"
#include "einheit/cli/history_explorer.h"

namespace einheit::cli::explorer {
namespace {

auto Entry(std::uint64_t seq, std::string cmd, HistoryMode mode,
           std::optional<std::uint64_t> commit = std::nullopt,
           CommitJoin join = CommitJoin::NotApplicable)
    -> HistoryEntry {
  HistoryEntry e;
  e.seq = seq;
  e.command = std::move(cmd);
  e.mode = mode;
  e.timestamp = "2026-08-16T09:12:33.481Z";
  e.commit_id = commit;
  e.join = join;
  return e;
}

auto SampleModel() -> ExplorerModel {
  ExplorerModel m;
  m.entries = {
      Entry(1, "show status", HistoryMode::Operational),
      Entry(2, "configure", HistoryMode::Operational),
      Entry(3, "set dns.primary 1.1.1.1", HistoryMode::Configure),
      Entry(4, "commit", HistoryMode::Configure, 4u,
            CommitJoin::Recorded),
      Entry(5, "show route", HistoryMode::Operational),
      Entry(6, "set dns.secondary 8.8.8.8", HistoryMode::Configure),
      Entry(7, "commit", HistoryMode::Configure, 9u,
            CommitJoin::Recorded),
  };
  // confd's own listing. The ids are deliberately NOT dense: a
  // consumer that computed `id - 1` would answer 8 for commit 9, and
  // 8 is not a commit this box has.
  m.commits = {
      CommitSummary{1, "karl", "t1"},
      CommitSummary{4, "karl", "t2"},
      CommitSummary{9, "karl", "t3"},
  };
  return m;
}

}  // namespace

TEST(Explorer, PredecessorComesFromTheDaemonsOrderNotArithmetic) {
  const auto m = SampleModel();
  const auto prev = PredecessorOf(m.commits, 9u);
  ASSERT_TRUE(prev.has_value());
  EXPECT_EQ(*prev, 4u) << "the commit before #9 is the one the "
                          "daemon listed before it, not #8";
  EXPECT_FALSE(PredecessorOf(m.commits, 1u).has_value())
      << "the first commit has nothing before it";
  EXPECT_FALSE(PredecessorOf(m.commits, 8u).has_value())
      << "a commit the daemon never listed has no predecessor";
}

TEST(Explorer, PredecessorHonoursWireOrderEvenWhenIdsDescend) {
  // The daemon owns the order. If it ever lists them in an order that
  // is not sorted by id, we follow it rather than re-sort — re-sorting
  // is precisely how a consumer substitutes its own ordering for the
  // owner's.
  const std::vector<CommitSummary> weird = {
      CommitSummary{9, "a", "t"},
      CommitSummary{4, "a", "t"},
      CommitSummary{7, "a", "t"},
  };
  const auto prev = PredecessorOf(weird, 7u);
  ASSERT_TRUE(prev.has_value());
  EXPECT_EQ(*prev, 4u);
}

TEST(Explorer, RollbackTargetIsThePointBeforeTheSelectedCommand) {
  auto m = SampleModel();
  SetFilter(m, Filter::CommitsOnly);
  // Two rows: the commits at seq 4 (#4) and seq 7 (#9).
  ASSERT_EQ(Visible(m).size(), 2u);
  MoveCursor(m, 1);
  const auto *sel = Selected(m);
  ASSERT_NE(sel, nullptr);
  ASSERT_TRUE(sel->commit_id.has_value());
  EXPECT_EQ(*sel->commit_id, 9u);
  const auto t = TargetForRollback(m);
  EXPECT_EQ(t.availability, RollbackAvailability::Available);
  ASSERT_TRUE(t.commit_id.has_value());
  EXPECT_EQ(*t.commit_id, 4u);
}

TEST(Explorer, TheFiveRollbackAnswersStayFiveSentences) {
  const RollbackAvailability all[] = {
      RollbackAvailability::Available, RollbackAvailability::NoCommit,
      RollbackAvailability::FirstCommit,
      RollbackAvailability::OrderUnknown,
      RollbackAvailability::CommitUnknown};
  for (const auto a : all) {
    EXPECT_FALSE(RollbackWord(a).empty());
    for (const auto b : all) {
      if (a == b) continue;
      EXPECT_NE(RollbackWord(a), RollbackWord(b));
    }
  }
}

TEST(Explorer, EachRollbackRefusalIsReachable) {
  // A state nothing can reach is a state nothing tests.
  {
    auto m = SampleModel();  // cursor on an operational row
    EXPECT_EQ(TargetForRollback(m).availability,
              RollbackAvailability::NoCommit);
  }
  {
    auto m = SampleModel();
    SetFilter(m, Filter::CommitsOnly);  // cursor on commit #4
    EXPECT_EQ(TargetForRollback(m).availability,
              RollbackAvailability::Available);
    m.commits = {CommitSummary{4, "karl", "t"}};
    EXPECT_EQ(TargetForRollback(m).availability,
              RollbackAvailability::FirstCommit);
    m.commits_unavailable = true;
    EXPECT_EQ(TargetForRollback(m).availability,
              RollbackAvailability::OrderUnknown);
    m.commits_unavailable = false;
    m.commits = {CommitSummary{11, "karl", "t"}};
    EXPECT_EQ(TargetForRollback(m).availability,
              RollbackAvailability::CommitUnknown);
  }
}

TEST(Explorer, ConfigureFilterShowsWhatWasChanged) {
  auto m = SampleModel();
  SetFilter(m, Filter::ConfigureOnly);
  const auto rows = Visible(m);
  ASSERT_EQ(rows.size(), 4u);
  for (const auto *r : rows) {
    EXPECT_EQ(r->mode, HistoryMode::Configure);
  }
}

TEST(Explorer, ChangingTheFilterKeepsTheCursorOnTheSameCommand) {
  // A filter change that silently moves the selection is how an
  // operator rolls back the wrong commit.
  auto m = SampleModel();
  SetFilter(m, Filter::ConfigureOnly);
  MoveCursor(m, 3);  // the `commit` at seq 7
  const auto *before = Selected(m);
  ASSERT_NE(before, nullptr);
  ASSERT_EQ(before->seq, 7u);
  SetFilter(m, Filter::All);
  const auto *after = Selected(m);
  ASSERT_NE(after, nullptr);
  EXPECT_EQ(after->seq, 7u);
}

TEST(Explorer, SearchNarrowsAndKeepsTheCursorWhenItCan) {
  auto m = SampleModel();
  SetSearch(m, "dns");
  const auto rows = Visible(m);
  ASSERT_EQ(rows.size(), 2u);
  EXPECT_EQ(rows[0]->seq, 3u);
  SetSearch(m, "DNS.SECONDARY");
  ASSERT_EQ(Visible(m).size(), 1u);
  SetSearch(m, "");
  EXPECT_EQ(Visible(m).size(), m.entries.size());
}

TEST(Explorer, TheCursorNeverLeavesTheVisibleRange) {
  auto m = SampleModel();
  MoveCursor(m, 500);
  EXPECT_LT(m.cursor, m.entries.size());
  MoveCursor(m, -500);
  EXPECT_EQ(m.cursor, 0u);
  SetSearch(m, "nothing-matches-this");
  EXPECT_EQ(Visible(m).size(), 0u);
  MoveCursor(m, 1);
  EXPECT_EQ(m.cursor, 0u);
  EXPECT_EQ(Selected(m), nullptr);
}

TEST(Explorer, AMarkedRunIsWhatReplaySends) {
  auto m = SampleModel();
  SetFilter(m, Filter::ConfigureOnly);
  // rows: seq 3, 4, 6, 7
  ToggleMark(m);      // anchor on seq 3
  MoveCursor(m, 2);   // to seq 6
  const auto sel = SelectionForReplay(m);
  ASSERT_EQ(sel.lines.size(), 3u);
  EXPECT_EQ(sel.lines.front(), "set dns.primary 1.1.1.1");
  EXPECT_EQ(sel.lines.back(), "set dns.secondary 8.8.8.8");
  EXPECT_EQ(sel.skipped_redacted, 0u);
}

TEST(Explorer, WithNoMarkReplayIsJustTheSelectedLine) {
  auto m = SampleModel();
  SetFilter(m, Filter::ConfigureOnly);
  const auto sel = SelectionForReplay(m);
  ASSERT_EQ(sel.lines.size(), 1u);
  EXPECT_EQ(sel.lines[0], "set dns.primary 1.1.1.1");
}

TEST(Explorer, ARedactedLineIsSkippedRatherThanReplayedAsAMarker) {
  // Replaying `<redacted>` would write the marker into the candidate
  // as if it were the password — the one way a redacted history can
  // still break a box.
  auto m = SampleModel();
  m.entries.push_back(
      Entry(8, "set admin.unlock_value <redacted>",
            HistoryMode::Configure));
  m.entries.back().redacted = true;
  SetFilter(m, Filter::ConfigureOnly);
  ToggleMark(m);
  MoveCursor(m, 10);
  const auto sel = SelectionForReplay(m);
  EXPECT_EQ(sel.skipped_redacted, 1u);
  for (const auto &l : sel.lines) {
    EXPECT_EQ(l.find("<redacted>"), std::string::npos);
  }
}

TEST(Explorer, ReplayRefusesWhenEverySelectedLineWasRedacted) {
  ExplorerModel m;
  auto e = Entry(1, "set admin.unlock_value <redacted>",
                 HistoryMode::Configure);
  e.redacted = true;
  m.entries = {e};
  Backend b;
  bool called = false;
  b.replay = [&](const std::vector<std::string> &) {
    called = true;
    return "should not happen";
  };
  DoReplay(m, b);
  EXPECT_FALSE(called);
  EXPECT_NE(m.status.find("redacted"), std::string::npos);
}

TEST(Explorer, DiffAsksTheDaemonForTheSelectedCommit) {
  auto m = SampleModel();
  SetFilter(m, Filter::CommitsOnly);
  MoveCursor(m, 1);  // commit #9
  Backend b;
  std::uint64_t asked = 0;
  b.diff = [&](std::uint64_t id) {
    asked = id;
    return "+dns.secondary=8.8.8.8\n";
  };
  ShowDiff(m, b);
  EXPECT_EQ(asked, 9u);
  EXPECT_NE(m.detail.find("dns.secondary"), std::string::npos);
}

TEST(Explorer, DiffOnANonCommitSaysSoInsteadOfAskingTheDaemon) {
  auto m = SampleModel();  // cursor on `show status`
  Backend b;
  bool asked = false;
  b.diff = [&](std::uint64_t) {
    asked = true;
    return std::string();
  };
  ShowDiff(m, b);
  EXPECT_FALSE(asked);
  EXPECT_NE(m.detail.find("show status"), std::string::npos);
}

TEST(Explorer, RollbackIsRefusedRatherThanGuessedWhenOrderIsUnknown) {
  auto m = SampleModel();
  SetFilter(m, Filter::CommitsOnly);
  MoveCursor(m, 1);
  m.commits_unavailable = true;
  m.commits.clear();
  Backend b;
  bool called = false;
  b.rollback_to = [&](std::uint64_t) {
    called = true;
    return "rolled back";
  };
  DoRollback(m, b);
  EXPECT_FALSE(called) << "a rollback target the daemon did not "
                          "supply must not be invented";
  EXPECT_NE(m.status.find("commit order"), std::string::npos);
}

TEST(Explorer, RowsKeepTheCommitStatesApartOnScreen) {
  // The renderer half of the four-states argument: a model that keeps
  // them apart and a row that draws them all blank is still blank.
  ExplorerModel m;
  m.entries = {
      Entry(1, "commit", HistoryMode::Configure, 4u,
            CommitJoin::Recorded),
      Entry(2, "commit", HistoryMode::Configure, std::nullopt,
            CommitJoin::NoCommitProduced),
      Entry(3, "commit", HistoryMode::Configure, std::nullopt,
            CommitJoin::DaemonGaveNone),
      Entry(4, "show status", HistoryMode::Operational),
  };
  const auto rows = BuildRows(m);
  ASSERT_EQ(rows.size(), 4u);
  for (std::size_t i = 0; i < rows.size(); ++i) {
    EXPECT_FALSE(rows[i].commit.empty());
    for (std::size_t j = i + 1; j < rows.size(); ++j) {
      EXPECT_NE(rows[i].commit, rows[j].commit)
          << "rows " << i << " and " << j << " read the same";
    }
  }
  EXPECT_EQ(rows[0].commit, "#4");
}

TEST(Explorer, MarkedRowsAreMarkedInTheRows) {
  auto m = SampleModel();
  ToggleMark(m);
  MoveCursor(m, 2);
  const auto rows = BuildRows(m);
  EXPECT_TRUE(rows[0].marked);
  EXPECT_TRUE(rows[2].marked);
  EXPECT_FALSE(rows[3].marked);
  ToggleMark(m);
  EXPECT_FALSE(BuildRows(m)[0].marked);
}

}  // namespace einheit::cli::explorer
