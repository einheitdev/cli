/// @file history_explorer.cc
/// @brief History browser: pure model, then a thin FTXUI drawing of it.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/history_explorer.h"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <format>
#include <string>
#include <vector>

#include <ftxui/component/component.hpp>
#include <ftxui/component/component_base.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>

#include "einheit/cli/render/no_cursor_query.h"

namespace einheit::cli::explorer {
namespace {

auto Lower(const std::string &s) -> std::string {
  std::string out = s;
  std::transform(out.begin(), out.end(), out.begin(),
                 [](unsigned char c) {
                   return static_cast<char>(std::tolower(c));
                 });
  return out;
}

auto Matches(const ExplorerModel &m, const HistoryEntry &e) -> bool {
  switch (m.filter) {
    case Filter::ConfigureOnly:
      if (e.mode != HistoryMode::Configure) return false;
      break;
    case Filter::CommitsOnly:
      if (!e.commit_id.has_value()) return false;
      break;
    case Filter::All:
      break;
  }
  if (m.search.empty()) return true;
  return Lower(e.command).find(Lower(m.search)) != std::string::npos;
}

// Index into `entries` of the row the cursor is on, or npos.
auto CursorEntryIndex(const ExplorerModel &m) -> std::size_t {
  std::size_t seen = 0;
  for (std::size_t i = 0; i < m.entries.size(); ++i) {
    if (!Matches(m, m.entries[i])) continue;
    if (seen == m.cursor) return i;
    ++seen;
  }
  return std::string::npos;
}

auto VisibleCount(const ExplorerModel &m) -> std::size_t {
  std::size_t n = 0;
  for (const auto &e : m.entries) {
    if (Matches(m, e)) ++n;
  }
  return n;
}

auto ClampCursor(ExplorerModel &m) -> void {
  const auto n = VisibleCount(m);
  if (n == 0) {
    m.cursor = 0;
    return;
  }
  if (m.cursor >= n) m.cursor = n - 1;
}

// Row position of the entry at `entry_index`, or npos when it is not
// visible under the current filter.
auto RowOfEntry(const ExplorerModel &m, std::size_t entry_index)
    -> std::size_t {
  std::size_t seen = 0;
  for (std::size_t i = 0; i < m.entries.size(); ++i) {
    if (!Matches(m, m.entries[i])) continue;
    if (i == entry_index) return seen;
    ++seen;
  }
  return std::string::npos;
}

auto Trim(const std::string &ts) -> std::string {
  // "2026-08-16T09:12:33.481Z" -> "08-16 09:12:33". A full RFC 3339
  // stamp costs a quarter of the width and answers nothing the
  // operator asked.
  if (ts.size() < 19) return ts;
  return ts.substr(5, 5) + " " + ts.substr(11, 8);
}

auto CommitCell(const HistoryEntry &e) -> std::string {
  if (e.commit_id) return std::format("#{}", *e.commit_id);
  switch (e.join) {
    case CommitJoin::NoCommitProduced: return "no commit";
    case CommitJoin::DaemonGaveNone: return "id not given";
    case CommitJoin::Recorded: return "id lost";
    case CommitJoin::NotApplicable: break;
  }
  return "-";
}

}  // namespace

auto Visible(const ExplorerModel &m)
    -> std::vector<const HistoryEntry *> {
  std::vector<const HistoryEntry *> out;
  for (const auto &e : m.entries) {
    if (Matches(m, e)) out.push_back(&e);
  }
  return out;
}

auto Selected(const ExplorerModel &m) -> const HistoryEntry * {
  const auto i = CursorEntryIndex(m);
  if (i == std::string::npos) return nullptr;
  return &m.entries[i];
}

auto MoveCursor(ExplorerModel &m, int delta) -> void {
  const auto n = VisibleCount(m);
  if (n == 0) {
    m.cursor = 0;
    return;
  }
  const auto cur = static_cast<long long>(m.cursor) + delta;
  if (cur < 0) {
    m.cursor = 0;
  } else if (static_cast<std::size_t>(cur) >= n) {
    m.cursor = n - 1;
  } else {
    m.cursor = static_cast<std::size_t>(cur);
  }
}

auto SetFilter(ExplorerModel &m, Filter f) -> void {
  const auto keep = CursorEntryIndex(m);
  m.filter = f;
  if (keep != std::string::npos) {
    const auto row = RowOfEntry(m, keep);
    if (row != std::string::npos) {
      m.cursor = row;
      m.mark_anchor.reset();
      return;
    }
  }
  m.cursor = 0;
  // A run marked under one filter does not mean the same run under
  // another, so the mark goes with the filter rather than quietly
  // selecting different commands than the operator marked.
  m.mark_anchor.reset();
  ClampCursor(m);
}

auto SetSearch(ExplorerModel &m, std::string needle) -> void {
  const auto keep = CursorEntryIndex(m);
  m.search = std::move(needle);
  if (keep != std::string::npos) {
    const auto row = RowOfEntry(m, keep);
    if (row != std::string::npos) {
      m.cursor = row;
      return;
    }
  }
  m.cursor = 0;
  m.mark_anchor.reset();
  ClampCursor(m);
}

auto PredecessorOf(const std::vector<CommitSummary> &commits,
                   std::uint64_t id) -> std::optional<std::uint64_t> {
  for (std::size_t i = 0; i < commits.size(); ++i) {
    if (commits[i].id != id) continue;
    if (i == 0) return std::nullopt;
    return commits[i - 1].id;
  }
  return std::nullopt;
}

auto TargetForRollback(const ExplorerModel &m) -> RollbackTarget {
  RollbackTarget t;
  const auto *e = Selected(m);
  if (e == nullptr || !e->commit_id) {
    t.availability = RollbackAvailability::NoCommit;
    return t;
  }
  if (m.commits_unavailable) {
    t.availability = RollbackAvailability::OrderUnknown;
    return t;
  }
  const bool known =
      std::any_of(m.commits.begin(), m.commits.end(),
                  [&](const CommitSummary &c) {
                    return c.id == *e->commit_id;
                  });
  if (!known) {
    t.availability = RollbackAvailability::CommitUnknown;
    return t;
  }
  const auto prev = PredecessorOf(m.commits, *e->commit_id);
  if (!prev) {
    t.availability = RollbackAvailability::FirstCommit;
    return t;
  }
  t.availability = RollbackAvailability::Available;
  t.commit_id = prev;
  return t;
}

auto RollbackWord(RollbackAvailability a) -> std::string {
  switch (a) {
    case RollbackAvailability::Available:
      return "a commit precedes this one";
    case RollbackAvailability::NoCommit:
      return "this command produced no commit — there is no "
             "\"before\" to go back to";
    case RollbackAvailability::FirstCommit:
      return "this is the first commit this box recorded — nothing "
             "precedes it";
    case RollbackAvailability::OrderUnknown:
      return "the daemon could not be asked for its commit order, so "
             "the preceding commit is unknown";
    case RollbackAvailability::CommitUnknown:
      return "the daemon's history does not contain this commit — "
             "the state directory has been reset since";
  }
  return "unknown";
}

auto ToggleMark(ExplorerModel &m) -> void {
  if (m.mark_anchor && *m.mark_anchor == m.cursor) {
    m.mark_anchor.reset();
    return;
  }
  if (m.mark_anchor) {
    m.mark_anchor.reset();
    return;
  }
  m.mark_anchor = m.cursor;
}

auto SelectionForReplay(const ExplorerModel &m) -> ReplaySelection {
  ReplaySelection sel;
  const auto rows = Visible(m);
  if (rows.empty()) return sel;
  std::size_t lo = m.cursor;
  std::size_t hi = m.cursor;
  if (m.mark_anchor) {
    lo = std::min(*m.mark_anchor, m.cursor);
    hi = std::max(*m.mark_anchor, m.cursor);
  }
  hi = std::min(hi, rows.size() - 1);
  for (std::size_t i = lo; i <= hi && i < rows.size(); ++i) {
    if (rows[i]->redacted) {
      sel.skipped_redacted += 1;
      continue;
    }
    sel.lines.push_back(rows[i]->command);
  }
  return sel;
}

auto ShowDiff(ExplorerModel &m, const Backend &b) -> void {
  const auto *e = Selected(m);
  if (e == nullptr) {
    m.detail = "nothing selected";
    return;
  }
  if (!e->commit_id) {
    m.detail = std::format(
        "no commit diff for this entry:\n  {}\n\n{}", e->command,
        JoinWord(e->join) == "n/a"
            ? "this command cannot produce a commit"
            : RollbackWord(RollbackAvailability::NoCommit));
    return;
  }
  if (!b.diff) {
    m.detail = "no daemon connection — cannot fetch the diff";
    return;
  }
  m.detail = b.diff(*e->commit_id);
  if (m.detail.empty()) {
    m.detail = std::format(
        "the daemon returned nothing for commit {}", *e->commit_id);
  }
}

auto DoRollback(ExplorerModel &m, const Backend &b) -> void {
  const auto t = TargetForRollback(m);
  if (t.availability != RollbackAvailability::Available ||
      !t.commit_id) {
    m.status = std::format("rollback refused: {}",
                           RollbackWord(t.availability));
    return;
  }
  if (!b.rollback_to) {
    m.status = "rollback refused: no daemon connection";
    return;
  }
  m.status = b.rollback_to(*t.commit_id);
}

auto DoReplay(ExplorerModel &m, const Backend &b) -> void {
  const auto sel = SelectionForReplay(m);
  if (sel.lines.empty()) {
    m.status = sel.skipped_redacted > 0
                   ? std::format("nothing to replay — all {} selected "
                                 "lines hold a redacted argument",
                                 sel.skipped_redacted)
                   : std::string("nothing selected to replay");
    return;
  }
  if (!b.replay) {
    m.status = "replay refused: no daemon connection";
    return;
  }
  m.status = b.replay(sel.lines);
  if (sel.skipped_redacted > 0) {
    m.status += std::format(
        " ({} line(s) skipped: a redacted argument cannot be "
        "replayed — the marker is not the value)",
        sel.skipped_redacted);
  }
}

auto BuildRows(const ExplorerModel &m) -> std::vector<Row> {
  std::vector<Row> out;
  const auto rows = Visible(m);
  std::size_t lo = m.cursor;
  std::size_t hi = m.cursor;
  if (m.mark_anchor) {
    lo = std::min(*m.mark_anchor, m.cursor);
    hi = std::max(*m.mark_anchor, m.cursor);
  }
  for (std::size_t i = 0; i < rows.size(); ++i) {
    Row r;
    r.seq = std::to_string(rows[i]->seq);
    r.when = Trim(rows[i]->timestamp);
    r.mode = ModeWord(rows[i]->mode);
    r.commit = CommitCell(*rows[i]);
    r.command = rows[i]->command;
    r.marked = m.mark_anchor.has_value() && i >= lo && i <= hi;
    out.push_back(std::move(r));
  }
  return out;
}

auto RunExplorer(ExplorerModel &m, const Backend &b) -> void {
  // Named individually rather than with a using-directive: the
  // vocabulary this function borrows from FTXUI is worth being able
  // to read off the top of it.
  using ftxui::bold;
  using ftxui::CatchEvent;
  using ftxui::dim;
  using ftxui::Element;
  using ftxui::Elements;
  using ftxui::Event;
  using ftxui::flex;
  using ftxui::hbox;
  using ftxui::HEIGHT;
  using ftxui::inverted;
  using ftxui::LESS_THAN;
  using ftxui::Renderer;
  using ftxui::ScreenInteractive;
  using ftxui::separator;
  using ftxui::size;
  using ftxui::text;
  using ftxui::vbox;
  auto screen = ScreenInteractive::Fullscreen();
  bool searching = false;

  auto view = Renderer([&] {
    const auto rows = BuildRows(m);
    Elements lines;
    // Keep the cursor row on screen without a scrollbar component:
    // a fixed window around the cursor is enough for a list whose
    // whole purpose is to be arrowed through.
    const std::size_t height = 18;
    std::size_t first = 0;
    if (rows.size() > height && m.cursor >= height / 2) {
      first = std::min(m.cursor - height / 2, rows.size() - height);
    }
    for (std::size_t i = first;
         i < rows.size() && i < first + height; ++i) {
      const auto &r = rows[i];
      auto line = hbox({
          text(std::format("{:>5} ", r.seq)) | dim,
          text(std::format("{:<15}", r.when)) | dim,
          text(std::format("{:<4}", r.mode)),
          text(std::format("{:<13}", r.commit)),
          text(r.command) | flex,
      });
      if (i == m.cursor) line = line | inverted;
      if (r.marked) line = line | bold;
      lines.push_back(line);
    }
    if (rows.empty()) {
      lines.push_back(text("  (no entries match)") | dim);
    }

    const auto target = TargetForRollback(m);
    const std::string filter_word =
        m.filter == Filter::ConfigureOnly  ? "configure"
        : m.filter == Filter::CommitsOnly  ? "commits"
                                           : "all";
    Elements detail;
    {
      std::string chunk;
      for (const char c : m.detail) {
        if (c == '\n') {
          detail.push_back(text(chunk));
          chunk.clear();
        } else {
          chunk += c;
        }
      }
      if (!chunk.empty()) detail.push_back(text(chunk));
      if (detail.empty()) {
        detail.push_back(
            text("  select an entry and press d for its commit diff") |
            dim);
      }
    }

    return vbox({
        text(std::format(
            " history — {} entr{} shown, filter: {}{}",
            rows.size(), rows.size() == 1 ? "y" : "ies", filter_word,
            m.search.empty()
                ? std::string()
                : std::format(", search: \"{}\"", m.search))) |
            bold,
        separator(),
        vbox(std::move(lines)) | flex,
        separator(),
        vbox(std::move(detail)) | size(HEIGHT, LESS_THAN, 12),
        separator(),
        text(m.status.empty()
                 ? (target.availability ==
                            RollbackAvailability::Available
                        ? std::format(
                              " r rolls back to commit #{} — the "
                              "state this box was in before the "
                              "selected command",
                              *target.commit_id)
                        : " " + RollbackWord(target.availability))
                 : " " + m.status),
        text(searching
                 ? std::format(" search: {}_  (enter to accept)",
                               m.search)
                 : std::string(
                       " a all  c configure  K commits  / search  "
                       "d diff  r rollback-to-before  space mark  "
                       "R replay  q quit")) |
            dim,
    });
  });

  auto app = CatchEvent(view, [&](const Event &e) {
    if (searching) {
      if (e == Event::Return || e == Event::Escape) {
        searching = false;
        return true;
      }
      if (e == Event::Backspace) {
        std::string s = m.search;
        if (!s.empty()) s.pop_back();
        SetSearch(m, s);
        return true;
      }
      if (e.is_character()) {
        SetSearch(m, m.search + e.character());
        return true;
      }
      return false;
    }
    if (e == Event::ArrowDown || e == Event::Character('j')) {
      MoveCursor(m, 1);
      return true;
    }
    if (e == Event::ArrowUp || e == Event::Character('k')) {
      MoveCursor(m, -1);
      return true;
    }
    if (e == Event::PageDown) {
      MoveCursor(m, 10);
      return true;
    }
    if (e == Event::PageUp) {
      MoveCursor(m, -10);
      return true;
    }
    if (e == Event::Character('a')) {
      SetFilter(m, Filter::All);
      return true;
    }
    if (e == Event::Character('c')) {
      SetFilter(m, Filter::ConfigureOnly);
      return true;
    }
    // `k` is taken by up-movement (vi), so the commits filter gets the
    // capital.
    if (e == Event::Character('K')) {
      SetFilter(m, Filter::CommitsOnly);
      return true;
    }
    if (e == Event::Character('/')) {
      searching = true;
      return true;
    }
    if (e == Event::Character('d')) {
      ShowDiff(m, b);
      return true;
    }
    if (e == Event::Character('r')) {
      DoRollback(m, b);
      return true;
    }
    if (e == Event::Character(' ')) {
      ToggleMark(m);
      return true;
    }
    if (e == Event::Character('R')) {
      DoReplay(m, b);
      return true;
    }
    if (e == Event::Character('q') || e == Event::Escape) {
      screen.Exit();
      return true;
    }
    return false;
  });

  // The explorer changes no cursor shape, so it does not ask the
  // terminal for one: a late answer would be typed at the prompt it
  // returns to (render/no_cursor_query.h).
  render::ScopedNoCursorQuery quiet;
  screen.Loop(app);
}

}  // namespace einheit::cli::explorer
