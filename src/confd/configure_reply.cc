/// @file configure_reply.cc
/// @brief Configure-reply wire form — writer and reader together.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/confd/configure_reply.h"

#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace einheit::cli::confd {
namespace {

// `!key=value` — the same `!warning=` shape commit replies already use
// for the lines that travel beside the answer.
auto Field(std::string_view line, std::string_view key) -> std::string {
  const std::string prefix = std::format("!{}=", key);
  if (line.size() <= prefix.size()) return {};
  if (line.substr(0, prefix.size()) != prefix) return {};
  return std::string(line.substr(prefix.size()));
}

}  // namespace

auto FormatConfigureReply(const ConfigureReply &reply) -> std::string {
  std::string out = reply.session_id;
  if (!reply.displaced_session.empty() || !reply.displaced_holder.empty()) {
    out += std::format("\n!displaced={}\n!displaced_session={}",
                       reply.displaced_holder.empty()
                           ? "<unknown>"
                           : reply.displaced_holder,
                       reply.displaced_session);
    out += std::format("\n!displaced_state={}",
                       reply.displaced_state.empty()
                           ? "taken over"
                           : reply.displaced_state);
    out += std::format("\n!stashed={}", reply.stash.empty()
                                            ? "<nothing to stash>"
                                            : reply.stash);
  }
  return out;
}

auto ParseConfigureReply(std::string_view body) -> ConfigureReply {
  ConfigureReply out;
  std::size_t pos = 0;
  bool first = true;
  while (pos <= body.size()) {
    const auto nl = body.find('\n', pos);
    const auto line = body.substr(
        pos, nl == std::string_view::npos ? std::string_view::npos
                                          : nl - pos);
    if (first) {
      out.session_id = std::string(line);
      first = false;
    } else if (auto v = Field(line, "displaced"); !v.empty()) {
      out.displaced_holder = v;
    } else if (auto v = Field(line, "displaced_session"); !v.empty()) {
      out.displaced_session = v;
    } else if (auto v = Field(line, "displaced_state"); !v.empty()) {
      out.displaced_state = v;
    } else if (auto v = Field(line, "stashed"); !v.empty()) {
      out.stash = v;
    }
    if (nl == std::string_view::npos) break;
    pos = nl + 1;
  }
  return out;
}

auto SessionIdOf(const std::vector<std::uint8_t> &bytes) -> std::string {
  if (bytes.empty()) return {};
  return ParseConfigureReply(
             std::string_view(reinterpret_cast<const char *>(bytes.data()),
                              bytes.size()))
      .session_id;
}

}  // namespace einheit::cli::confd
