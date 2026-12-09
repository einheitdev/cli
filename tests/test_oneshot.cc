/// @file test_oneshot.cc
/// @brief RunOneshot tests against a fake daemon.
// Copyright (c) 2026 Einheit Networks

#include <fcntl.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "einheit/cli/adapter.h"
#include "einheit/cli/command_tree.h"
#include "einheit/cli/globals.h"
#include "einheit/cli/protocol/envelope.h"
#include "einheit/cli/render/line_marks.h"
#include "einheit/cli/render/table.h"
#include "einheit/cli/shell.h"
#include "einheit/cli/transport/zmq_local.h"

#include "tests/fake_daemon.h"

namespace einheit::cli::shell {
namespace {

class NoopAdapter : public ProductAdapter {
 public:
  auto Metadata() const -> ProductMetadata override {
    ProductMetadata m;
    m.prompt = "t";
    return m;
  }
  auto GetSchema() const -> const schema::Schema & override {
    return schema_;
  }
  auto ControlSocketPath() const -> std::string override { return ""; }
  auto EventSocketPath() const -> std::string override { return ""; }
  auto Commands() const -> std::vector<CommandSpec> override {
    CommandSpec c;
    c.path = "show status";
    c.wire_command = "show_status";
    return {c};
  }
  auto RenderResponse(const CommandSpec &, const protocol::Response &,
                      render::Renderer &renderer) const
      -> void override {
    if (!render_table_) return;
    render::Table t;
    render::AddColumn(t, "COMPONENT");
    render::AddColumn(t, "VERSION");
    render::AddRow(t, {render::Cell{"cli", render::Semantic::Emphasis},
                       render::Cell{"1.2.3", render::Semantic::Good}});
    render::RenderFormatted(t, renderer);
  }
  auto EventTopicsFor(const CommandSpec &) const
      -> std::vector<std::string> override {
    return {};
  }
  auto RenderEvent(const std::string &, const protocol::Event &,
                   render::Renderer &) const -> void override {}

  /// Render a small table through the format-aware path, the way a
  /// product's `show version` does.
  bool render_table_ = false;

 private:
  schema::Schema schema_;
};

auto BuildShell(const einheit::cli::testing::FakeDaemon &d,
                RoleGate role = RoleGate::AdminOnly,
                bool render_table = false)
    -> std::pair<Shell, bool> {
  Shell s;
  s.caller.role = role;
  s.caller.user = "test";
  auto adapter = std::make_unique<NoopAdapter>();
  adapter->render_table_ = render_table;
  if (auto r = RegisterGlobals(s.tree); !r) return {std::move(s), false};
  for (auto &spec : adapter->Commands()) {
    if (auto r = Register(s.tree, std::move(spec)); !r) {
      return {std::move(s), false};
    }
  }

  transport::ZmqLocalConfig cfg;
  cfg.control_endpoint = d.ControlEndpoint();
  cfg.event_endpoint = d.EventEndpoint();
  auto tx = transport::NewZmqLocalTransport(cfg);
  if (!tx) return {std::move(s), false};
  if (auto r = (*tx)->Connect(); !r) return {std::move(s), false};
  s.tx = std::move(*tx);
  s.adapter = std::move(adapter);
  return {std::move(s), true};
}

// Swap std::cout for a buffer for the lifetime of the object.
class CoutCapture {
 public:
  CoutCapture() : old_(std::cout.rdbuf(buf_.rdbuf())) {}
  ~CoutCapture() { std::cout.rdbuf(old_); }
  CoutCapture(const CoutCapture &) = delete;
  auto operator=(const CoutCapture &) -> CoutCapture & = delete;
  auto str() const -> std::string { return buf_.str(); }

 private:
  std::ostringstream buf_;
  std::streambuf *old_;
};

auto OkDaemon() -> einheit::cli::testing::FakeDaemon {
  return einheit::cli::testing::FakeDaemon(
      [](const protocol::Request &) {
        protocol::Response r;
        r.status = protocol::ResponseStatus::Ok;
        return r;
      });
}

// Caps of a one-shot whose stdout is a pipe, as DetectTerminal()
// reports them.
auto PipedCaps() -> render::TerminalCaps {
  render::TerminalCaps caps;
  caps.is_tty = false;
  caps.force_plain = true;
  caps.colors = render::ColorDepth::None;
  caps.unicode = true;
  return caps;
}

}  // namespace

TEST(RunOneshot, DispatchesAndReturnsResponse) {
  einheit::cli::testing::FakeDaemon daemon(
      [](const protocol::Request &req) {
        protocol::Response r;
        // RunOneshot sends a `describe` catalog handshake before the
        // real command; only assert on the dispatched verb.
        if (req.command != "describe") {
          EXPECT_EQ(req.command, "show_status");
        }
        r.status = protocol::ResponseStatus::Ok;
        return r;
      });

  auto [s, ok] = BuildShell(daemon);
  ASSERT_TRUE(ok);

  auto r = RunOneshot(s, {"show", "status"});
  ASSERT_TRUE(r.has_value()) << r.error().message;
  ASSERT_TRUE(r->response.has_value());
  EXPECT_EQ(r->response->status, protocol::ResponseStatus::Ok);
}

TEST(RunOneshot, RejectsConfigureSessionCommands) {
  einheit::cli::testing::FakeDaemon daemon(
      [](const protocol::Request &) { return protocol::Response{}; });
  auto [s, ok] = BuildShell(daemon);
  ASSERT_TRUE(ok);

  auto r = RunOneshot(s, {"commit"});
  EXPECT_FALSE(r.has_value());
}

TEST(RunOneshot, UnknownCommandSurfacesError) {
  einheit::cli::testing::FakeDaemon daemon(
      [](const protocol::Request &) { return protocol::Response{}; });
  auto [s, ok] = BuildShell(daemon);
  ASSERT_TRUE(ok);

  auto r = RunOneshot(s, {"bogus"});
  EXPECT_FALSE(r.has_value());
}

TEST(RunOneshot, LocalExitHandledInline) {
  einheit::cli::testing::FakeDaemon daemon(
      [](const protocol::Request &) { return protocol::Response{}; });
  auto [s, ok] = BuildShell(daemon);
  ASSERT_TRUE(ok);

  auto r = RunOneshot(s, {"exit"});
  ASSERT_TRUE(r.has_value());
  EXPECT_TRUE(r->handled_locally);
  EXPECT_TRUE(r->exit_shell);
  EXPECT_FALSE(r->response.has_value());
}

TEST(RunOneshot, JsonFormatEmitsParseableJson) {
  // `einheit-f --format json show version` printed a table: one-shot
  // built its renderer without the session's format.
  auto daemon = OkDaemon();
  auto [s, ok] = BuildShell(daemon, RoleGate::AdminOnly, true);
  ASSERT_TRUE(ok);
  s.format = render::OutputFormat::Json;
  s.caps = PipedCaps();

  std::string out;
  {
    CoutCapture cap;
    auto r = RunOneshot(s, {"show", "status"});
    ASSERT_TRUE(r.has_value()) << r.error().message;
    out = cap.str();
  }
  const auto j = nlohmann::json::parse(out, nullptr, false);
  ASSERT_FALSE(j.is_discarded()) << out;
  ASSERT_TRUE(j.is_array()) << out;
  ASSERT_EQ(j.size(), 1u) << out;
  EXPECT_EQ(j[0]["COMPONENT"], "cli");
  EXPECT_EQ(j[0]["VERSION"], "1.2.3");
}

TEST(RunOneshot, YamlFormatIsHonoured) {
  auto daemon = OkDaemon();
  auto [s, ok] = BuildShell(daemon, RoleGate::AdminOnly, true);
  ASSERT_TRUE(ok);
  s.format = render::OutputFormat::Yaml;
  s.caps = PipedCaps();

  CoutCapture cap;
  ASSERT_TRUE(RunOneshot(s, {"show", "status"}).has_value());
  EXPECT_NE(cap.str().find("COMPONENT: "), std::string::npos)
      << cap.str();
}

TEST(RunOneshot, PipedTableHasNoEscapesAndNoCarriageReturns) {
  // A script reading `einheit-f show version | ...` must not be handed
  // SGR codes or CRLF line endings.
  auto daemon = OkDaemon();
  auto [s, ok] = BuildShell(daemon, RoleGate::AdminOnly, true);
  ASSERT_TRUE(ok);
  s.caps = PipedCaps();

  CoutCapture cap;
  ASSERT_TRUE(RunOneshot(s, {"show", "status"}).has_value());
  const auto out = cap.str();
  EXPECT_NE(out.find("COMPONENT"), std::string::npos) << out;
  EXPECT_NE(out.find("1.2.3"), std::string::npos) << out;
  EXPECT_EQ(out.find('\x1b'), std::string::npos) << out;
  EXPECT_EQ(out.find('\r'), std::string::npos) << out;
}

// -- framework-local verbs in a one-shot invocation -------------------
//
// These used to fall straight through Dispatch: nothing printed, exit
// status 0. `einheit-f watch show leases` over SSH — the way an
// operator away from the box would use it — therefore looked like a
// network with nothing on it. A one-shot must either do the thing or
// say it cannot; it may never quietly do neither.

TEST(RunOneshot, InteractiveOnlyVerbsAreRefusedNotIgnored) {
  einheit::cli::testing::FakeDaemon daemon(
      [](const protocol::Request &) { return protocol::Response{}; });
  auto [s, ok] = BuildShell(daemon);
  ASSERT_TRUE(ok);

  for (const char *verb : {"history", "alias"}) {
    auto r = RunOneshot(s, {verb});
    ASSERT_FALSE(r.has_value())
        << verb << " silently did nothing and reported success";
    EXPECT_NE(r.error().message.find("interactive"),
              std::string::npos)
        << verb << ": " << r.error().message;
  }
}

// `help` is pure output, and what somebody who has not opened the
// shell yet asks first. It answered "`help` is an interactive shell
// command".
TEST(RunOneshot, HelpWorksWithoutAShell) {
  auto daemon = OkDaemon();
  auto [s, ok] = BuildShell(daemon);
  ASSERT_TRUE(ok);
  s.caps = PipedCaps();

  std::string overview;
  {
    CoutCapture cap;
    auto r = RunOneshot(s, {"help"});
    ASSERT_TRUE(r.has_value()) << r.error().message;
    EXPECT_TRUE(r->handled_locally);
    overview = cap.str();
  }
  EXPECT_NE(overview.find("Finding more"), std::string::npos) << overview;
  EXPECT_NE(overview.find("help <word>"), std::string::npos) << overview;
  EXPECT_EQ(overview.find('\x1b'), std::string::npos) << overview;

  std::string listing;
  {
    CoutCapture cap;
    ASSERT_TRUE(RunOneshot(s, {"help", "show"}).has_value());
    listing = cap.str();
  }
  EXPECT_NE(listing.find("start with `show`"), std::string::npos)
      << listing;
  EXPECT_NE(listing.find("show schema"), std::string::npos) << listing;

  std::string page;
  {
    CoutCapture cap;
    ASSERT_TRUE(RunOneshot(s, {"help", "show", "schema"}).has_value());
    page = cap.str();
  }
  EXPECT_TRUE(page.starts_with("show schema")) << page;

  auto none = RunOneshot(s, {"help", "shwo"});
  ASSERT_FALSE(none.has_value());
  EXPECT_NE(none.error().message.find("no command starts with 'shwo'"),
            std::string::npos)
      << none.error().message;
  EXPECT_NE(none.error().message.find("did you mean `show`?"),
            std::string::npos)
      << none.error().message;
}

// A script that asks for JSON gets rows, not prose.
TEST(RunOneshot, HelpInAMachineFormatIsTheIndexOfWhatMatched) {
  auto daemon = OkDaemon();
  auto [s, ok] = BuildShell(daemon);
  ASSERT_TRUE(ok);
  s.caps = PipedCaps();
  s.format = render::OutputFormat::Json;

  std::string out;
  {
    CoutCapture cap;
    ASSERT_TRUE(RunOneshot(s, {"help", "show", "sch"}).has_value());
    out = cap.str();
  }
  const auto j = nlohmann::json::parse(out, nullptr, false);
  ASSERT_TRUE(j.is_array()) << out;
  ASSERT_EQ(j.size(), 1u) << out;
  EXPECT_EQ(j[0]["command"], "show schema");
}

TEST(RunOneshot, WatchWithoutATopicFailsRatherThanHanging) {
  einheit::cli::testing::FakeDaemon daemon(
      [](const protocol::Request &) { return protocol::Response{}; });
  auto [s, ok] = BuildShell(daemon);
  ASSERT_TRUE(ok);

  // NoopAdapter declares no topics, so the watch has nothing to
  // subscribe to. The failure must reach the exit status.
  auto r = RunOneshot(s, {"watch", "show", "status", "1s"});
  ASSERT_FALSE(r.has_value());
  EXPECT_NE(r.error().message.find("no topics"), std::string::npos)
      << r.error().message;
}

TEST(RunOneshot, WatchNamesTheCommandItCannotFind) {
  einheit::cli::testing::FakeDaemon daemon(
      [](const protocol::Request &) { return protocol::Response{}; });
  auto [s, ok] = BuildShell(daemon);
  ASSERT_TRUE(ok);

  auto r = RunOneshot(s, {"watch", "show", "nonsense"});
  ASSERT_FALSE(r.has_value());
  EXPECT_NE(r.error().message.find("show nonsense"),
            std::string::npos)
      << r.error().message;
}

// -- output pipes -----------------------------------------------------
//
// The filters run in this process on what the command rendered, in a
// one-shot (`einheit-f show x '|' grep y`) as at the prompt.

auto Piped(Shell &s, std::vector<std::string> tokens)
    -> std::pair<std::string, std::string> {
  CoutCapture cap;
  auto r = RunOneshot(s, tokens);
  return {cap.str(), r ? std::string() : r.error().message};
}

TEST(RunOneshotPipes, GrepKeepsTheTableHeader) {
  auto daemon = OkDaemon();
  auto [s, ok] = BuildShell(daemon, RoleGate::AdminOnly, true);
  ASSERT_TRUE(ok);
  s.caps = PipedCaps();
  auto [hit, err] = Piped(s, {"show", "status", "|", "grep", "cli"});
  EXPECT_TRUE(err.empty()) << err;
  EXPECT_NE(hit.find("COMPONENT"), std::string::npos) << hit;
  EXPECT_NE(hit.find("1.2.3"), std::string::npos) << hit;

  auto [miss, err2] = Piped(s, {"show", "status", "|", "grep", "nope"});
  EXPECT_TRUE(err2.empty()) << err2;
  EXPECT_NE(miss.find("COMPONENT"), std::string::npos) << miss;
  EXPECT_EQ(miss.find("1.2.3"), std::string::npos) << miss;
  // The marks that told the filter which line was the header are
  // never shown.
  for (const auto &out : {hit, miss}) {
    EXPECT_EQ(out.find('\x1e'), std::string::npos);
    EXPECT_EQ(out.find('\x1f'), std::string::npos);
  }
}

TEST(RunOneshotPipes, CountAndChains) {
  auto daemon = OkDaemon();
  auto [s, ok] = BuildShell(daemon, RoleGate::AdminOnly, true);
  ASSERT_TRUE(ok);
  s.caps = PipedCaps();
  auto [out, err] = Piped(s, {"show", "status", "|", "count"});
  EXPECT_TRUE(err.empty()) << err;
  EXPECT_EQ(out, "1 row\n");
  auto [chain, err2] = Piped(
      s, {"show", "status", "|", "grep", "-v", "x", "|", "grep", "-c",
          "cli"});
  EXPECT_TRUE(err2.empty()) << err2;
  EXPECT_EQ(chain, "1\n");
}

TEST(RunOneshotPipes, WithoutATerminalLessPrints) {
  auto daemon = OkDaemon();
  auto [s, ok] = BuildShell(daemon, RoleGate::AdminOnly, true);
  ASSERT_TRUE(ok);
  s.caps = PipedCaps();
  auto [out, err] = Piped(s, {"show", "status", "|", "less"});
  EXPECT_TRUE(err.empty()) << err;
  EXPECT_NE(out.find("1.2.3"), std::string::npos) << out;
}

TEST(RunOneshotPipes, StructuredOutputIsFilteredLineByLine) {
  auto daemon = OkDaemon();
  auto [s, ok] = BuildShell(daemon, RoleGate::AdminOnly, true);
  ASSERT_TRUE(ok);
  s.caps = PipedCaps();
  s.format = render::OutputFormat::Yaml;
  auto [yaml, err] = Piped(s, {"show", "status", "|", "grep", "VERSION"});
  EXPECT_TRUE(err.empty()) << err;
  EXPECT_NE(yaml.find("VERSION: "), std::string::npos) << yaml;
  EXPECT_EQ(yaml.find("COMPONENT"), std::string::npos) << yaml;
  s.format = render::OutputFormat::Json;
  auto [json, err2] = Piped(s, {"show", "status", "|", "grep", "cli"});
  EXPECT_TRUE(err2.empty()) << err2;
  const auto j = nlohmann::json::parse(json, nullptr, false);
  EXPECT_FALSE(j.is_discarded()) << json;
}

TEST(RunOneshotPipes, ErrorsAreClear) {
  auto daemon = OkDaemon();
  auto [s, ok] = BuildShell(daemon, RoleGate::AdminOnly, true);
  ASSERT_TRUE(ok);
  s.caps = PipedCaps();
  const auto error_of = [&](std::vector<std::string> t) {
    return Piped(s, std::move(t)).second;
  };
  EXPECT_NE(error_of({"show", "status", "|", "frob"}).find("not a filter"),
            std::string::npos);
  EXPECT_NE(error_of({"show", "status", "|", "grep", "-E", "(x"})
                .find("( without its )"),
            std::string::npos);
  EXPECT_NE(error_of({"show", "status", "|", "less", "|", "grep", "x"})
                .find("goes last"),
            std::string::npos);
  EXPECT_NE(error_of({"show", "status", "|"}).find("nothing after"),
            std::string::npos);
  EXPECT_NE(error_of({"history", "explore", "|", "grep", "x"})
                .find("takes the whole terminal"),
            std::string::npos);
  EXPECT_NE(error_of({"watch", "show", "status", "|", "head"})
                .find("takes the whole terminal"),
            std::string::npos);
}

TEST(RunOneshotPipes, ALockedSessionHasThePipesAndNoFiles) {
  auto daemon = OkDaemon();
  auto [s, ok] = BuildShell(daemon, RoleGate::AdminOnly, true);
  ASSERT_TRUE(ok);
  s.caps = PipedCaps();
  s.locked = true;
  auto [out, err] = Piped(s, {"show", "status", "|", "grep", "cli"});
  EXPECT_TRUE(err.empty()) << err;
  EXPECT_NE(out.find("1.2.3"), std::string::npos) << out;
  for (const char *name : {"save", "tee"}) {
    auto [nothing, why] =
        Piped(s, {"show", "status", "|", name, "/tmp/x"});
    EXPECT_NE(why.find("never writes a file"), std::string::npos) << why;
    EXPECT_TRUE(nothing.empty()) << nothing;
  }
  auto [none, why] = Piped(s, {"show", "status", "|", "sh", "-c", "id"});
  EXPECT_NE(why.find("never as a program"), std::string::npos) << why;
}

// -- the pre-dispatch hook and the pipe -------------------------------
//
// A product's pre-dispatch hook runs commands of its own, and some of
// them cannot go through a pipe (f's `show log ... follow` never ends,
// so a pipe would never show what it caught). The hook can only refuse
// those if it can tell the line is piped, which it does by asking
// render::LineMarksOn(): the capture has to be on before the hook runs,
// at the prompt as in a one-shot.

/// What the hook saw: the command's path and whether a pipe captured.
using Seen = std::vector<std::pair<std::string, bool>>;

auto RecordingHook(Seen &seen)
    -> std::function<bool(Shell &, const ParsedCommand &)> {
  return [&seen](Shell &, const ParsedCommand &parsed) {
    seen.emplace_back(parsed.spec->path, render::LineMarksOn());
    return false;
  };
}

/// Sets an environment variable for its lifetime.
class ScopedEnv {
 public:
  ScopedEnv(const char *name, const std::string &value) : name_(name) {
    if (const char *old = std::getenv(name); old != nullptr) {
      old_ = old;
    }
    ::setenv(name, value.c_str(), 1);
  }
  ~ScopedEnv() {
    if (old_) {
      ::setenv(name_.c_str(), old_->c_str(), 1);
    } else {
      ::unsetenv(name_.c_str());
    }
  }
  ScopedEnv(const ScopedEnv &) = delete;
  auto operator=(const ScopedEnv &) -> ScopedEnv & = delete;

 private:
  std::string name_;
  std::optional<std::string> old_;
};

/// Run the interactive shell on `input` as its typed lines, with no
/// terminal (so it reads std::cin a line at a time) and a HOME and
/// history of its own.
/// @returns What it printed.
auto ShellOn(Shell &s, const std::string &input) -> std::string {
  const auto home = std::filesystem::temp_directory_path() /
                    ("einheit-test-shell-" + std::to_string(::getpid()));
  std::filesystem::create_directories(home);
  ScopedEnv home_env("HOME", home.string());
  ScopedEnv history_env("EINHEIT_HISTORY_DIR", (home / "history").string());
  // The line reader asks whether fd 0 is a terminal; under a person's
  // `ctest` it may be one.
  const int saved_stdin = ::dup(STDIN_FILENO);
  const int null_fd = ::open("/dev/null", O_RDONLY);
  ::dup2(null_fd, STDIN_FILENO);
  ::close(null_fd);
  std::istringstream lines(input);
  std::streambuf *const saved_cin = std::cin.rdbuf(lines.rdbuf());
  std::string out;
  {
    CoutCapture cap;
    (void)RunShell(s);
    out = cap.str();
  }
  std::cin.rdbuf(saved_cin);
  ::dup2(saved_stdin, STDIN_FILENO);
  ::close(saved_stdin);
  std::filesystem::remove_all(home);
  return out;
}

TEST(PreDispatchHook, SeesThePipeInAOneShot) {
  auto daemon = OkDaemon();
  auto [s, ok] = BuildShell(daemon, RoleGate::AdminOnly, true);
  ASSERT_TRUE(ok);
  s.caps = PipedCaps();
  Seen seen;
  s.pre_dispatch = RecordingHook(seen);
  auto [out, err] = Piped(s, {"show", "status", "|", "grep", "cli"});
  EXPECT_TRUE(err.empty()) << err;
  const auto err2 = Piped(s, {"show", "status"}).second;
  EXPECT_TRUE(err2.empty()) << err2;
  ASSERT_EQ(seen.size(), 2U);
  EXPECT_EQ(seen[0], std::make_pair(std::string("show status"), true));
  EXPECT_EQ(seen[1], std::make_pair(std::string("show status"), false));
  EXPECT_FALSE(render::LineMarksOn());
}

TEST(PreDispatchHook, SeesThePipeAtThePrompt) {
  auto daemon = OkDaemon();
  auto [s, ok] = BuildShell(daemon, RoleGate::AdminOnly, true);
  ASSERT_TRUE(ok);
  s.caps = PipedCaps();
  Seen seen;
  s.pre_dispatch = RecordingHook(seen);
  const auto out =
      ShellOn(s, "show status | grep cli\nshow status\nexit\n");
  ASSERT_GE(seen.size(), 2U) << out;
  EXPECT_EQ(seen[0], std::make_pair(std::string("show status"), true))
      << out;
  EXPECT_EQ(seen[1], std::make_pair(std::string("show status"), false))
      << out;
  // And the pipe still showed what the command printed.
  EXPECT_NE(out.find("1.2.3"), std::string::npos) << out;
  EXPECT_FALSE(render::LineMarksOn());
}

}  // namespace einheit::cli::shell
