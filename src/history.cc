/// @file history.cc
/// @brief Per-user command history: an append-only durable journal.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/history.h"

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "einheit/cli/audit.h"
#include "einheit/cli/confd/durable_write.h"

namespace einheit::cli {
namespace {

// Record type tags. One character so a torn line is cheap to reject,
// and distinct from anything a legacy plain-text history line can
// begin with (those are command text, which never starts with a tab).
constexpr const char kCommandTag = 'C';
constexpr const char kAmendTag = 'A';

auto MakeError(HistoryError code, std::string message)
    -> Error<HistoryError> {
  return Error<HistoryError>{code, std::move(message)};
}

auto HistoryPathFor(const std::string &base,
                    const std::string &user) -> std::string {
  return std::format("{}/{}/history", base, user);
}

// The command field is the only free-form one and it is last, but a
// pasted command can still contain a tab. Escape rather than hope.
auto Escape(const std::string &s) -> std::string {
  std::string out;
  out.reserve(s.size());
  for (const char c : s) {
    switch (c) {
      case '\\': out += "\\\\"; break;
      case '\t': out += "\\t"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      default: out += c;
    }
  }
  return out;
}

auto Unescape(const std::string &s) -> std::string {
  std::string out;
  out.reserve(s.size());
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] != '\\' || i + 1 >= s.size()) {
      out += s[i];
      continue;
    }
    switch (s[++i]) {
      case '\\': out += '\\'; break;
      case 't': out += '\t'; break;
      case 'n': out += '\n'; break;
      case 'r': out += '\r'; break;
      default: out += s[i];
    }
  }
  return out;
}

auto Split(const std::string &line, char sep)
    -> std::vector<std::string> {
  std::vector<std::string> out;
  std::string cur;
  for (const char c : line) {
    if (c == sep) {
      out.push_back(cur);
      cur.clear();
    } else {
      cur += c;
    }
  }
  out.push_back(cur);
  return out;
}

auto ParseMode(const std::string &s) -> HistoryMode {
  return s == "cfg" ? HistoryMode::Configure : HistoryMode::Operational;
}

auto ParseJoin(const std::string &s) -> CommitJoin {
  if (s == "recorded") return CommitJoin::Recorded;
  if (s == "none") return CommitJoin::NoCommitProduced;
  if (s == "daemon_gave_none") return CommitJoin::DaemonGaveNone;
  return CommitJoin::NotApplicable;
}

auto ParseU64(const std::string &s) -> std::optional<std::uint64_t> {
  if (s.empty() ||
      s.find_first_not_of("0123456789") != std::string::npos) {
    return std::nullopt;
  }
  try {
    return static_cast<std::uint64_t>(std::stoull(s));
  } catch (const std::exception &) {
    return std::nullopt;
  }
}

// One command record, ready to append.
auto EncodeCommand(const HistoryEntry &e) -> std::string {
  return std::format("{}\t{}\t{}\t{}\t{}\t{}\t{}", kCommandTag, e.seq,
                     e.timestamp, Escape(e.session), ModeWord(e.mode),
                     e.redacted ? 1 : 0, Escape(e.command));
}

// One amend record. Deliberately does NOT restate the command: an
// amend that carried its own copy of the text could disagree with the
// entry it amends, and then the file has two answers.
auto EncodeAmend(std::uint64_t seq, CommitJoin join,
                 std::optional<std::uint64_t> commit_id) -> std::string {
  return std::format("{}\t{}\t{}\t{}", kAmendTag, seq, JoinWord(join),
                     commit_id ? std::to_string(*commit_id)
                               : std::string("-"));
}

}  // namespace

auto ModeWord(HistoryMode m) -> std::string {
  return m == HistoryMode::Configure ? "cfg" : "op";
}

auto JoinWord(CommitJoin j) -> std::string {
  switch (j) {
    case CommitJoin::Recorded: return "recorded";
    case CommitJoin::NoCommitProduced: return "none";
    case CommitJoin::DaemonGaveNone: return "daemon_gave_none";
    case CommitJoin::NotApplicable: break;
  }
  return "n/a";
}

auto Load(const std::string &user, const std::string &base_path)
    -> std::expected<History, Error<HistoryError>> {
  try {
    History h;
    h.path = HistoryPathFor(base_path, user);
    std::ifstream f(h.path, std::ios::binary);
    if (!f.is_open()) return h;

    // Amendments are folded after the whole file is read: an amend
    // may legitimately precede nothing (its entry rotated out of an
    // older, compacted file) and must not resurrect one.
    std::unordered_map<std::uint64_t, std::pair<CommitJoin,
                                                std::optional<std::uint64_t>>>
        amends;
    // Read first, parse second. A record with no terminating newline
    // is a torn append — the box died mid-write — and must be dropped
    // rather than parsed: a line cut at a field boundary can satisfy
    // the field count and enter the history as a command nobody
    // finished typing.
    std::vector<std::string> lines;
    {
      std::string line;
      while (std::getline(f, line)) {
        // getline extracts what it found and sets eofbit when it ran
        // out of input before a '\n'. That is exactly the torn case.
        const bool terminated = !f.eof();
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!terminated) {
          if (!line.empty()) h.truncated_tail = true;
          break;
        }
        lines.push_back(std::move(line));
        line.clear();
      }
    }

    for (const auto &line : lines) {
      if (line.empty()) continue;
      if (line.size() < 2 || line[1] != '\t' ||
          (line[0] != kCommandTag && line[0] != kAmendTag)) {
        // A history file written before this format existed: plain
        // command text, one per line. Adopt it rather than count it
        // as corruption — an upgrade must not look like a power cut.
        HistoryEntry e;
        e.seq = h.next_seq++;
        e.command = line;
        h.entries.push_back(std::move(e));
        continue;
      }

      const auto fields = Split(line, '\t');
      if (line[0] == kAmendTag) {
        if (fields.size() != 4) {
          h.malformed_records += 1;
          continue;
        }
        const auto seq = ParseU64(fields[1]);
        if (!seq) {
          h.malformed_records += 1;
          continue;
        }
        amends[*seq] = {ParseJoin(fields[2]), ParseU64(fields[3])};
        continue;
      }
      if (fields.size() != 7) {
        h.malformed_records += 1;
        continue;
      }
      const auto seq = ParseU64(fields[1]);
      if (!seq) {
        h.malformed_records += 1;
        continue;
      }
      HistoryEntry e;
      e.seq = *seq;
      e.timestamp = fields[2];
      e.session = Unescape(fields[3]);
      e.mode = ParseMode(fields[4]);
      e.redacted = fields[5] == "1";
      e.command = Unescape(fields[6]);
      h.next_seq = std::max(h.next_seq, e.seq + 1);
      h.entries.push_back(std::move(e));
    }

    for (auto &e : h.entries) {
      const auto it = amends.find(e.seq);
      if (it == amends.end()) continue;
      e.join = it->second.first;
      e.commit_id = it->second.second;
      // An id without the join word that admits it, or the reverse,
      // would be an entry that contradicts itself.
      if (e.join == CommitJoin::Recorded && !e.commit_id) {
        e.join = CommitJoin::DaemonGaveNone;
      }
    }
    return h;
  } catch (const std::exception &e) {
    return std::unexpected(MakeError(HistoryError::IoFailed, e.what()));
  }
}

auto AppendEntry(History &h, HistoryEntry entry)
    -> std::expected<std::uint64_t, Error<HistoryError>> {
  entry.seq = h.next_seq++;
  if (entry.timestamp.empty()) entry.timestamp = audit::NowTimestamp();
  const auto seq = entry.seq;
  const auto record = EncodeCommand(entry);
  h.entries.push_back(std::move(entry));
  if (h.entries.size() > h.max_entries) {
    h.entries.erase(h.entries.begin(),
                    h.entries.begin() +
                        static_cast<std::ptrdiff_t>(
                            h.entries.size() - h.max_entries));
  }
  if (h.memory_only || h.path.empty()) return seq;
  if (auto r = confd::AppendLineDurably(h.path, record); !r) {
    return std::unexpected(
        MakeError(HistoryError::IoFailed, r.error().message));
  }
  return seq;
}

auto AmendOutcome(History &h, std::uint64_t seq, CommitJoin join,
                  std::optional<std::uint64_t> commit_id)
    -> std::expected<void, Error<HistoryError>> {
  if (seq == 0) return {};
  if (join == CommitJoin::Recorded && !commit_id) {
    return std::unexpected(MakeError(
        HistoryError::Corrupt,
        "a recorded commit join needs the id the daemon returned"));
  }
  for (auto it = h.entries.rbegin(); it != h.entries.rend(); ++it) {
    if (it->seq != seq) continue;
    it->join = join;
    it->commit_id = commit_id;
    break;
  }
  // NotApplicable is the default an entry is already born with, so
  // spending an fsync to write it down would be two syscalls to say
  // nothing.
  if (join == CommitJoin::NotApplicable) return {};
  if (h.memory_only || h.path.empty()) return {};
  if (auto r = confd::AppendLineDurably(
          h.path, EncodeAmend(seq, join, commit_id));
      !r) {
    return std::unexpected(
        MakeError(HistoryError::IoFailed, r.error().message));
  }
  return {};
}

auto Append(History &h, const std::string &entry)
    -> std::expected<void, Error<HistoryError>> {
  HistoryEntry e;
  e.command = entry;
  auto r = AppendEntry(h, std::move(e));
  if (!r) return std::unexpected(r.error());
  return {};
}

auto Compact(History &h) -> std::expected<void, Error<HistoryError>> {
  if (h.path.empty()) return {};
  std::string body;
  for (const auto &e : h.entries) {
    body += EncodeCommand(e);
    body += '\n';
    if (e.join == CommitJoin::NotApplicable) continue;
    body += EncodeAmend(e.seq, e.join, e.commit_id);
    body += '\n';
  }
  if (auto r = confd::WriteFileDurably(h.path, body); !r) {
    return std::unexpected(
        MakeError(HistoryError::IoFailed, r.error().message));
  }
  h.malformed_records = 0;
  h.truncated_tail = false;
  return {};
}

auto CommandLines(const History &h) -> std::vector<std::string> {
  std::vector<std::string> out;
  out.reserve(h.entries.size());
  for (const auto &e : h.entries) {
    if (h.dedup_consecutive && !out.empty() &&
        out.back() == e.command) {
      continue;
    }
    out.push_back(e.command);
  }
  return out;
}

auto ConfigureEntries(const History &h) -> std::vector<HistoryEntry> {
  std::vector<HistoryEntry> out;
  for (const auto &e : h.entries) {
    if (e.mode == HistoryMode::Configure) out.push_back(e);
  }
  return out;
}

}  // namespace einheit::cli
