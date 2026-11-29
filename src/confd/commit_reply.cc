/// @file commit_reply.cc
/// @brief Writer and reader of the commit id on the wire.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/confd/commit_reply.h"

#include <cctype>
#include <cstddef>
#include <exception>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace einheit::cli::confd {
namespace {

constexpr std::string_view kName = "commit_id";
constexpr std::string_view kKey = "commit_id=";

}  // namespace

auto FormatCommitId(CommitId id) -> std::string {
  return std::format("{}{}", kKey, id);
}

auto ParseCommitIdFromBody(std::string_view body)
    -> std::optional<CommitId> {
  // Two spellings reach here and both are the SAME id: confd's own
  // `commit_id=3`, and the JSON an adapter wraps it in when it
  // relays confd's answer to its own operator (`"commit_id": "3"`).
  // One parser rather than one per surface, because a second
  // spelling in a second place is how a browser comes to show an
  // empty commit column on exactly one product.
  const auto at = body.find(kName);
  if (at == std::string_view::npos) return std::nullopt;
  std::size_t i = at + kName.size();
  // Skip the separator in either notation: `=`, or `"` then `:` then
  // optional whitespace and an opening quote.
  while (i < body.size() &&
         (body[i] == '"' || body[i] == '=' || body[i] == ':' ||
          body[i] == ' ' || body[i] == '\t')) {
    ++i;
  }
  std::string digits;
  while (i < body.size() &&
         std::isdigit(static_cast<unsigned char>(body[i]))) {
    digits += body[i++];
  }
  if (digits.empty()) return std::nullopt;
  try {
    return static_cast<CommitId>(std::stoull(digits));
  } catch (const std::exception &) {
    return std::nullopt;
  }
}

auto CommitIdOf(const protocol::Response &r)
    -> std::optional<CommitId> {
  if (r.status != protocol::ResponseStatus::Ok) return std::nullopt;
  const std::string body(r.data.begin(), r.data.end());
  return ParseCommitIdFromBody(body);
}

auto FormatCommitLine(const CommitLine &c) -> std::string {
  return std::format("{} by={} at={}", FormatCommitId(c.id), c.author,
                     c.timestamp);
}

auto ParseCommitList(std::string_view body)
    -> std::vector<CommitLine> {
  std::vector<CommitLine> out;
  std::size_t pos = 0;
  while (pos <= body.size()) {
    const auto nl = body.find('\n', pos);
    const auto line = body.substr(
        pos, nl == std::string_view::npos ? std::string_view::npos
                                          : nl - pos);
    pos = nl == std::string_view::npos ? body.size() + 1 : nl + 1;
    if (line.empty()) continue;
    const auto id = ParseCommitIdFromBody(line);
    if (!id) continue;
    CommitLine c;
    c.id = *id;
    if (const auto by = line.find("by="); by != std::string_view::npos) {
      const auto end = line.find(' ', by);
      c.author = std::string(line.substr(
          by + 3, end == std::string_view::npos ? std::string_view::npos
                                                : end - by - 3));
    }
    if (const auto at = line.find("at="); at != std::string_view::npos) {
      const auto end = line.find(' ', at);
      c.timestamp = std::string(line.substr(
          at + 3, end == std::string_view::npos ? std::string_view::npos
                                                : end - at - 3));
    }
    out.push_back(std::move(c));
  }
  return out;
}

}  // namespace einheit::cli::confd
