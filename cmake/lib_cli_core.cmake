# libcli_core — schema, command tree, shell, auth/audit, history,
# aliases. The headline framework target adapters and binaries link
# against.

set(_cli_core_sources
  src/schema.cc
  src/command_tree.cc
  src/globals.cc
  src/session.cc
  src/engine.cc
  src/confd/runtime.cc
  src/confd/memory_backend.cc
  src/confd/store.cc
  src/confd/health.cc
  src/confd/durable_write.cc
  src/confd/commit_reply.cc
  src/confd/configure_reply.cc
  src/confd/boot_report.cc
  src/confd/edit_lock.cc
  src/confd/config_file.cc
  src/confd/exerciser.cc
  src/docs.cc
  src/shell.cc
  src/watch.cc
  src/shell_escape.cc
  src/auth.cc
  src/audit.cc
  src/adapter_contract.cc
  src/fuzzy.cc
  src/help.cc
  src/net_parse.cc
  src/target_config.cc
  src/workstation_state.cc
  src/history.cc
  src/history_explorer.cc
  src/redact.cc
  src/aliases.cc
  src/editor.cc
  src/line_reader.cc
  src/locked_sandbox.cc
  src/locked_policy.cc
  src/pipes.cc
  src/pager_view.cc
  src/signals.cc
  src/supervisor.cc
)
# The confd ZMQ server, CurveZMQ keys, and the learning daemon sit
# on libzmq/libsodium — dropped for EINHEIT_NO_ZMQ consumers.
if(NOT EINHEIT_NO_ZMQ)
  list(APPEND _cli_core_sources
    src/confd/zmq_server.cc
    src/curve_keys.cc
    src/learning_daemon.cc
  )
endif()

add_library(cli_core_obj OBJECT
  ${_cli_core_sources}
)

target_include_directories(cli_core_obj
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

target_link_libraries(cli_core_obj
  PUBLIC
    cli_protocol
    cli_transport
    cli_render
    yaml-cpp::yaml-cpp
    spdlog::spdlog
    CLI11::CLI11
    replxx::replxx
    ftxui::component
)

add_library(einheit_cli STATIC
  $<TARGET_OBJECTS:cli_core_obj>
)

target_include_directories(einheit_cli
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

target_link_libraries(einheit_cli
  PUBLIC
    cli_protocol
    cli_transport
    cli_render
    yaml-cpp::yaml-cpp
    spdlog::spdlog
    CLI11::CLI11
    replxx::replxx
    ftxui::component
)
