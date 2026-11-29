/// @file redact.cc
/// @brief Secret-argument redaction applied before capture.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/redact.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "einheit/cli/history.h"

namespace einheit::cli {
namespace {

// The vocabulary. Bare `key` is deliberately ABSENT: it is a common
// non-secret argument name (`show counters key`, a map key, a sort
// key) and putting it here would redact readable history on every
// product that uses the word. A product whose `key` really is a
// credential says so with `secret: true` — rule 2 or 3 — rather than
// relying on the net.
const std::unordered_set<std::string> &SecretVocabulary() {
  static const std::unordered_set<std::string> kNames = {
      "password",   "passwd",       "pass",        "passphrase",
      "secret",     "psk",          "pre_shared_key",
      "preshared_key",              "shared_secret",
      "private_key",                "privkey",     "secret_key",
      "api_key",    "apikey",       "auth_token",  "token",
      "credential", "credentials",  "community",   "wpa_passphrase",
      "bind_password",              "admin_password",
  };
  return kNames;
}

auto Lower(std::string_view s) -> std::string {
  std::string out(s);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return out;
}

// Normalise a token or path segment into the form the vocabulary is
// written in: lowercase, no leading dashes, no trailing separator,
// dashes folded to underscores, and only the last dotted segment.
auto NormaliseName(std::string_view raw) -> std::string {
  std::string s = Lower(raw);
  while (!s.empty() && s.front() == '-') s.erase(s.begin());
  while (!s.empty() && (s.back() == '=' || s.back() == ':')) s.pop_back();
  if (const auto dot = s.find_last_of('.'); dot != std::string::npos) {
    s = s.substr(dot + 1);
  }
  std::replace(s.begin(), s.end(), '-', '_');
  return s;
}

// Longest registered command path that is a prefix of `tokens`.
// Independent of role and of session state: whether the caller was
// allowed to run the command has no bearing on whether the argument
// they typed was a password.
auto LongestPathMatch(const CommandTree &tree,
                      const std::vector<std::string> &tokens)
    -> std::pair<const CommandSpec *, std::size_t> {
  const CommandSpec *best = nullptr;
  std::size_t best_len = 0;
  std::string path;
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    if (i > 0) path += ' ';
    path += tokens[i];
    const auto it = tree.by_path.find(path);
    if (it != tree.by_path.end()) {
      best = &it->second;
      best_len = i + 1;
    }
  }
  return {best, best_len};
}

}  // namespace

auto IsSecretName(std::string_view name) -> bool {
  const auto n = NormaliseName(name);
  if (n.empty()) return false;
  return SecretVocabulary().contains(n);
}

auto RedactTokens(const CommandTree &tree, const schema::Schema &schema,
                  const std::vector<std::string> &tokens) -> Redaction {
  Redaction out;
  out.tokens = tokens;

  const auto replace = [&](std::size_t i, RedactReason why) {
    if (i >= out.tokens.size()) return;
    if (out.tokens[i] == kRedactedMarker) return;
    out.tokens[i] = kRedactedMarker;
    out.redacted = true;
    out.replaced.push_back(RedactedToken{i, why});
  };

  // Rule 1 — the neighbour net. Runs over the raw tokens and needs
  // nothing to resolve.
  for (std::size_t i = 0; i < out.tokens.size(); ++i) {
    const auto &tok = tokens[i];
    // `name=value` / `--name=value`: rewrite only the value half, so
    // the line still says WHICH setting was being written.
    if (const auto eq = tok.find('='); eq != std::string::npos) {
      if (IsSecretName(std::string_view(tok).substr(0, eq))) {
        out.tokens[i] = tok.substr(0, eq + 1) + kRedactedMarker;
        out.redacted = true;
        out.replaced.push_back(
            RedactedToken{i, RedactReason::NeighbourName});
        continue;
      }
    }
    if (IsSecretName(tok) && i + 1 < out.tokens.size()) {
      replace(i + 1, RedactReason::NeighbourName);
    }
  }

  const auto [spec, path_len] = LongestPathMatch(tree, tokens);
  if (spec == nullptr) {
    out.line = {};
    for (const auto &t : out.tokens) {
      if (!out.line.empty()) out.line += ' ';
      out.line += t;
    }
    return out;
  }

  // Rule 2 — declared secret arguments. Positionals follow the path
  // tokens in declaration order; a variadic tail whose last declared
  // argument is secret takes every remaining token with it, because a
  // passphrase with spaces is one argument the operator typed and
  // several the tokeniser produced.
  for (std::size_t a = 0; a < spec->args.size(); ++a) {
    if (!spec->args[a].secret) continue;
    const std::size_t idx = path_len + a;
    replace(idx, RedactReason::DeclaredArgument);
    const bool is_last = a + 1 == spec->args.size();
    if (is_last && spec->variadic) {
      for (std::size_t j = idx + 1; j < out.tokens.size(); ++j) {
        replace(j, RedactReason::DeclaredArgument);
      }
    }
  }

  // Rule 3 — the schema knows. `set <path> <value...>`: the command
  // is generic, only the path can say the value is a credential.
  if (spec->wire_command == "set" && out.tokens.size() > path_len + 1) {
    const auto &cfg_path = tokens[path_len];
    if (schema::IsSecretPath(schema, cfg_path)) {
      for (std::size_t j = path_len + 1; j < out.tokens.size(); ++j) {
        replace(j, RedactReason::SchemaPath);
      }
    }
  }

  std::sort(out.replaced.begin(), out.replaced.end(),
            [](const RedactedToken &a, const RedactedToken &b) {
              return a.index < b.index;
            });
  out.line.clear();
  for (const auto &t : out.tokens) {
    if (!out.line.empty()) out.line += ' ';
    out.line += t;
  }
  return out;
}

}  // namespace einheit::cli
