/// @file store.cc
/// @brief confd durable persistence implementation.
///
/// Single-file, line-based, atomically-replaced state. Each line is
/// `TAG field...`; for RUN / CVAL the value is the remainder of the
/// line (so a value may contain spaces, though CLI tokens do not). One
/// atomic rename swaps the whole state, so a crash mid-write never
/// leaves a torn file.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/confd/store.h"

#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>

#include "einheit/cli/confd/durable_write.h"
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace einheit::cli::confd {
namespace {

namespace fs = std::filesystem;

auto StateFile(const std::string &dir) -> fs::path {
  return fs::path(dir) / "confd.state";
}

auto MakeError(StoreError code, std::string message) -> Error<StoreError> {
  return Error<StoreError>{code, std::move(message)};
}

// Parse "<int>" without throwing. Returns nullopt on any bad input.
auto ParseU64(const std::string &s) -> std::optional<std::uint64_t> {
  if (s.empty()) return std::nullopt;
  std::uint64_t out = 0;
  for (const char c : s) {
    if (c < '0' || c > '9') return std::nullopt;
    out = out * 10 + static_cast<std::uint64_t>(c - '0');
  }
  return out;
}

auto ParseI64(const std::string &s) -> std::optional<std::int64_t> {
  if (s.empty()) return std::nullopt;
  const bool neg = s[0] == '-';
  auto v = ParseU64(neg ? s.substr(1) : s);
  if (!v) return std::nullopt;
  return neg ? -static_cast<std::int64_t>(*v) : static_cast<std::int64_t>(*v);
}

// Collapse anything that would end a line. A tag whose value runs to
// the end of the line cannot carry a newline, and a detail sentence
// that did would silently become an unknown tag on the next load —
// state that vanished rather than state that failed to parse.
auto OneLine(std::string s) -> std::string {
  for (auto &c : s) {
    if (c == '\n' || c == '\r') c = ' ';
  }
  return s;
}

}  // namespace

auto LoadState(const std::string &dir)
    -> std::expected<PersistentState, Error<StoreError>> {
  PersistentState state;
  const auto path = StateFile(dir);
  std::error_code ec;
  if (!fs::exists(path, ec)) return state;  // first boot

  std::ifstream f(path);
  if (!f.is_open()) {
    return std::unexpected(
        MakeError(StoreError::ReadFailed,
                  std::format("cannot open state file: {}", path.string())));
  }

  // Commits keyed by id while we accumulate their CVAL lines, plus an
  // order list so history keeps chronological order.
  std::unordered_map<CommitId, CommitRecord> commits;
  std::vector<CommitId> order;

  std::string line;
  while (std::getline(f, line)) {
    if (line.empty()) continue;
    std::istringstream iss(line);
    std::string tag;
    iss >> tag;
    if (tag == "NEXT_REV") {
      std::string n;
      iss >> n;
      auto v = ParseU64(n);
      if (!v) {
        return std::unexpected(
            MakeError(StoreError::ParseFailed, "bad NEXT_REV"));
      }
      state.next_rev = *v;
    } else if (tag == "PENDING") {
      std::string armed, rb, dl, pc;
      iss >> armed >> rb >> dl >> pc;
      auto rbv = ParseU64(rb);
      auto dlv = ParseI64(dl);
      auto pcv = ParseU64(pc);
      if (!rbv || !dlv || !pcv) {
        return std::unexpected(
            MakeError(StoreError::ParseFailed, "bad PENDING"));
      }
      state.pending.armed = armed == "1";
      state.pending.rollback_to = *rbv;
      state.pending.deadline_epoch_ms = *dlv;
      state.pending.pending_commit = *pcv;
    } else if (tag == "HCHECK") {
      // Its own tag rather than more fields on PENDING: the check is
      // free text with spaces in it, and PENDING's four fields are
      // read positionally by every state file already on a box.
      std::string value;
      std::getline(iss, value);
      if (!value.empty() && value[0] == ' ') value.erase(0, 1);
      state.pending.check = value;
    } else if (tag == "HSTATE") {
      std::string word, runs;
      iss >> word >> runs;
      state.pending.check_state = word;
      if (auto v = ParseU64(runs)) {
        state.pending.check_runs = static_cast<int>(*v);
      }
    } else if (tag == "HDETAIL") {
      std::string value;
      std::getline(iss, value);
      if (!value.empty() && value[0] == ' ') value.erase(0, 1);
      state.pending.check_detail = value;
    } else if (tag == "RUN") {
      std::string key;
      iss >> key;
      std::string value;
      std::getline(iss, value);
      if (!value.empty() && value[0] == ' ') value.erase(0, 1);
      state.running[key] = value;
    } else if (tag == "COMMIT") {
      std::string id, bid, author, ts;
      iss >> id >> bid >> author >> ts;
      auto idv = ParseU64(id);
      auto bidv = ParseU64(bid);
      if (!idv || !bidv) {
        return std::unexpected(
            MakeError(StoreError::ParseFailed, "bad COMMIT"));
      }
      CommitRecord rec;
      rec.id = *idv;
      rec.backend_id = *bidv;
      rec.author = author;
      rec.timestamp = ts;
      if (!commits.contains(*idv)) order.push_back(*idv);
      commits[*idv] = std::move(rec);
    } else if (tag == "CVAL") {
      std::string id, key;
      iss >> id >> key;
      auto idv = ParseU64(id);
      if (!idv) {
        return std::unexpected(MakeError(StoreError::ParseFailed, "bad CVAL"));
      }
      std::string value;
      std::getline(iss, value);
      if (!value.empty() && value[0] == ' ') value.erase(0, 1);
      commits[*idv].candidate.values[key] = value;
    }
    // Unknown tags are ignored for forward-compatibility.
  }

  for (const auto id : order) {
    state.history.push_back(std::move(commits[id]));
  }
  return state;
}

auto SaveState(const std::string &dir, const PersistentState &state)
    -> std::expected<void, Error<StoreError>> {
  std::string body;
  body += std::format("NEXT_REV {}\n", state.next_rev);
  body += std::format("PENDING {} {} {} {}\n", state.pending.armed ? 1 : 0,
                      state.pending.rollback_to,
                      state.pending.deadline_epoch_ms,
                      state.pending.pending_commit);
  if (!state.pending.check.empty()) {
    body += std::format("HCHECK {}\n", OneLine(state.pending.check));
    body += std::format("HSTATE {} {}\n",
                        state.pending.check_state.empty()
                            ? std::string("not_run")
                            : OneLine(state.pending.check_state),
                        state.pending.check_runs);
    if (!state.pending.check_detail.empty()) {
      body += std::format("HDETAIL {}\n",
                          OneLine(state.pending.check_detail));
    }
  }
  for (const auto &[k, v] : state.running) {
    body += std::format("RUN {} {}\n", k, v);
  }
  for (const auto &c : state.history) {
    body += std::format("COMMIT {} {} {} {}\n", c.id, c.backend_id,
                        c.author.empty() ? "-" : c.author,
                        c.timestamp.empty() ? "-" : c.timestamp);
    for (const auto &[k, v] : c.candidate.values) {
      body += std::format("CVAL {} {} {}\n", c.id, k, v);
    }
  }

  // Durably, not merely atomically. Atomic rename alone leaves the data
  // and the rename in the page cache, so a power cut seconds after a
  // commit boots the box on the PREVIOUS revision — the commit the
  // operator watched succeed is simply gone. `rollback previous` after
  // a reboot depends on this file being real, not cached.
  if (auto w = WriteFileDurably(StateFile(dir).string(), body); !w) {
    return std::unexpected(
        MakeError(StoreError::WriteFailed, w.error().message));
  }
  return {};
}

}  // namespace einheit::cli::confd
