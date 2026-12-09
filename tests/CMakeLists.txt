include(GoogleTest)

function(einheit_add_test name)
  add_executable(${name} ${name}.cc)
  target_include_directories(${name} PRIVATE ${PROJECT_SOURCE_DIR})
  target_link_libraries(${name}
    PRIVATE
      einheit_cli
      GTest::gtest
      GTest::gtest_main
  )
  gtest_discover_tests(${name})
endfunction()

einheit_add_test(test_envelope_roundtrip)
einheit_add_test(test_command_tree)
einheit_add_test(test_terminal_caps)
einheit_add_test(test_schema)
einheit_add_test(test_transport_integration)
einheit_add_test(test_globals)
einheit_add_test(test_session_lifecycle)
einheit_add_test(test_engine)
einheit_add_test(test_confd_runtime)
einheit_add_test(test_confd_transports)
einheit_add_test(test_confd_persistence)
einheit_add_test(test_confd_confirm)
einheit_add_test(test_confd_health)
einheit_add_test(test_confd_boot_apply)
einheit_add_test(test_confd_boot_report)
einheit_add_test(test_confd_durable_write)
einheit_add_test(test_confd_edit_lock)
einheit_add_test(test_confd_config_file)
einheit_add_test(test_table_render)
einheit_add_test(test_sparkline)
einheit_add_test(test_oneshot)
# Parses the one-shot output to prove `--format json` yields JSON.
target_link_libraries(test_oneshot PRIVATE nlohmann_json::nlohmann_json)
einheit_add_test(test_fuzzy)
einheit_add_test(test_auth)
einheit_add_test(test_history_aliases)
einheit_add_test(test_history)
einheit_add_test(test_redact)
einheit_add_test(test_history_explorer)
einheit_add_test(test_commit_join)
einheit_add_test(test_configure_reply)
einheit_add_test(test_watch)
einheit_add_test(test_net_parse)
einheit_add_test(test_codec_resilience)
einheit_add_test(test_target_config)
einheit_add_test(test_help)
einheit_add_test(test_hint_style)
einheit_add_test(test_curve_keys)
einheit_add_test(test_completions)
einheit_add_test(test_null_schema)
einheit_add_test(test_no_throw)
einheit_add_test(test_signals)
einheit_add_test(test_supervisor)
einheit_add_test(test_transport_faults)
einheit_add_test(test_input_fuzz)
einheit_add_test(test_workstation_state)
einheit_add_test(test_shell_escape)
einheit_add_test(test_locked_policy)
einheit_add_test(test_format_output)
einheit_add_test(test_learning_daemon)
einheit_add_test(test_theme)
einheit_add_test(test_theme_roles)
einheit_add_test(test_editor)
einheit_add_test(test_config_tree)
einheit_add_test(test_exerciser)
einheit_add_test(test_lifecycle_fuzz)
einheit_add_test(test_docs)
einheit_add_test(test_pipes)
einheit_add_test(test_pager_view)
einheit_add_test(test_no_cursor_query)

# --locked mode coverage — links the example adapter so the
# dispatch tests can register globals against a real adapter tree.
add_executable(test_locked_mode test_locked_mode.cc)
target_include_directories(test_locked_mode
  PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(test_locked_mode
  PRIVATE einheit_cli einheit_adapter_example
          GTest::gtest GTest::gtest_main)
gtest_discover_tests(test_locked_mode)

# End-to-end integration test: builds a tiny daemon binary and
# drives the real einheit binary against it.
add_subdirectory(integ)

# Adapter contract test links the shipped example adapter to assert
# the template stays well-formed.
add_executable(test_adapter_contract test_adapter_contract.cc)
target_include_directories(test_adapter_contract
  PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(test_adapter_contract
  PRIVATE einheit_cli einheit_adapter_example
          GTest::gtest GTest::gtest_main)
gtest_discover_tests(test_adapter_contract)

# hd-relay adapter — the canonical einheit protocol consumer.
add_executable(test_hd_relay_adapter test_hd_relay_adapter.cc)
target_include_directories(test_hd_relay_adapter
  PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(test_hd_relay_adapter
  PRIVATE einheit_cli einheit_adapter_hd_relay
          GTest::gtest GTest::gtest_main)
gtest_discover_tests(test_hd_relay_adapter)

# takt adapter contract test.
add_executable(test_takt_adapter test_takt_adapter.cc)
target_include_directories(test_takt_adapter
  PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(test_takt_adapter
  PRIVATE einheit_cli einheit_adapter_takt
          GTest::gtest GTest::gtest_main)
gtest_discover_tests(test_takt_adapter)

# Remote transport test links in the Curve-enabled fake daemon.
add_executable(test_remote_transport
  test_remote_transport.cc
  fake_curve_daemon.cc
)
target_include_directories(test_remote_transport
  PRIVATE ${PROJECT_SOURCE_DIR})
target_link_libraries(test_remote_transport
  PRIVATE einheit_cli GTest::gtest GTest::gtest_main)
gtest_discover_tests(test_remote_transport)

# PTY suite. Drives the real `einheit` binary on a pseudo-terminal —
# the only way to reach Ctrl-R, the arrow keys, the completion menu
# and the full-screen explorer. Registered here so a change that
# breaks the terminal surface fails `ctest` rather than waiting for
# someone to walk a box.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_FOUND AND TARGET einheit)
  add_test(NAME PtyHistory
    COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/pty/suite_history.py
            $<TARGET_FILE:einheit>)
  set_tests_properties(PtyHistory PROPERTIES TIMEOUT 300)
  # The edit lock's central claim is about what happens when a
  # session's PROCESS goes away, and there is no way to put that
  # without a real process to kill.
  add_test(NAME PtyEditLock
    COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/pty/suite_edit_lock.py
            $<TARGET_FILE:einheit>)
  set_tests_properties(PtyEditLock PROPERTIES TIMEOUT 300)
  # Output pipes and the built-in pager: a key press after a `|`, a
  # pager that takes the screen and gives it back, Ctrl-C inside it.
  # A product's pre-dispatch hook has to see that its line is piped,
  # at the prompt as in a one-shot; `einheit` has no hook, so the suite
  # drives this shell for that.
  add_executable(einheit_hook_shell pty/hook_shell.cc)
  target_include_directories(einheit_hook_shell
    PRIVATE ${PROJECT_SOURCE_DIR})
  target_link_libraries(einheit_hook_shell PRIVATE einheit_cli)
  add_test(NAME PtyPipes
    COMMAND ${Python3_EXECUTABLE}
            ${CMAKE_CURRENT_SOURCE_DIR}/pty/suite_pipes.py
            $<TARGET_FILE:einheit>
            $<TARGET_FILE:einheit_hook_shell>)
  set_tests_properties(PtyPipes PROPERTIES TIMEOUT 300)
  # RUN_SERIAL, and not as a convenience. Both suites drive real
  # terminals and decide when a command has finished by watching for
  # the prompt within a timeout; under a loaded `ctest -j` they read
  # too early and report failures that are the scheduler's, not the
  # product's. A suite that fails when the machine is busy is a suite
  # people learn to ignore.
  set_tests_properties(PtyHistory PtyEditLock PtyPipes
                       PROPERTIES RUN_SERIAL TRUE)
endif()
