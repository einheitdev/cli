# einheit-cli

Shared C++ framework for every Einheit Networks product CLI.

One framework, one wire protocol, many product adapters.

Licensed under the MIT License — see [LICENSE](LICENSE).

## Build

```bash
sudo apt install -y libzmq3-dev libsodium-dev libyaml-cpp-dev \
  libreadline-dev pkg-config cmake ninja-build clang

cmake --preset default
cmake --build build --parallel
ctest --preset default
```

## Layout

- Framework core lives under `include/einheit/cli/` and `src/`.
- Each product adapter is a self-contained subdirectory under
  `adapters/` that links against `einheit_cli`.
- The top-level `einheit` binary is assembled in
  `binaries/einheit/src/main.cc`.

## Output pipes

Every command's output can be filtered or paged at the prompt: `<command> | grep [-i] [-v] [-E] [-c] <pattern>`, `| head [<n>]`, `| tail [<n>]`, `| count`, `| less [-S]`, `| more [-S]`, chained. The filters run in the CLI on the rendered text, so a `--locked` session has them too; a table keeps its header and an error is never filtered away. `help pipes` at the prompt lists them, and `pager builtin|external|off` says how long output is shown. See `include/einheit/cli/pipes.h` and `include/einheit/cli/pager_view.h`.

## Completing argument values

Tab completes command words and schema paths on its own. For an argument's values, a product has two hooks:

- `ArgSpec::choices`: a fixed list, offered for the argument at its position (`set log level <level>` with `debug`, `info`, `warning`, `err`). For a variadic command the last argument's choices are offered again for every further word.
- `ProductAdapter::CompleteArg(spec, args, partial)`: values that depend on the box, asked when Tab is pressed. `spec` is the command (the longest registered path the line starts with), `args` the words typed after its path, `partial` the word being typed. Named arguments are the product's to read from `args`: for `show log fd priority <Tab>` it gets `{"fd", "priority"}` and can offer the priorities. Keep it cheap; it runs on a key press.

The framework merges both, keeps what starts with `partial`, and sorts them (`ArgCompletions` in `include/einheit/cli/command_tree.h`). They are offered beside any command words that can also follow, and `?` lists them too.

See `CLAUDE.md` for conventions and `EINHEIT_CLI_FRAMEWORK.md` for
the design spec.
