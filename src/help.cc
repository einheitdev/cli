/// @file help.cc
/// @brief What `help` says. See help.h.
// Copyright (c) 2026 Einheit Networks

#include "einheit/cli/help.h"

#include <algorithm>
#include <format>
#include <map>
#include <sstream>
#include <utility>

#include "einheit/cli/fuzzy.h"
#include "einheit/cli/pipes.h"
#include "einheit/cli/render/table.h"

namespace einheit::cli::help {
namespace {

// The overview's promise: at 80 columns it and the two prompts around
// it fit on a 25-row screen.
constexpr std::size_t kFallbackVerbRows = 12;
constexpr std::size_t kFallbackAlsoLines = 3;
// Past this many commands a listing is split by group.
constexpr std::size_t kGroupListingPast = 10;
// A command column wider than this pushes the text off the line.
constexpr std::size_t kMaxCommandColumn = 30;

auto Words(const std::string &text) -> std::vector<std::string> {
  std::istringstream iss(text);
  std::vector<std::string> out;
  for (std::string w; iss >> w;) out.push_back(std::move(w));
  return out;
}

auto Join(const std::vector<std::string> &words) -> std::string {
  std::string out;
  for (const auto &w : words) {
    if (!out.empty()) out += ' ';
    out += w;
  }
  return out;
}

// Columns a string takes, counting UTF-8 code points.
auto Cols(const std::string &s) -> std::size_t {
  std::size_t n = 0;
  for (const char c : s) {
    if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) ++n;
  }
  return n;
}

// `s` cut to `width` columns, the cut marked.
auto Clip(const std::string &s, std::size_t width, bool unicode)
    -> std::string {
  if (Cols(s) <= width) return s;
  const std::string mark = unicode ? "\xe2\x80\xa6" : "...";
  const std::size_t mark_cols = unicode ? 1 : 3;
  if (width <= mark_cols) return std::string(width, '.');
  const std::size_t keep = width - mark_cols;
  std::size_t n = 0;
  std::size_t i = 0;
  for (; i < s.size(); ++i) {
    if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) {
      if (n == keep) break;
      ++n;
    }
  }
  std::string out = s.substr(0, i);
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out + mark;
}

auto Pad(const std::string &s, std::size_t width) -> std::string {
  const std::size_t n = Cols(s);
  return n >= width ? s : s + std::string(width - n, ' ');
}

auto RoleWord(RoleGate role) -> const char * {
  switch (role) {
    case RoleGate::AdminOnly: return "admin";
    case RoleGate::OperatorOrAdmin: return "operator";
    case RoleGate::AnyAuthenticated: break;
  }
  return "any";
}

auto ArgWord(const CommandSpec &spec, std::size_t i) -> std::string {
  const auto &a = spec.args[i];
  std::string name = a.required ? std::format("<{}>", a.name)
                                : std::format("[{}]", a.name);
  if (spec.variadic && i + 1 == spec.args.size()) name += "...";
  return name;
}

auto ByPath(const CommandSpec *a, const CommandSpec *b) -> bool {
  return a->path < b->path;
}

// The group a command is listed under, or nullptr.
auto GroupOf(const CommandSpec &spec, const std::vector<Group> &groups)
    -> const Group * {
  for (const auto &g : groups) {
    if (g.id == spec.group) return &g;
  }
  return nullptr;
}

// The product's groups, and the shell's own after them when a command
// names it and the product did not.
auto WithShellGroup(const std::vector<const CommandSpec *> &specs,
                    std::vector<Group> groups) -> std::vector<Group> {
  const bool named = std::any_of(
      groups.begin(), groups.end(),
      [](const Group &g) { return g.id == kShellGroup; });
  const bool used = std::any_of(
      specs.begin(), specs.end(),
      [](const CommandSpec *s) { return s->group == kShellGroup; });
  if (used && !named) groups.push_back({kShellGroup, "The shell"});
  return groups;
}

struct Row {
  std::string label;
  std::string command;
  std::string text;
};

// How many commands start with each first word.
auto VerbCounts(const CommandTree &tree)
    -> std::map<std::string, std::size_t> {
  std::map<std::string, std::size_t> counts;
  for (const auto &[path, _] : tree.by_path) {
    const auto words = Words(path);
    if (!words.empty()) counts[words.front()] += 1;
  }
  return counts;
}

// The first word most commands start with: the example `help <word>`
// is shown with.
auto BusiestVerb(const CommandTree &tree) -> std::string {
  std::string best;
  std::size_t most = 0;
  for (const auto &[verb, n] : VerbCounts(tree)) {
    if (n > most) {
      most = n;
      best = verb;
    }
  }
  return best;
}

auto GroupRows(const CommandTree &tree, const std::vector<Group> &groups)
    -> std::vector<Row> {
  std::vector<Row> rows;
  for (const auto &g : groups) {
    std::vector<const CommandSpec *> in;
    for (const auto &[_, spec] : tree.by_path) {
      if (spec.overview > 0 && spec.group == g.id) in.push_back(&spec);
    }
    std::sort(in.begin(), in.end(),
              [](const CommandSpec *a, const CommandSpec *b) {
                if (a->overview != b->overview) {
                  return a->overview < b->overview;
                }
                return a->path < b->path;
              });
    for (std::size_t i = 0; i < in.size(); ++i) {
      rows.push_back({i == 0 ? g.title : "", in[i]->path, Brief(*in[i])});
    }
  }
  return rows;
}

// With no group to show: the first words, busiest first, and the
// words only one command starts with gathered at the end.
auto VerbRows(const CommandTree &tree, std::size_t width)
    -> std::vector<Row> {
  std::vector<std::pair<std::string, std::size_t>> verbs;
  std::vector<std::string> singles;
  for (const auto &[verb, n] : VerbCounts(tree)) {
    if (n > 1) {
      verbs.emplace_back(verb, n);
    } else {
      singles.push_back(verb);
    }
  }
  std::stable_sort(verbs.begin(), verbs.end(),
                   [](const auto &a, const auto &b) {
                     return a.second > b.second;
                   });
  std::vector<Row> rows;
  for (std::size_t i = 0; i < verbs.size(); ++i) {
    if (i >= kFallbackVerbRows) {
      singles.push_back(verbs[i].first);
      continue;
    }
    rows.push_back({i == 0 ? "Commands" : "", verbs[i].first,
                    std::format("{} commands, `help {}`", verbs[i].second,
                                verbs[i].first)});
  }
  if (singles.empty()) return rows;
  std::sort(singles.begin(), singles.end());
  std::string all;
  for (const auto &s : singles) {
    if (!all.empty()) all += ", ";
    all += s;
  }
  // The text column is what the heading column ("Finding more") and
  // the command column (the longest of the verbs and of `help
  // <command>`) leave of the line.
  std::size_t command_w = Cols("help <command>");
  for (const auto &r : rows) command_w = std::max(command_w, Cols(r.command));
  const std::size_t used = Cols("Finding more") + 2 + command_w + 2;
  const std::size_t budget = width > used + 20 ? width - used : 20;
  auto wrapped = render::WrapText(all, budget);
  if (wrapped.size() > kFallbackAlsoLines) {
    wrapped.resize(kFallbackAlsoLines);
    wrapped.back() = "and more: `help all`";
  }
  for (std::size_t i = 0; i < wrapped.size(); ++i) {
    rows.push_back({rows.empty() && i == 0 ? "Commands" : "",
                    i == 0 ? "also" : "", wrapped[i]});
  }
  return rows;
}

auto FindingMore(const CommandTree &tree) -> std::vector<Row> {
  const std::string verb = BusiestVerb(tree);
  return {
      {"Finding more", "help <word>",
       verb.empty()
           ? std::string("The commands that start with it")
           : std::format("Commands that start with it: `help {}`", verb)},
      {"", "help <command>", "Its arguments, its role and an example"},
      // One row for both, so the overview stays one screen.
      {"", "help all", "All commands; | grep, | less: `help pipes`"},
      {"", "? or Tab", "What can come next here; complete the word"},
  };
}

auto LayRows(const std::vector<Row> &rows, const Layout &layout,
             std::vector<Line> *out) -> void {
  std::size_t label_w = 0;
  std::size_t command_w = 0;
  for (const auto &r : rows) {
    label_w = std::max(label_w, Cols(r.label));
    command_w = std::max(command_w, Cols(r.command));
  }
  label_w += 2;
  command_w += 2;
  // A terminal too narrow for three columns gets the headings on
  // lines of their own.
  const bool stacked = layout.width < label_w + command_w + 20;
  const std::size_t indent = stacked ? 2 : label_w;
  const std::size_t text_w =
      layout.width > indent + command_w ? layout.width - indent - command_w
                                        : 1;
  for (const auto &r : rows) {
    if (r.command.empty() && r.text.empty() && r.label.empty()) {
      out->push_back({});
      continue;
    }
    Line line;
    if (stacked) {
      if (!r.label.empty()) out->push_back({{r.label, Style::Title}});
      line.push_back({std::string(indent, ' '), Style::Plain});
    } else {
      line.push_back({Pad(r.label, label_w), Style::Title});
    }
    line.push_back({Pad(r.command, command_w), Style::Command});
    line.push_back({Clip(r.text, text_w, layout.unicode), Style::Plain});
    out->push_back(std::move(line));
  }
}

// One line of a listing: the path, and what it does.
auto ListRow(const CommandSpec &spec, std::size_t indent,
             std::size_t command_w, const Layout &layout) -> Line {
  std::string text = Brief(spec);
  if (!RoleAllows(layout.caller, spec.role)) {
    text = std::format("({}) {}", RoleWord(spec.role), text);
  }
  const std::size_t used = indent + command_w;
  const std::size_t text_w = layout.width > used ? layout.width - used : 1;
  return {
      {std::string(indent, ' '), Style::Plain},
      {Pad(spec.path, command_w), Style::Command},
      {Clip(text, text_w, layout.unicode), Style::Plain},
  };
}

// A paragraph wrapped under a hanging indent.
auto Wrapped(const std::string &text, std::size_t indent,
             const Layout &layout, std::vector<Line> *out) -> void {
  const std::size_t w = layout.width > indent + 10 ? layout.width - indent
                                                    : 10;
  for (const auto &l : render::WrapText(text, w)) {
    out->push_back({{std::string(indent, ' ') + l, Style::Plain}});
  }
}

auto Quoted(const std::vector<std::string> &words) -> std::string {
  return std::format("`{}`", Join(words));
}

}  // namespace

auto Usage(const CommandSpec &spec) -> std::string {
  if (!spec.usage.empty()) return spec.usage;
  std::string out = spec.path;
  for (std::size_t i = 0; i < spec.args.size(); ++i) {
    out += ' ';
    out += ArgWord(spec, i);
  }
  for (const auto &f : spec.flags) out += std::format(" [--{}]", f);
  return out;
}

auto Brief(const CommandSpec &spec) -> std::string {
  std::string text = spec.brief.empty() ? spec.help : spec.brief;
  const std::string dash = "\xe2\x80\x94";
  for (auto at = text.find(dash); at != std::string::npos;
       at = text.find(dash)) {
    std::size_t from = at;
    std::size_t to = at + dash.size();
    if (from > 0 && text[from - 1] == ' ') --from;
    if (to < text.size() && text[to] == ' ') ++to;
    text.replace(from, to - from, ", ");
  }
  std::string out;
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '\n') break;
    if (c == '.' && (i + 1 == text.size() || text[i + 1] == ' ')) break;
    out.push_back(c);
  }
  return out;
}

auto Matching(const CommandTree &tree,
              const std::vector<std::string> &words)
    -> std::vector<const CommandSpec *> {
  std::vector<const CommandSpec *> out;
  for (const auto &[path, spec] : tree.by_path) {
    const auto parts = Words(path);
    if (parts.size() < words.size()) continue;
    bool ok = true;
    for (std::size_t i = 0; i < words.size() && ok; ++i) {
      ok = parts[i].compare(0, words[i].size(), words[i]) == 0;
    }
    if (ok) out.push_back(&spec);
  }
  std::sort(out.begin(), out.end(), ByPath);
  return out;
}

auto Overview(const CommandTree &tree, const std::vector<Group> &groups,
              const Layout &layout) -> std::vector<Line> {
  auto rows = GroupRows(tree, groups);
  if (rows.empty()) rows = VerbRows(tree, layout.width);
  if (!rows.empty()) rows.push_back({});
  for (auto &r : FindingMore(tree)) rows.push_back(std::move(r));
  std::vector<Line> out;
  LayRows(rows, layout, &out);
  return out;
}

auto Listing(const std::vector<const CommandSpec *> &specs,
             const std::vector<Group> &groups, const Layout &layout)
    -> std::vector<Line> {
  std::size_t command_w = 0;
  for (const auto *s : specs) {
    command_w = std::max(command_w, Cols(s->path));
  }
  command_w = std::min(command_w, kMaxCommandColumn) + 2;

  const auto all = WithShellGroup(specs, groups);
  // Group titles in order, each with its commands; "Other" last.
  std::vector<std::pair<std::string, std::vector<const CommandSpec *>>>
      sections;
  for (const auto &g : all) sections.push_back({g.title, {}});
  sections.push_back({"Other", {}});
  for (const auto *s : specs) {
    std::size_t at = all.size();
    for (std::size_t i = 0; i < all.size(); ++i) {
      if (all[i].id == s->group) at = i;
    }
    sections[at].second.push_back(s);
  }
  std::erase_if(sections,
                [](const auto &s) { return s.second.empty(); });

  std::vector<Line> out;
  if (specs.size() <= kGroupListingPast || sections.size() < 2) {
    for (const auto *s : specs) {
      out.push_back(ListRow(*s, 2, command_w, layout));
    }
    return out;
  }
  for (std::size_t i = 0; i < sections.size(); ++i) {
    if (i > 0) out.push_back({});
    out.push_back({{sections[i].first, Style::Title}});
    for (const auto *s : sections[i].second) {
      out.push_back(ListRow(*s, 2, command_w, layout));
    }
  }
  return out;
}

auto CommandPage(const CommandSpec &spec, const Layout &layout)
    -> std::vector<Line> {
  std::vector<Line> out;
  const auto usage = render::WrapText(
      Usage(spec), layout.width > 14 ? layout.width - 4 : 10);
  for (std::size_t i = 0; i < usage.size(); ++i) {
    out.push_back({{(i == 0 ? "" : "    ") + usage[i], Style::Command}});
  }
  if (!spec.help.empty()) {
    out.push_back({});
    Wrapped(spec.help, 2, layout, &out);
  }

  if (!spec.args.empty()) {
    out.push_back({});
    out.push_back({{"Arguments", Style::Title}});
    std::size_t name_w = 0;
    for (std::size_t i = 0; i < spec.args.size(); ++i) {
      name_w = std::max(name_w, Cols(ArgWord(spec, i)));
    }
    name_w = std::min<std::size_t>(name_w, 24) + 2;
    for (std::size_t i = 0; i < spec.args.size(); ++i) {
      const auto &a = spec.args[i];
      std::string text = a.help;
      if (!a.required) {
        text = text.empty() ? "optional" : text + " (optional)";
      }
      const std::size_t indent = 2 + name_w;
      const std::size_t w =
          layout.width > indent + 10 ? layout.width - indent : 10;
      const auto lines = render::WrapText(text, w);
      for (std::size_t n = 0; n < lines.size(); ++n) {
        Line line;
        line.push_back({"  ", Style::Plain});
        line.push_back({Pad(n == 0 ? ArgWord(spec, i) : "", name_w),
                        Style::Command});
        line.push_back({lines[n], Style::Plain});
        out.push_back(std::move(line));
      }
    }
  }

  if (!spec.flags.empty()) {
    out.push_back({});
    out.push_back({{"Flags", Style::Title}});
    for (const auto &f : spec.flags) {
      out.push_back({{"  ", Style::Plain},
                     {std::format("--{}", f), Style::Command}});
    }
  }

  const bool refused = !RoleAllows(layout.caller, spec.role);
  if (spec.requires_session || refused ||
      spec.role != RoleGate::AnyAuthenticated) {
    out.push_back({});
  }
  if (spec.requires_session) {
    out.push_back({{"Needs      ", Style::Title},
                   {"a configure session (`configure` opens one)",
                    Style::Plain}});
  }
  if (refused) {
    out.push_back(
        {{"Role       ", Style::Title},
         {std::format("{}. You are `{}`, so this will be refused",
                      RoleWord(spec.role), RoleWord(layout.caller)),
          Style::Warn}});
  } else if (spec.role != RoleGate::AnyAuthenticated) {
    out.push_back({{"Role       ", Style::Title},
                   {RoleWord(spec.role), Style::Plain}});
  }

  if (!spec.examples.empty()) {
    out.push_back({});
    out.push_back({{spec.examples.size() == 1 ? "Example" : "Examples",
                    Style::Title}});
    for (const auto &e : spec.examples) {
      out.push_back({{"  ", Style::Plain}, {e, Style::Command}});
    }
  }
  return out;
}

auto PipesPage(const Layout &layout) -> std::vector<Line> {
  std::vector<Line> out;
  // Two columns: what to type, and what it does, wrapped under itself.
  const auto pairs = [&](const std::vector<std::pair<std::string,
                                                     std::string>> &rows) {
    std::size_t w = 0;
    for (const auto &[k, _] : rows) w = std::max(w, Cols(k));
    w = std::min<std::size_t>(w, 36) + 2;
    const std::size_t indent = 2 + w;
    const std::size_t tw =
        layout.width > indent + 10 ? layout.width - indent : 10;
    for (const auto &[k, v] : rows) {
      const auto lines = render::WrapText(v, tw);
      const bool own_line = Cols(k) + 2 > w;
      if (own_line) out.push_back({{"  " + k, Style::Command}});
      for (std::size_t n = 0; n < lines.size(); ++n) {
        out.push_back({{"  ", Style::Plain},
                       {Pad(n == 0 && !own_line ? k : "", w),
                        Style::Command},
                       {lines[n], Style::Plain}});
      }
    }
  };
  out.push_back({{"<command> | <filter> [| <filter>...]", Style::Command}});
  out.push_back({});
  Wrapped("Any command's output can be filtered or paged. The filters "
          "run inside the CLI on the text the command printed: none of "
          "them is a program, and none writes a file.",
          2, layout, &out);
  out.push_back({});
  out.push_back({{"Filters", Style::Title}});
  std::vector<std::pair<std::string, std::string>> filters;
  for (const auto &f : pipes::Catalogue()) {
    filters.emplace_back(f.usage, f.help);
  }
  pairs(filters);
  out.push_back({});
  out.push_back({{"How they read", Style::Title}});
  Wrapped("A table keeps its header, and an error is never filtered "
          "away. Patterns are POSIX regular "
          "expressions: basic for grep, extended for grep -E, match and "
          "except. Quote a pattern with spaces or a | in it: "
          "grep \"a | b\".",
          2, layout, &out);
  Wrapped("With --format json or yaml the filters see that text, line by "
          "line: grep finds the lines a value is on, not whole records. "
          "YAML puts one field on a line.",
          2, layout, &out);
  out.push_back({});
  out.push_back({{"In the pager", Style::Title}});
  pairs({
      {"j k, arrows", "A line down or up"},
      {"space b, PgDn PgUp", "A page down or up; d u half a page"},
      {"g G", "The top and the end"},
      {"/ ?", "Search forward or back; n N the next or previous match"},
      {"-S", "Cut long lines instead of wrapping; left and right scroll"},
      {"q, Ctrl-C", "Leave"},
  });
  out.push_back({});
  out.push_back({{"Long output", Style::Title}});
  pairs({
      {"pager", "Say how output longer than the screen is shown"},
      {"pager builtin", "In the CLI's own pager, as a locked shell is"},
      {"pager external", "Through $PAGER, as before; not when locked"},
      {"pager off", "Printed, however long"},
  });
  out.push_back({});
  out.push_back({{"Examples", Style::Title}});
  for (const auto *ex : {"show interfaces | grep up",
                         "show config | grep -i rule | less",
                         "show commits | head 5", "show leases | count"}) {
    out.push_back({{"  " + std::string(ex), Style::Command}});
  }
  return out;
}

auto Resolve(const CommandTree &tree, const std::vector<Group> &groups,
             const std::vector<std::string> &words, const Layout &layout)
    -> Answer {
  Answer a;
  if (words.empty()) {
    a.kind = Kind::Overview;
    a.lines = Overview(tree, groups, layout);
    return a;
  }
  auto matches = Matching(tree, words);
  if (matches.empty() && words.size() == 1 &&
      (words[0] == "pipes" || words[0] == "|")) {
    a.kind = Kind::Command;
    a.lines = PipesPage(layout);
    return a;
  }
  if (matches.empty() && words.size() == 1 && words[0] == "all") {
    a.kind = Kind::Index;
    return a;
  }

  if (matches.empty()) {
    a.kind = Kind::NoMatch;
    // How far the words do lead somewhere, and what could have come
    // next there.
    std::vector<std::string> good = words;
    std::vector<const CommandSpec *> under;
    while (!good.empty() && under.empty()) {
      good.pop_back();
      under = Matching(tree, good);
    }
    const std::string &wrong = words[good.size()];
    std::vector<std::string> next;
    for (const auto *s : under) {
      const auto parts = Words(s->path);
      if (parts.size() > good.size()) next.push_back(parts[good.size()]);
    }
    std::sort(next.begin(), next.end());
    next.erase(std::unique(next.begin(), next.end()), next.end());
    const auto near = fuzzy::Suggest(wrong, next);
    if (good.empty()) {
      a.message = std::format("no command starts with '{}'", wrong);
    } else {
      a.message = std::format("nothing under {} starts with '{}'",
                              Quoted(good), wrong);
    }
    if (!near.empty()) {
      auto meant = good;
      meant.push_back(near.front());
      a.hint = std::format("did you mean {}? ", Quoted(meant));
    }
    a.hint += good.empty()
                  ? "`help` alone shows where to start"
                  : std::format("`help {}` lists what there is",
                                Join(good));
    return a;
  }

  const CommandSpec *one = nullptr;
  const std::string typed = Join(words);
  for (const auto *s : matches) {
    if (s->path == typed) one = s;
  }
  if (one == nullptr && matches.size() == 1) one = matches.front();
  a.matches = matches;

  if (one != nullptr) {
    a.kind = Kind::Command;
    a.lines = CommandPage(*one, layout);
    std::erase(matches, one);
    if (!matches.empty()) {
      a.lines.push_back({});
      a.lines.push_back(
          {{std::format("Also starting with `{}`", one->path),
            Style::Title}});
      for (auto &l : Listing(matches, groups, layout)) {
        a.lines.push_back(std::move(l));
      }
    }
    return a;
  }

  a.kind = Kind::Listing;
  a.lines.push_back({{std::format("{} commands start with {}",
                                  matches.size(), Quoted(words)),
                      Style::Title}});
  a.lines.push_back({});
  for (auto &l : Listing(matches, groups, layout)) {
    a.lines.push_back(std::move(l));
  }
  a.lines.push_back({});
  a.lines.push_back(
      {{"`help <command>` shows one of them with its arguments.",
        Style::Plain}});
  return a;
}

auto PlainText(const std::vector<Line> &lines) -> std::string {
  std::string out;
  for (const auto &line : lines) {
    std::string text;
    for (const auto &span : line) text += span.text;
    while (!text.empty() && text.back() == ' ') text.pop_back();
    out += text;
    out += '\n';
  }
  return out;
}

auto Paint(const std::vector<Line> &lines, const render::Theme &theme,
           const render::TerminalCaps &caps) -> std::string {
  if (caps.force_plain || caps.colors == render::ColorDepth::None) {
    return PlainText(lines);
  }
  const std::string command = render::FgAnsi(theme.info);
  const std::string warn = render::FgAnsi(theme.warn);
  std::string out;
  for (const auto &line : lines) {
    for (std::size_t i = 0; i < line.size(); ++i) {
      const auto &span = line[i];
      // Padding at the end of a line is not worth an escape sequence.
      std::string text = span.text;
      if (i + 1 == line.size()) {
        while (!text.empty() && text.back() == ' ') text.pop_back();
      }
      switch (span.style) {
        case Style::Title:
          out += std::format("\x1b[1m{}\x1b[22m", text);
          break;
        case Style::Command:
          out += command.empty()
                     ? text
                     : std::format("{}{}\x1b[39m", command, text);
          break;
        case Style::Warn:
          out += warn.empty() ? text
                              : std::format("{}{}\x1b[39m", warn, text);
          break;
        case Style::Plain:
          out += text;
          break;
      }
    }
    out += '\n';
  }
  return out;
}

}  // namespace einheit::cli::help
