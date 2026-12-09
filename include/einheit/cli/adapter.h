/// @file adapter.h
/// @brief ProductAdapter — the contract every product plugs into.
///
/// An adapter is a thin, declarative object: metadata, schema,
/// commands, renderers. No business logic; that lives in the
/// product's daemon. The framework owns the shell, transport,
/// dispatch, and rendering primitives.
// Copyright (c) 2026 Einheit Networks

#ifndef INCLUDE_EINHEIT_CLI_ADAPTER_H_
#define INCLUDE_EINHEIT_CLI_ADAPTER_H_

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "einheit/cli/command_tree.h"
#include "einheit/cli/help.h"
#include "einheit/cli/history_explorer.h"
#include "einheit/cli/protocol/envelope.h"
#include "einheit/cli/schema.h"

namespace einheit::cli {

namespace render { class Renderer; }

/// Static metadata declared by each adapter.
struct ProductMetadata {
  /// Short product identifier ("g-gateway", "hd-relay").
  std::string id;
  /// Display name shown in banners and help.
  std::string display_name;
  /// Adapter version string.
  std::string version;
  /// Banner text shown on shell entry.
  std::string banner;
  /// Prompt string fragment used in command mode.
  std::string prompt;
};

/// CLI-side contract between framework and product. See the framework
/// spec for the daemon-side counterpart.
class ProductAdapter {
 public:
  virtual ~ProductAdapter() = default;

  /// Static product metadata.
  virtual auto Metadata() const -> ProductMetadata = 0;

  /// The loaded config schema.
  virtual auto GetSchema() const -> const schema::Schema & = 0;

  /// ZMQ control endpoint for the daemon.
  /// Typically "ipc:///var/run/einheit/<product>.ctl".
  virtual auto ControlSocketPath() const -> std::string = 0;

  /// ZMQ event endpoint for the daemon.
  /// Typically "ipc:///var/run/einheit/<product>.pub".
  virtual auto EventSocketPath() const -> std::string = 0;

  /// Commands this adapter contributes to the tree.
  virtual auto Commands() const -> std::vector<CommandSpec> = 0;

  /// The groups `help` with no argument shows, in order, for the
  /// commands that name one in `CommandSpec::group` and carry an
  /// `overview` rank. The default is none, and `help` then lists the
  /// first words of the tree with how many commands each has.
  /// @returns The product's help groups.
  virtual auto HelpGroups() const -> std::vector<help::Group> {
    return {};
  }

  /// Which verbs the history explorer may use to reach this
  /// product's commit records, and how to read the listing they
  /// return. The default is confd's own surface, which is right for
  /// every product that registers the config globals unchanged; a
  /// product that renames or reshapes them overrides it rather than
  /// leaving the browser to send verbs its daemon does not have.
  /// @returns The product's commit surface.
  virtual auto GetCommitSurface() const -> explorer::CommitSurface {
    return {};
  }

  /// Values Tab offers for an argument that depend on the box: the
  /// units `show log` can read, the interfaces there are. Asked at
  /// the moment Tab is pressed, so keep it cheap (no daemon round trip
  /// that can hang a key press). The framework adds the argument's own
  /// ArgSpec::choices and keeps only what starts with `partial`.
  /// @param spec The command being typed.
  /// @param args The words typed after its path, before the cursor
  ///   (`show log fd priority` gives `fd`, `priority`).
  /// @param partial The word being typed.
  /// @returns Candidates; the default is none.
  virtual auto CompleteArg(const CommandSpec &spec,
                           const std::vector<std::string> &args,
                           std::string_view partial) const
      -> std::vector<std::string> {
    (void)spec;
    (void)args;
    (void)partial;
    return {};
  }

  /// Render a Response for a command. Adapter decodes the MessagePack
  /// `data` blob and writes output via the renderer.
  virtual auto RenderResponse(const CommandSpec &cmd,
                              const protocol::Response &response,
                              render::Renderer &renderer) const
      -> void = 0;

  /// Event topics a command (like `watch show tunnels`) needs.
  virtual auto EventTopicsFor(const CommandSpec &cmd) const
      -> std::vector<std::string> = 0;

  /// Incremental render for an event delivered on a subscribed topic.
  virtual auto RenderEvent(const std::string &topic,
                           const protocol::Event &event,
                           render::Renderer &renderer) const
      -> void = 0;
};

}  // namespace einheit::cli

#endif  // INCLUDE_EINHEIT_CLI_ADAPTER_H_
