/// @file hook_shell.cc
/// @brief A shell whose product has a pre-dispatch hook, for PtyPipes.
// Copyright (c) 2026 Einheit Networks
///
/// A product's pre-dispatch hook runs commands of its own before the
/// shell dispatches them, and has to be able to tell whether the line
/// is piped (render::LineMarksOn()) to refuse what a pipe cannot show.
/// `einheit` has no hook, so the terminal suite drives this instead.
/// Its one command, `probe`, is the hook's: it prints whether a pipe
/// was capturing when the hook ran.
///
///   einheit_hook_shell            the interactive shell
///   einheit_hook_shell probe ...  one-shot, `'|'` for a pipe

#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "einheit/cli/adapter.h"
#include "einheit/cli/command_tree.h"
#include "einheit/cli/globals.h"
#include "einheit/cli/protocol/envelope.h"
#include "einheit/cli/render/line_marks.h"
#include "einheit/cli/render/terminal_caps.h"
#include "einheit/cli/schema.h"
#include "einheit/cli/shell.h"
#include "einheit/cli/transport/inproc.h"

namespace {

using einheit::cli::CommandSpec;
using einheit::cli::ProductAdapter;
using einheit::cli::ProductMetadata;
namespace protocol = einheit::cli::protocol;
namespace render = einheit::cli::render;
namespace schema = einheit::cli::schema;

class HookAdapter : public ProductAdapter {
 public:
  auto Metadata() const -> ProductMetadata override {
    ProductMetadata m;
    m.id = "hook";
    m.prompt = "hook";
    return m;
  }
  auto GetSchema() const -> const schema::Schema & override {
    return schema_;
  }
  auto ControlSocketPath() const -> std::string override { return ""; }
  auto EventSocketPath() const -> std::string override { return ""; }
  auto Commands() const -> std::vector<CommandSpec> override {
    CommandSpec c;
    c.path = "probe";
    c.wire_command = "probe";
    c.help = "say whether a pipe captures when the hook runs";
    return {c};
  }
  auto RenderResponse(const CommandSpec &, const protocol::Response &,
                      render::Renderer &) const -> void override {}
  auto EventTopicsFor(const CommandSpec &) const
      -> std::vector<std::string> override {
    return {};
  }
  auto RenderEvent(const std::string &, const protocol::Event &,
                   render::Renderer &) const -> void override {}

 private:
  schema::Schema schema_;
};

}  // namespace

auto main(int argc, char **argv) -> int {
  using einheit::cli::ParsedCommand;
  using einheit::cli::RoleGate;
  namespace shell = einheit::cli::shell;
  namespace transport = einheit::cli::transport;
  shell::Shell s;
  s.caps = render::DetectTerminal();
  s.caller.user = "hook";
  s.caller.role = RoleGate::AdminOnly;
  auto adapter = std::make_unique<HookAdapter>();
  (void)einheit::cli::RegisterGlobals(s.tree);
  for (auto &spec : adapter->Commands()) {
    (void)einheit::cli::Register(s.tree, std::move(spec));
  }
  s.adapter = std::move(adapter);
  auto tx = transport::NewInProcTransport([](const protocol::Request &) {
    protocol::Response r;
    r.status = protocol::ResponseStatus::Ok;
    return r;
  });
  if (!tx->Connect()) return 1;
  s.tx = std::move(tx);
  s.pre_dispatch = [](shell::Shell &, const ParsedCommand &parsed) {
    if (parsed.spec->path != "probe") return false;
    std::cout << (render::LineMarksOn() ? "probe: piped\n"
                                        : "probe: not piped\n");
    return true;
  };

  if (argc > 1) {
    const std::vector<std::string> tokens(argv + 1, argv + argc);
    auto r = shell::RunOneshot(s, tokens);
    if (!r) {
      std::cerr << "oneshot: " << r.error().message << "\n";
      return 1;
    }
    return 0;
  }
  auto rc = shell::RunShell(s);
  if (!rc) {
    std::cerr << "shell: " << rc.error().message << "\n";
    return 1;
  }
  return 0;
}
