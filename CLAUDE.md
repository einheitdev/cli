# CLAUDE.md

Guidance for Claude Code working in this repository.

## Project overview

`einheit-cli` is the shared C++ CLI framework every Einheit Networks
product's command-line interface links against. See the full design
in `EINHEIT_CLI_FRAMEWORK.md` (in the project parent).

The framework is a protocol client. Each product daemon owns config
state, commit lifecycle, and audit logging; the CLI sends requests
over ZMQ and renders responses.

## Build

```bash
cmake --preset default        # Ninja, Release
cmake --build build --parallel

# Debug
cmake --preset debug
cmake --build build-debug --parallel

# Tests
ctest --preset default
```

System dependencies (install before `cmake`):

```bash
sudo apt install -y \
  libzmq3-dev libsodium-dev libyaml-cpp-dev \
  libreadline-dev pkg-config cmake ninja-build clang
```

FetchContent pulls: cppzmq, msgpack-cxx, FTXUI, spdlog, CLI11,
GoogleTest.

## Layout

- `include/einheit/cli/` — public framework headers
  - `protocol/envelope.h` — `Request` / `Response` / `Event`
  - `protocol/msgpack_codec.h` — codec free functions
  - `transport/transport.h` — abstract `Transport`
  - `transport/zmq_local.h` — `ipc://` + SO_PEERCRED
  - `transport/zmq_remote.h` — `tcp://` + CurveZMQ (Phase 4)
  - `render/terminal_caps.h`, `render/table.h` — semantic cells
  - `schema.h`, `command_tree.h`, `adapter.h` — schema / dispatch
  - `shell.h`, `history.h`, `aliases.h`, `auth.h`, `audit.h`
  - `help.h` — what `help` says, as pure functions of the command tree: the one-screen overview (groups from `ProductAdapter::HelpGroups()`, commands from `CommandSpec::group` / `overview`), `help <word>` listings, the per-command page, and the suggestion for a word nothing starts with. `render/theme.h` `kMutedXterm` is the only grey muted text may use; never ANSI colour 8
  - `history.h` — the per-user journal: durable append, the commit join, redaction at capture. `redact.h` decides what is secret; `history_explorer.h` is the full-screen browser over it (pure model + a thin FTXUI drawing).
  - `confd/commit_reply.h` — the ONE place that knows how a commit id travels on the wire, writer and reader together
  - `confd/configure_reply.h` — the same for a `configure` reply: the session id is the FIRST LINE, and a takeover's displaced holder / stash name travel on the lines after it
  - `confd/edit_lock.h` — the durable configure-mode lock. Liveness is asked of the CLIENT (pid + start ticks + host), three-valued, because a daemon-hosted confd's own pid is alive by definition. Design note: `docs/EDIT_LOCK.md`
  - `pipes.h` — output filters after any command (`show x | grep up | less`): splitting a line at its unquoted `|`, checking each filter, applying it to the captured text. Pure; the shell's `PipeCapture` (src/shell.cc) does the capturing. `render/line_marks.h` is how a filter knows a table's header and an error from data: the renderer marks those lines while a pipe captures, and only then
  - `pager_view.h` — the built-in pager (`| less`, and long output in a locked session or after `pager builtin`): pure model + a thin FTXUI drawing, like `history_explorer.h`. `CommandSpec::interactive` marks a command whose output cannot be piped
  - `render/no_cursor_query.h`: wrap a full-screen FTXUI loop in `ScopedNoCursorQuery` so it neither asks the terminal for its cursor shape nor sets one on the way out: a late answer is typed at the prompt as `1$r1 q` (a web terminal replaying its scrollback answers again). The pager and `history explore` use it; so should a product's own full-screen view
  - `editor.h` — which editor an operator gets. Per-user preference at `~/.einheit/editor.yaml`, beside `theme.yaml`/`aliases.yaml`; every list it produces is probed, never shipped
  - `error.h` — `Error<E>` template paired with `std::expected`
- `src/` — implementations mirror headers
- `adapters/example/` — copy/paste template for product adapters
- `binaries/einheit/src/main.cc` — appliance entry point
- `tests/` — GoogleTest; each `test_*.cc` is its own executable
- `cmake/` — sub-library definitions + third-party fetches

## Code conventions

- **C++23**, Google Style Guide, 80-char lines, 2-space indent.
- `clang` (not gcc) selected in `CMakeLists.txt:5-19`.
- **Trailing return types** on every function:
  `auto Foo() -> std::expected<T, Error<E>>`.
- **Data-oriented**: plain structs for data; free functions operate
  on references. Only `Transport` and `ProductAdapter` have virtuals
  (they define cross-module contracts).
- **Error handling**: `std::expected<T, Error<E>>` everywhere.
  Declare a module-local `enum class FooError` and pair with `Error<>`.
- **Namespaces**: `einheit::cli::`, `einheit::cli::protocol::`,
  `einheit::cli::transport::`, `einheit::cli::render::`,
  `einheit::cli::schema::`, `einheit::cli::shell::`,
  `einheit::cli::auth::`, `einheit::cli::audit::`. Adapters use
  `einheit::adapters::<name>::`.
- **Doxygen**: `/// @file`, `/// @brief`, `///` on every public
  header member. Use `///`, never `/** */`.
- Include guards: `INCLUDE_EINHEIT_CLI_<MODULE>_<FILE>_H_`.

## Testing

- Every new module gets a `tests/test_<module>.cc` executable.
- Round-trip tests for codecs, golden-file tests for rendering,
  fake-daemon fixture tests for end-to-end CLI/daemon flows.
- Use `--color=never --width=80 --ascii` for deterministic golden
  files.
- **Terminal behaviour needs a terminal.** `tests/pty/ptycli.py` runs a real binary on a pseudo-terminal; `tests/pty/suite_history.py` covers Ctrl-R, the prefix-filtered arrows, the completion menu and the full-screen explorer, and runs under `ctest` as `PtyHistory`. Products point the same driver at their own binary (see `f/tests/pty/suite_shell.py`). Anything a unit test can reach it should reach; everything else went untested until this existed.
- `tests/pty/suite_edit_lock.py` (ctest `PtyEditLock`) covers the edit lock's central claim, which is about what happens when a session's PROCESS goes away — a real shell is killed with SIGKILL and the next `configure` has to get the box back without anyone losing work. `f/tests/pty/suite_editor.py` (ctest `PtyEditor`) is the product half: an editor that takes the terminal, a first-use prompt, validate-on-save, and a lock inspected from a second process while the first is blocked inside the editor.
- `tests/pty/suite_pipes.py` (ctest `PtyPipes`) covers the pipes and the built-in pager at a terminal: completion after a `|`, the pager taking the screen and giving it back, `/` search, Ctrl-C inside it, and a locked shell's auto-paging.
- `tests/pty/vacuity_history.py` is the mutation sweep for that surface: it plants each defect the design argues against, rebuilds, and requires the named test to go RED. Three-valued (discriminating / vacuous / unrunnable).

## Build anti-patterns

- **Never FetchContent libzmq** — use `libzmq3-dev`. Source builds
  explode compile time and cause CMake export conflicts.
- **libsodium stays system** — operators want crypto primitives
  patched by the OS distribution, not frozen at build time.
- **Compiler selection must be before `project()`**
  (`CMakeLists.txt:5-19`). Setting `CMAKE_CXX_COMPILER` after
  `project()` breaks toolchain detection.
- **No `// removed` comments, no unused `_foo` renames.** If code is
  gone, delete it.

## Phases

Phase 1 — protocol + framework core + one adapter. Current state.

Phase 2 — add HD, F adapters.
Phase 3 — `commit confirmed N`, `watch`, `logs --follow`, roles.
Phase 4 — remote CurveZMQ transport (`transport/zmq_remote.cc`).
Phase 5 — external auth, SIEM, commit signing.
