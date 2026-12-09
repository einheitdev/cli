#!/usr/bin/env python3
"""PTY suite for output pipes and the built-in pager.

`show schema | grep host` is typed at a terminal, the completion after
a `|` is a key press, and `| less` takes the screen over and gives it
back. None of that is reachable from a unit test, which covers the
parser, the filters and the pager's model; this covers the terminal.

The binary is `einheit --confd`, a shell with a real config runtime in
the same process, so `show schema` has a table to filter.

  suite_pipes.py [path-to-einheit [path-to-einheit_hook_shell]]
"""
import os
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ptycli import Cli, main, plain  # noqa: E402

BINARY = "build/einheit"
# A shell whose product has a pre-dispatch hook (hook_shell.cc).
HOOK_BINARY = "build/tests/einheit_hook_shell"

# Switching to the alternate screen is what a full-screen pager does
# first, and switching back is what it does last.
ALT_ON = "\x1b[?1049h"
ALT_OFF = "\x1b[?1049l"
# FTXUI asks the terminal for its cursor shape (DECRQSS) and sets one on
# the way out. A full-screen view of the framework writes neither: the
# answer would be typed at the prompt (render/no_cursor_query.h).
CURSOR_QUERY = "\x1bP$q q\x1b\\"
CURSOR_RESTORE = "\x1b[1 q"


def _shell(args=(), **kw):
  return Cli(BINARY, args=["--confd"] + list(args), **kw)


def grep_keeps_the_header_and_filters_the_rows(s):
  cli = _shell()
  try:
    out = plain(cli.run("show schema | grep -i host"))
    s.check("the header survives the filter", "path" in out and
            "type" in out, out)
    s.check("the matching row is there", "hostname" in out, out)
    s.check("a row that does not match is gone", "unlock_code" not in out,
            out)
    none = plain(cli.run("show schema | grep nothing-matches-this"))
    s.check("no match is still a table with its header", "path" in none,
            none)
    s.check("and no rows", "hostname" not in none, none)
    out = plain(cli.run("show schema | count"))
    s.check("count counts rows, not the header", "9 rows" in out, out)
    out = plain(cli.run("show schema | grep -v port | head 2 | count"))
    s.check("filters chain", "2 rows" in out, out)
  finally:
    cli.close()


def a_quoted_bar_is_part_of_the_pattern(s):
  cli = _shell()
  try:
    out = plain(cli.run('show schema | grep -E "hostname|vlan"'))
    s.check("an extended pattern with | inside quotes",
            "hostname" in out and "vlan" in out, out)
    s.check("and nothing else", "unlock_code" not in out, out)
  finally:
    cli.close()


def errors_say_what_is_wrong(s):
  cli = _shell()
  try:
    out = plain(cli.run("show schema | frob"))
    s.check("an unknown filter is named", "not a filter" in out, out)
    out = plain(cli.run("show schema | save /tmp/x"))
    s.check("nothing after a | writes a file", "never writes a file" in out,
            out)
    out = plain(cli.run("show schema | grep -E '(host'"))
    s.check("a bad pattern says why", "without its )" in out, out)
    out = plain(cli.run("history explore | grep x"))
    s.check("a full-screen command cannot be piped",
            "takes the whole terminal" in out, out)
    s.check("and the shell is still up", cli.alive())
  finally:
    cli.close()


def help_explains_the_pipes(s):
  cli = _shell()
  try:
    for line in ("help pipes", "help |"):
      out = plain(cli.run(line))
      s.check(f"`{line}` lists the filters",
              "grep [-i] [-v] [-E] [-c] <pattern>" in out and
              "less [-S]" in out, out)
    out = plain(cli.run("help"))
    s.check("the overview points at them", "help pipes" in out, out)
  finally:
    cli.close()


def tab_after_a_bar_completes_filters(s):
  cli = _shell()
  try:
    cli.flush()
    out = cli.send("show schema | gr\t", 1.0)
    s.check("Tab completes a filter name", "grep" in plain(out), out)
    cli.send("\x15")  # Ctrl-U: clear the line
    cli.flush()
    out = cli.send("show schema | grep -\t", 1.0)
    s.check("and offers its flags", "-i" in plain(out) and
            "-v" in plain(out), out)
    cli.send("\x15")
    cli.flush()
    out = cli.send("pager ex\t", 1.0)
    s.check("an argument's choices complete too (`pager ex` to external)",
            "external" in plain(out), out)
    cli.send("\x15")
    cli.flush()
    out = cli.send("show schema |?", 1.0)
    s.check("? after a bar lists the filters with what they do",
            "grep" in plain(out) and "count" in plain(out), out)
    cli.send("\x15")
  finally:
    cli.close()


def less_opens_searches_and_leaves(s):
  cli = _shell(rows=12)
  try:
    cli.flush()
    opened = cli.send("show schema | less\r", 8.0, expect="lines 1-")
    s.check("the pager takes the screen", ALT_ON in opened, opened)
    s.check("and says where the reader is", "lines 1-" in plain(opened),
            opened)
    out = cli.send("/unlock\r", 1.5)
    s.check("a search lands on the match",
            "unlock_code" in plain(out), out)
    s.check("and highlights it in reverse video", "\x1b[7m" in out or
            "\x1b[27m" in out, out)
    out = cli.send("G", 1.0)
    s.check("G goes to the end", "(END)" in plain(out), out)
    quit_out = cli.send("q", 2.0, until_prompt=True)
    s.check("q gives the screen back", ALT_OFF in quit_out, quit_out)
    s.check("the pager never asked the terminal for its cursor shape",
            CURSOR_QUERY not in opened + quit_out, opened)
    s.check("and set none on the way out",
            CURSOR_RESTORE not in quit_out, quit_out)
    s.check("and the shell is alive", cli.alive())
    after = plain(cli.run("show schema | count"))
    s.check("and answers the next command", "9 rows" in after, after)
  finally:
    cli.close()


def ctrl_c_leaves_the_pager_not_the_shell(s):
  cli = _shell(rows=12)
  try:
    cli.flush()
    cli.send("show schema | less\r", 8.0, expect="lines 1-")
    out = cli.send("\x03", 2.0, until_prompt=True)
    s.check("Ctrl-C leaves the pager", ALT_OFF in out, out)
    s.check("and the shell survives it", cli.alive())
    after = plain(cli.run("show schema | count"))
    s.check("and still answers", "9 rows" in after, after)
  finally:
    cli.close()


def more_prints_what_fits(s):
  cli = _shell(rows=40)
  try:
    out = cli.run("show schema | more")
    s.check("more with less than a screen prints it",
            ALT_ON not in out and "hostname" in plain(out), out)
  finally:
    cli.close()


def a_dumb_terminal_gets_the_text(s):
  cli = _shell(term="dumb")
  try:
    out = cli.run("show schema | less")
    s.check("no full screen on a dumb terminal", ALT_ON not in out, out)
    s.check("the text is printed instead", "hostname" in plain(out), out)
  finally:
    cli.close()


def locked_pages_long_output_in_the_builtin_pager(s):
  # A locked shell never ran $PAGER, so a long answer used to scroll
  # off the top. Now it opens the built-in pager, and `pager off`
  # turns that off.
  cli = _shell(args=["--locked"], rows=10)
  try:
    cli.flush()
    out = cli.send("help all\r", 8.0, expect="lines 1-")
    s.check("long output opens the built-in pager", ALT_ON in out, out)
    out = cli.send("q", 2.0, until_prompt=True)
    s.check("and q gives the prompt back", ALT_OFF in out, out)
    out = plain(cli.run("pager external"))
    s.check("$PAGER is refused when locked", "built-in pager" in out, out)
    out = plain(cli.run("pager off"))
    s.check("auto-paging can be turned off", "off" in out, out)
    out = cli.run("help all")
    s.check("and then long output is printed",
            ALT_ON not in out and "show schema" in plain(out), out)
    out = plain(cli.run("show schema | grep -c host"))
    s.check("pipes work in a locked shell", "1" in out, out)
  finally:
    cli.close()


def a_hook_sees_the_pipe_at_the_prompt(s):
  # A product's pre-dispatch hook runs before the shell dispatches, and
  # has to see the pipe already capturing: f refuses `show log ...
  # follow | grep x` there, because a follow never ends and a pipe
  # shows what it caught at the end.
  if not os.path.exists(HOOK_BINARY):
    s.skip("a hook sees the pipe at the prompt", f"no {HOOK_BINARY}")
    return
  cli = Cli(HOOK_BINARY)
  try:
    out = plain(cli.run("probe | grep probe"))
    s.check("at the prompt the hook sees the pipe",
            "probe: piped" in out and "not piped" not in out, out)
    out = plain(cli.run("probe | count"))
    s.check("and what it printed is the pipe's", "1 line" in out, out)
    out = plain(cli.run("probe"))
    s.check("and no pipe without a |", "probe: not piped" in out, out)
  finally:
    cli.close()


def a_hook_sees_the_pipe_in_a_one_shot(s):
  if not os.path.exists(HOOK_BINARY):
    s.skip("a hook sees the pipe in a one-shot", f"no {HOOK_BINARY}")
    return
  home = tempfile.mkdtemp(prefix="ptycli-home-")
  try:
    env = dict(os.environ, HOME=home)
    piped = subprocess.run(
        [HOOK_BINARY, "probe", "|", "grep", "probe"], env=env,
        capture_output=True, text=True, timeout=20, check=False)
    s.check("in a one-shot the hook sees the pipe",
            "probe: piped" in piped.stdout, piped.stdout + piped.stderr)
    bare = subprocess.run(
        [HOOK_BINARY, "probe"], env=env, capture_output=True, text=True,
        timeout=20, check=False)
    s.check("and no pipe without a |",
            "probe: not piped" in bare.stdout, bare.stdout + bare.stderr)
  finally:
    shutil.rmtree(home, ignore_errors=True)


CASES = [
    grep_keeps_the_header_and_filters_the_rows,
    a_quoted_bar_is_part_of_the_pattern,
    errors_say_what_is_wrong,
    help_explains_the_pipes,
    tab_after_a_bar_completes_filters,
    less_opens_searches_and_leaves,
    ctrl_c_leaves_the_pager_not_the_shell,
    more_prints_what_fits,
    a_dumb_terminal_gets_the_text,
    locked_pages_long_output_in_the_builtin_pager,
    a_hook_sees_the_pipe_at_the_prompt,
    a_hook_sees_the_pipe_in_a_one_shot,
]

if __name__ == "__main__":
  if len(sys.argv) > 1:
    BINARY = sys.argv[1]
  if len(sys.argv) > 2:
    HOOK_BINARY = sys.argv[2]
  sys.exit(main("pipes-pty", CASES, BINARY))
