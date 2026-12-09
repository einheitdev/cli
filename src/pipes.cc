/// @file pipes.cc
/// @brief Output filters. See pipes.h.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/pipes.h"

#include <algorithm>
#include <charconv>
#include <format>
#include <set>

#include "einheit/cli/render/line_marks.h"

namespace einheit::cli::pipes {
namespace {

auto Fail(PipeError code, std::string message) -> Error<PipeError> {
  return Error<PipeError>{code, std::move(message)};
}

// Characters a backslash makes literal. Anything else keeps its
// backslash, so a pattern like `10\.0\.` arrives the way it was typed.
auto Escapable(char c) -> bool {
  return c == '|' || c == '\\' || c == '"' || c == '\'' || c == ' ' ||
         c == '\t';
}

// One stage's text as words, quotes removed.
auto Words(std::string_view text) -> std::vector<std::string> {
  std::vector<std::string> out;
  std::string word;
  bool in_word = false;
  char quote = 0;
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (quote != 0) {
      if (c == quote) {
        quote = 0;
      } else if (quote == '"' && c == '\\' && i + 1 < text.size() &&
                 Escapable(text[i + 1])) {
        word += text[++i];
      } else {
        word += c;
      }
      continue;
    }
    if (c == ' ' || c == '\t') {
      if (in_word) out.push_back(std::move(word));
      word.clear();
      in_word = false;
      continue;
    }
    in_word = true;
    if (c == '"' || c == '\'') {
      quote = c;
    } else if (c == '\\' && i + 1 < text.size() && Escapable(text[i + 1])) {
      word += text[++i];
    } else {
      word += c;
    }
  }
  if (in_word) out.push_back(std::move(word));
  return out;
}

auto Trim(std::string_view s) -> std::string_view {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) {
    s.remove_prefix(1);
  }
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) {
    s.remove_suffix(1);
  }
  return s;
}

auto Names() -> std::string {
  return "grep, head, tail, count, less, more";
}

// A name that is not a filter, but that someone who knows a shell
// might reasonably try. Said plainly, because the honest answer is
// not "unknown" but "never".
auto NeverAFilter(std::string_view name) -> std::optional<std::string> {
  static const std::set<std::string, std::less<>> kWrites = {
      "save", "tee", ">", ">>", "write", "cat"};
  static const std::set<std::string, std::less<>> kRuns = {
      "sh", "bash", "zsh", "!", "exec", "xargs", "awk", "sed",
      "sort", "uniq", "wc", "cut", "jq"};
  if (kWrites.contains(name)) {
    return std::format(
        "`{}` is not a filter: what follows a | never writes a file. "
        "Filters: {}",
        name, Names());
  }
  if (kRuns.contains(name)) {
    return std::format(
        "`{}` is not a filter: what follows a | runs in the CLI, never "
        "as a program. Filters: {}",
        name, Names());
  }
  return std::nullopt;
}

auto ParseCount(std::string_view filter, std::string_view text)
    -> std::expected<std::size_t, Error<PipeError>> {
  std::size_t n = 0;
  const auto *end = text.data() + text.size();
  const auto r = std::from_chars(text.data(), end, n);
  if (text.empty() || r.ec != std::errc() || r.ptr != end || n == 0 ||
      n > 1000000) {
    return std::unexpected(Fail(
        PipeError::BadArgument,
        std::format("`{}` takes a number of lines from 1 to 1000000, "
                    "not '{}'",
                    filter, text)));
  }
  return n;
}

// What std::regex_error says, in words.
auto PatternProblem(const std::regex_error &e) -> std::string {
  switch (e.code()) {
    case std::regex_constants::error_paren:
      return "a ( without its )";
    case std::regex_constants::error_brack:
      return "a [ without its ]";
    case std::regex_constants::error_brace:
      return "a { without its }";
    case std::regex_constants::error_badbrace:
      return "a {} that is not a count";
    case std::regex_constants::error_range:
      return "a range like [z-a] that runs backwards";
    case std::regex_constants::error_badrepeat:
      return "a * + ? or { with nothing before it to repeat";
    case std::regex_constants::error_escape:
      return "a backslash at the end, or before a letter it does not "
             "escape";
    case std::regex_constants::error_collate:
    case std::regex_constants::error_ctype:
      return "a [[:class:]] that does not exist";
    default:
      return "it is not a regular expression";
  }
}

auto CompileGrep(const Stage &stage, Filter f)
    -> std::expected<Filter, Error<PipeError>> {
  std::vector<std::string> patterns;
  bool flags_done = false;
  for (const auto &a : stage.args) {
    if (!flags_done && a == "--") {
      flags_done = true;
      continue;
    }
    if (!flags_done && a.size() > 1 && a[0] == '-') {
      for (std::size_t i = 1; i < a.size(); ++i) {
        switch (a[i]) {
          case 'i': f.ignore_case = true; break;
          case 'v': f.invert = true; break;
          case 'E': f.extended = true; break;
          case 'c': f.count_only = true; break;
          default:
            return std::unexpected(Fail(
                PipeError::BadArgument,
                std::format("`{}` has no flag -{}: it takes -i "
                            "(ignore case), -v (lines that do not "
                            "match), -E (extended patterns) and -c "
                            "(count)",
                            stage.name, a[i])));
        }
      }
      continue;
    }
    patterns.push_back(a);
  }
  if (patterns.empty()) {
    return std::unexpected(Fail(
        PipeError::BadArgument,
        std::format("`{}` needs a pattern: {} <pattern>", stage.name,
                    stage.name)));
  }
  if (patterns.size() > 1) {
    return std::unexpected(Fail(
        PipeError::BadArgument,
        std::format("`{}` takes one pattern; quote one with spaces: "
                    "{} \"{} {}\"",
                    stage.name, stage.name, patterns[0], patterns[1])));
  }
  f.pattern = patterns[0];
  auto syntax = f.extended ? std::regex::extended : std::regex::basic;
  if (f.ignore_case) syntax |= std::regex::icase;
  try {
    f.regex.emplace(f.pattern, syntax);
  } catch (const std::regex_error &e) {
    return std::unexpected(Fail(
        PipeError::BadPattern,
        std::format("'{}' is not a pattern {} can use: {}", f.pattern,
                    stage.name, PatternProblem(e))));
  }
  return f;
}

auto CompileLines(const Stage &stage, Filter f)
    -> std::expected<Filter, Error<PipeError>> {
  std::vector<std::string> args = stage.args;
  // `head -n 5` and `head -5` as well as `head 5`: hands that know
  // the Unix spelling should not be told it is wrong.
  if (args.size() == 2 && args[0] == "-n") args.erase(args.begin());
  if (args.size() == 1 && args[0].size() > 1 && args[0][0] == '-' &&
      args[0] != "-n") {
    args[0] = args[0].substr(1);
  }
  if (args.size() > 1) {
    return std::unexpected(Fail(
        PipeError::BadArgument,
        std::format("`{}` takes one number: {} [<lines>]", stage.name,
                    stage.name)));
  }
  if (args.size() == 1) {
    auto n = ParseCount(stage.name, args[0]);
    if (!n) return std::unexpected(n.error());
    f.lines = *n;
  }
  return f;
}

auto CompilePager(const Stage &stage, Filter f)
    -> std::expected<Filter, Error<PipeError>> {
  for (const auto &a : stage.args) {
    if (a == "-S") {
      f.chop = true;
    } else if (a == "-R") {
      // Colour is always passed through; accepted for the habit.
    } else {
      return std::unexpected(Fail(
          PipeError::BadArgument,
          std::format("`{}` takes only -S (do not wrap long lines), "
                      "not '{}'",
                      stage.name, a)));
    }
  }
  return f;
}

auto IsData(const Line &l) -> bool { return l.role == Role::Data; }

// Byte ranges of every non-empty match of `re` in `text`.
auto MatchRanges(const std::regex &re, const std::string &text)
    -> std::vector<std::pair<std::size_t, std::size_t>> {
  std::vector<std::pair<std::size_t, std::size_t>> out;
  for (auto it = std::sregex_iterator(text.begin(), text.end(), re);
       it != std::sregex_iterator(); ++it) {
    const auto begin = static_cast<std::size_t>(it->position());
    const auto len = static_cast<std::size_t>(it->length());
    if (len > 0) out.emplace_back(begin, begin + len);
  }
  return out;
}

auto CountLine(std::size_t n, bool rows) -> Line {
  return Line{std::format("{} {}{}", n, rows ? "row" : "line",
                          n == 1 ? "" : "s"),
              Role::Data};
}

}  // namespace

auto Split(std::string_view line)
    -> std::expected<Pipeline, Error<PipeError>> {
  std::vector<std::size_t> bars;
  char quote = 0;
  for (std::size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    if (quote != 0) {
      if (c == quote) {
        quote = 0;
      } else if (quote == '"' && c == '\\' && i + 1 < line.size()) {
        ++i;
      }
      continue;
    }
    if (c == '\\' && i + 1 < line.size() && Escapable(line[i + 1])) {
      ++i;
    } else if (c == '"' || c == '\'') {
      quote = c;
    } else if (c == '|') {
      bars.push_back(i);
    }
  }
  Pipeline p;
  if (bars.empty()) {
    p.command = std::string(line);
    return p;
  }
  if (quote != 0) {
    return std::unexpected(Fail(
        PipeError::UnterminatedQuote,
        std::format("a {} quote is never closed", quote == '"'
                                                       ? "double"
                                                       : "single")));
  }
  const auto command = Trim(line.substr(0, bars[0]));
  if (command.empty()) {
    return std::unexpected(Fail(
        PipeError::EmptyCommand,
        "nothing before the |: a pipe filters what a command prints, "
        "as in `show interfaces | grep up`"));
  }
  p.command = std::string(Trim(line.substr(0, bars[0])));
  p.tail = std::string(line.substr(bars[0]));
  bars.push_back(line.size());
  for (std::size_t b = 0; b + 1 < bars.size(); ++b) {
    const auto text =
        line.substr(bars[b] + 1, bars[b + 1] - bars[b] - 1);
    auto words = Words(text);
    if (words.empty()) {
      return std::unexpected(Fail(
          PipeError::EmptyStage,
          std::format("nothing after a |: name a filter ({})",
                      Names())));
    }
    Stage st;
    st.name = std::move(words[0]);
    st.args.assign(std::make_move_iterator(words.begin() + 1),
                   std::make_move_iterator(words.end()));
    p.stages.push_back(std::move(st));
  }
  return p;
}

auto AsksAboutPipes(std::string_view line) -> bool {
  const auto words = Words(line);
  return words.size() == 2 && (words[0] == "help" || words[0] == "?") &&
         words[1] == "|";
}

auto SplitTokens(const std::vector<std::string> &tokens)
    -> std::expected<Pipeline, Error<PipeError>> {
  Pipeline p;
  std::size_t i = 0;
  for (; i < tokens.size() && tokens[i] != "|"; ++i) {
    if (!p.command.empty()) p.command += ' ';
    p.command += tokens[i];
  }
  if (i == tokens.size()) return p;
  if (p.command.empty()) {
    return std::unexpected(Fail(
        PipeError::EmptyCommand,
        "nothing before the |: a pipe filters what a command prints"));
  }
  for (std::size_t j = i; j < tokens.size(); ++j) {
    p.tail += j == i ? tokens[j] : " " + tokens[j];
  }
  while (i < tokens.size()) {
    ++i;
    Stage st;
    for (; i < tokens.size() && tokens[i] != "|"; ++i) {
      if (st.name.empty()) {
        st.name = tokens[i];
      } else {
        st.args.push_back(tokens[i]);
      }
    }
    if (st.name.empty()) {
      return std::unexpected(Fail(
          PipeError::EmptyStage,
          std::format("nothing after a |: name a filter ({})",
                      Names())));
    }
    p.stages.push_back(std::move(st));
  }
  return p;
}

auto Compile(const Stage &stage)
    -> std::expected<Filter, Error<PipeError>> {
  Filter f;
  f.name = stage.name;
  const auto &n = stage.name;
  if (n == "grep" || n == "match" || n == "except") {
    f.kind = FilterKind::Grep;
    // The Junos words: a regular expression with `|` for "or", which
    // is what an extended pattern is.
    if (n != "grep") f.extended = true;
    if (n == "except") f.invert = true;
    return CompileGrep(stage, std::move(f));
  }
  if (n == "head" || n == "tail") {
    f.kind = n == "head" ? FilterKind::Head : FilterKind::Tail;
    return CompileLines(stage, std::move(f));
  }
  if (n == "count") {
    f.kind = FilterKind::Count;
    if (!stage.args.empty()) {
      return std::unexpected(Fail(
          PipeError::BadArgument,
          "`count` takes nothing: to count the lines that match, "
          "`grep -c <pattern>`"));
    }
    return f;
  }
  if (n == "less" || n == "more") {
    f.kind = n == "less" ? FilterKind::Less : FilterKind::More;
    return CompilePager(stage, std::move(f));
  }
  if (auto why = NeverAFilter(n)) {
    return std::unexpected(Fail(PipeError::UnknownFilter, *why));
  }
  return std::unexpected(Fail(
      PipeError::UnknownFilter,
      std::format("`{}` is not a filter. Filters: {} (`help pipes`)", n,
                  Names())));
}

auto CompileAll(const std::vector<Stage> &stages)
    -> std::expected<std::vector<Filter>, Error<PipeError>> {
  std::vector<Filter> out;
  out.reserve(stages.size());
  for (std::size_t i = 0; i < stages.size(); ++i) {
    auto f = Compile(stages[i]);
    if (!f) return std::unexpected(f.error());
    const bool pager =
        f->kind == FilterKind::Less || f->kind == FilterKind::More;
    if (pager && i + 1 != stages.size()) {
      return std::unexpected(Fail(
          PipeError::Misplaced,
          std::format("`{}` goes last: it shows what the filters "
                      "before it left, as in `show config | grep "
                      "rule | {}`",
                      f->name, f->name)));
    }
    out.push_back(std::move(*f));
  }
  return out;
}

auto SplitOutput(std::string_view captured) -> std::vector<Line> {
  std::vector<Line> out;
  std::size_t start = 0;
  while (start < captured.size()) {
    std::size_t nl = captured.find('\n', start);
    if (nl == std::string_view::npos) nl = captured.size();
    std::string_view text = captured.substr(start, nl - start);
    Line l;
    // A mark is at the start of the line. Escape sequences a
    // renderer opened on the line before can come first; they are
    // kept, the mark is not.
    std::string kept;
    kept.reserve(text.size());
    for (const char c : text) {
      if (c == render::kKeepMark) {
        if (l.role == Role::Data) l.role = Role::Structure;
      } else if (c == render::kNoticeMark) {
        l.role = Role::Notice;
      } else if (c != '\r') {
        kept += c;
      }
    }
    l.text = std::move(kept);
    out.push_back(std::move(l));
    start = nl + 1;
  }
  return out;
}

auto JoinOutput(const std::vector<Line> &lines) -> std::string {
  std::string out;
  for (const auto &l : lines) {
    out += l.text;
    out += '\n';
  }
  return out;
}

auto Apply(const Filter &filter, std::vector<Line> lines,
           const Highlight &highlight) -> std::vector<Line> {
  std::vector<Line> out;
  switch (filter.kind) {
    case FilterKind::Grep: {
      std::size_t matched = 0;
      for (auto &l : lines) {
        if (!IsData(l)) {
          if (!filter.count_only || l.role == Role::Notice) {
            out.push_back(std::move(l));
          }
          continue;
        }
        const auto plain = StripAnsi(l.text);
        bool hit = false;
        std::vector<std::pair<std::size_t, std::size_t>> ranges;
        if (filter.regex) {
          if (!filter.invert && !filter.count_only &&
              !highlight.on.empty()) {
            ranges = MatchRanges(*filter.regex, plain);
            hit = !ranges.empty() ||
                  std::regex_search(plain, *filter.regex);
          } else {
            hit = std::regex_search(plain, *filter.regex);
          }
        }
        if (hit == filter.invert) continue;
        ++matched;
        if (filter.count_only) continue;
        if (!ranges.empty()) {
          l.text = HighlightRanges(l.text, ranges, highlight);
        }
        out.push_back(std::move(l));
      }
      if (filter.count_only) {
        out.push_back(Line{std::to_string(matched), Role::Data});
      }
      return out;
    }
    case FilterKind::Head: {
      std::size_t seen = 0;
      for (auto &l : lines) {
        if (IsData(l)) {
          if (seen >= filter.lines) continue;
          ++seen;
        }
        out.push_back(std::move(l));
      }
      return out;
    }
    case FilterKind::Tail: {
      const auto data = static_cast<std::size_t>(
          std::count_if(lines.begin(), lines.end(), IsData));
      const std::size_t skip = data > filter.lines ? data - filter.lines
                                                   : 0;
      std::size_t seen = 0;
      for (auto &l : lines) {
        if (IsData(l) && seen++ < skip) continue;
        out.push_back(std::move(l));
      }
      return out;
    }
    case FilterKind::Count: {
      std::size_t data = 0;
      bool table = false;
      for (auto &l : lines) {
        if (IsData(l)) {
          ++data;
        } else if (l.role == Role::Structure) {
          table = true;
        } else {
          out.push_back(std::move(l));
        }
      }
      out.push_back(CountLine(data, table));
      return out;
    }
    case FilterKind::Less:
    case FilterKind::More:
    default:
      return lines;
  }
}

auto PagerStage(const std::vector<Filter> &filters) -> const Filter * {
  if (filters.empty()) return nullptr;
  const auto &last = filters.back();
  return last.kind == FilterKind::Less || last.kind == FilterKind::More
             ? &last
             : nullptr;
}

auto StripAnsi(std::string_view text) -> std::string {
  std::string out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c != '\x1b' || i + 1 >= text.size()) {
      out += c;
      continue;
    }
    if (text[i + 1] == '[') {
      // CSI: parameters, then one final byte in 0x40..0x7e.
      std::size_t j = i + 2;
      while (j < text.size() && (text[j] < 0x40 || text[j] > 0x7e)) ++j;
      i = j;
    } else if (text[i + 1] == ']') {
      // OSC: runs to BEL or to ST, which is ESC '\'.
      std::size_t j = i + 2;
      while (j < text.size() && text[j] != '\a' &&
             !(text[j] == '\x1b' && j + 1 < text.size() &&
               text[j + 1] == '\\')) {
        ++j;
      }
      i = (j < text.size() && text[j] == '\x1b') ? j + 1 : j;
    } else {
      ++i;
    }
  }
  return out;
}

auto HighlightRanges(
    std::string_view raw,
    const std::vector<std::pair<std::size_t, std::size_t>> &ranges,
    const Highlight &highlight) -> std::string {
  if (ranges.empty() || highlight.on.empty()) return std::string(raw);
  std::string out;
  out.reserve(raw.size() + ranges.size() * 16);
  // The line's own SGR state since its last reset, replayed after a
  // highlight ends so the rest of the cell keeps its colour.
  std::string active;
  std::size_t visible = 0;
  std::size_t r = 0;
  bool inside = false;
  for (std::size_t i = 0; i < raw.size(); ++i) {
    const char c = raw[i];
    if (c == '\x1b' && i + 1 < raw.size()) {
      std::size_t j = i + 1;
      if (raw[j] == '[') {
        ++j;
        while (j < raw.size() && (raw[j] < 0x40 || raw[j] > 0x7e)) ++j;
      } else if (raw[j] == ']') {
        ++j;
        while (j < raw.size() && raw[j] != '\a' &&
               !(raw[j] == '\x1b' && j + 1 < raw.size() &&
                 raw[j + 1] == '\\')) {
          ++j;
        }
        if (j < raw.size() && raw[j] == '\x1b') ++j;
      }
      const auto seq = raw.substr(i, j - i + 1);
      out += seq;
      if (seq.size() >= 3 && seq[1] == '[' && seq.back() == 'm') {
        if (seq == "\x1b[0m" || seq == "\x1b[m") {
          active.clear();
        } else {
          active += seq;
        }
        if (inside) out += highlight.on;
      }
      i = j;
      continue;
    }
    while (r < ranges.size() && ranges[r].second <= visible) ++r;
    if (!inside && r < ranges.size() && ranges[r].first == visible) {
      out += highlight.on;
      inside = true;
    }
    out += c;
    ++visible;
    if (inside && r < ranges.size() && ranges[r].second == visible) {
      out += highlight.off;
      out += active;
      inside = false;
      ++r;
    }
  }
  if (inside) {
    out += highlight.off;
    out += active;
  }
  return out;
}

auto Catalogue() -> const std::vector<FilterInfo> & {
  static const std::vector<FilterInfo> kFilters = {
      {"grep", "grep [-i] [-v] [-E] [-c] <pattern>",
       "Lines that match a regular expression; a table keeps its header",
       {{"-i", "Ignore case"},
        {"-v", "Lines that do not match"},
        {"-E", "Extended pattern: a|b, (ab)+, x{2}"},
        {"-c", "Print how many lines matched"}}},
      {"match", "match <pattern>",
       "The same as grep -E, as Junos spells it",
       {{"-i", "Ignore case"}, {"-c", "Print how many lines matched"}}},
      {"except", "except <pattern>",
       "The same as grep -v -E: lines that do not match",
       {{"-i", "Ignore case"}, {"-c", "Print how many lines are left"}}},
      {"head", "head [<lines>]", "The first lines (10 by default)", {}},
      {"tail", "tail [<lines>]", "The last lines (10 by default)", {}},
      {"count", "count", "How many lines, or rows of a table", {}},
      {"less", "less [-S]",
       "Read it in the pager: scroll, search with / and ?, q quits",
       {{"-S", "Do not wrap long lines; scroll sideways instead"}}},
      {"more", "more [-S]",
       "The pager, leaving by itself at the end",
       {{"-S", "Do not wrap long lines; scroll sideways instead"}}},
  };
  return kFilters;
}

auto StageStart(const std::vector<std::string> &preceding)
    -> std::optional<std::size_t> {
  for (std::size_t i = preceding.size(); i > 0; --i) {
    if (preceding[i - 1] == "|") return i;
  }
  return std::nullopt;
}

auto Completions(const std::vector<std::string> &stage,
                 std::string_view partial)
    -> std::vector<std::pair<std::string, std::string>> {
  std::vector<std::pair<std::string, std::string>> out;
  const auto &all = Catalogue();
  if (stage.empty()) {
    for (const auto &f : all) {
      if (f.name.starts_with(partial)) out.emplace_back(f.name, f.help);
    }
    return out;
  }
  const auto it = std::find_if(all.begin(), all.end(), [&](const auto &f) {
    return f.name == stage[0];
  });
  if (it == all.end()) return out;
  // After a grep's pattern there is nothing more to type.
  for (std::size_t i = 1; i < stage.size(); ++i) {
    if (!stage[i].starts_with("-")) return out;
  }
  if (!partial.empty() && !partial.starts_with("-")) return out;
  for (const auto &flag : it->flags) {
    const bool used =
        std::find(stage.begin() + 1, stage.end(), flag.flag) != stage.end();
    if (!used && flag.flag.starts_with(partial)) {
      out.emplace_back(flag.flag, flag.help);
    }
  }
  return out;
}

}  // namespace einheit::cli::pipes
