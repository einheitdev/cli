#!/usr/bin/env python3
"""PTY suite for persistent history, Ctrl-R, the arrows, redaction
and the full-screen explorer.

Every case here is a behaviour that exists only at a terminal. None of
them can be reached by calling the adapter or by running a one-shot
command, which is why they were untested before this file existed.

The binary is `einheit --confd`: a shell wired to a REAL confd runtime
in the same process, so the commit ids under test are ids the runtime
issued and the diffs are diffs it rendered.

  suite_history.py [path-to-einheit]
"""
import os
import shutil
import signal
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ptycli import Cli, main, plain  # noqa: E402

BINARY = "build/einheit"
USER = "confd-local"
# A credential nobody types by accident, so finding it in a file means
# what it says.
SECRET = "Zq7-tr0ub4dor-XK"
# FTXUI asks the terminal for its cursor shape (DECRQSS) and sets one on
# the way out; the explorer writes neither, or a late answer is typed at
# the prompt (render/no_cursor_query.h).
CURSOR_QUERY = "\x1bP$q q\x1b\\"
CURSOR_RESTORE = "\x1b[1 q"


def _shell(home=None, **kw):
  return Cli(BINARY, args=["--confd"], home=home, **kw)


def _seed(cli, host="alpha"):
  """One full configure/set/commit so a commit id exists."""
  cli.run("configure")
  cli.run(f"set hostname {host}")
  return cli.run("commit", 1.5)


def history_records_the_mode_and_the_commit(s):
  cli = _shell()
  try:
    out = plain(_seed(cli))
    s.check("commit reports an id", "commit_id" in out, out)
    table = plain(cli.run("history", 1.5))
    s.check("the set is recorded in configure mode",
            "cfg" in table and "set hostname alpha" in table, table)
    s.check("the commit carries the id the daemon returned",
            "#1" in table, table)
    s.check("an operational command is not marked cfg",
            "op" in table, table)
  finally:
    cli.close()


def a_commit_that_failed_is_not_shown_as_one(s):
  # The four join states have to survive to the screen. A rejected
  # commit that renders as a blank commit column is indistinguishable
  # from a command that never could have made one.
  cli = _shell()
  try:
    cli.run("commit", 1.5)  # no session — rejected
    table = plain(cli.run("history", 1.5))
    s.check("a rejected commit says so rather than showing an id",
            "no commit" in table, table)
    s.check("and no id was invented for it",
            "#" not in table.split("no commit")[0][-40:], table)
  finally:
    cli.close()


def history_outlives_the_session(s):
  home = tempfile.mkdtemp(prefix="ptycli-shared-")
  try:
    first = _shell(home=home)
    first.run("show env")
    first.run("show schema")
    first.close(remove_home=False)

    second = _shell(home=home)
    try:
      table = plain(second.run("history", 1.5))
      s.check("yesterday's commands are in today's history",
              "show env" in table and "show schema" in table, table)
    finally:
      second.close(remove_home=False)
  finally:
    shutil.rmtree(home, ignore_errors=True)


def ctrl_r_searches_the_previous_session(s):
  # The point of the whole feature: a history file the line editor
  # cannot search is a file the operator can only `cat`. This is the
  # case that fails if the journal is never seeded into replxx.
  home = tempfile.mkdtemp(prefix="ptycli-shared-")
  try:
    first = _shell(home=home)
    first.run("show schema")
    first.close(remove_home=False)

    second = _shell(home=home)
    try:
      second.send("\x12")  # Ctrl-R
      out = second.send("sche", 1.0)
      s.check("Ctrl-R is an incremental reverse search",
              "reverse-i-search" in out, out)
      s.check("and it finds a command from a previous session",
              "show schema" in out, out)
      second.send("\x03")
    finally:
      second.close(remove_home=False)
  finally:
    shutil.rmtree(home, ignore_errors=True)


def up_arrow_is_filtered_by_what_was_typed(s):
  cli = _shell()
  try:
    cli.run("show env")
    cli.run("configure")
    cli.run("show schema")
    cli.send("show")
    first = cli.send("\x1b[A", 0.8)
    s.check("up after `show` offers a show command",
            "show schema" in first, first)
    s.check("and not the configure that came between them",
            "configure" not in plain(first), first)
    second = cli.send("\x1b[A", 0.8)
    s.check("a second press walks further back through show only",
            "show env" in second, second)
    down = cli.send("\x1b[B", 0.8)
    s.check("down walks forward again", "show schema" in down, down)
    cli.send("\x03")
  finally:
    cli.close()


def up_arrow_on_an_empty_line_is_plain_history(s):
  # The filter must degrade, not take over: with nothing typed the
  # prefix is empty and every command is a match.
  cli = _shell()
  try:
    cli.run("show env")
    cli.run("configure")
    out = cli.send("\x1b[A", 0.8)
    s.check("up on an empty line offers the last command whatever "
            "it was", "configure" in out, out)
    cli.send("\x03")
  finally:
    cli.close()


def a_secret_never_reaches_the_journal(s):
  # Two searches, one needle. The redacted line must NOT contain it
  # and the control line MUST, or the negative result proves only
  # that the needle was wrong.
  cli = _shell()
  try:
    cli.run(f"set wifi.psk {SECRET}")
    cli.run(f"show env {SECRET}")  # control: not a secret argument
    raw = cli.history_bytes(USER)
    s.check("the control string reached the file, so the search "
            "below can fail", SECRET in raw, raw)
    lines = [ln for ln in raw.splitlines() if "wifi.psk" in ln]
    s.check("the secret command was recorded at all",
            len(lines) == 1, raw)
    if lines:
      s.check("and its argument is not in the file",
              SECRET not in lines[0], lines[0])
      s.check("the marker is there in its place",
              "<redacted>" in lines[0], lines[0])
    table = plain(cli.run("history", 1.5))
    s.check("and the screen shows the marker too, because there is "
            "nothing else left to show",
            "<redacted>" in table, table)
  finally:
    cli.close()


def the_schema_redacts_a_value_no_vocabulary_would_catch(s):
  # `unlock_code` is in no secret vocabulary. Only the product's
  # schema says it is a credential, and that is the whole point of
  # letting a schema declare it.
  cli = _shell()
  try:
    cli.run(f"set unlock_code {SECRET}")
    raw = cli.history_bytes(USER)
    lines = [ln for ln in raw.splitlines() if "unlock_code" in ln]
    s.check("the command was recorded", len(lines) == 1, raw)
    if lines:
      s.check("and the declared-secret value is not in the file",
              SECRET not in lines[0], lines[0])
      s.check("the path is still readable, only the value is gone",
              "unlock_code" in lines[0] and "<redacted>" in lines[0],
              lines[0])
    cli.run("set hostname alpha")
    raw2 = cli.history_bytes(USER)
    s.check("a non-secret value is recorded verbatim",
            "set hostname alpha" in raw2, raw2)
  finally:
    cli.close()


def a_redacted_entry_cannot_be_re_run(s):
  # `!N` onto a redacted line would send the marker as the password.
  cli = _shell()
  try:
    cli.run(f"set wifi.psk {SECRET}")
    table = plain(cli.run("history", 1.5))
    seq = None
    for line in table.splitlines():
      if "wifi.psk" in line:
        seq = line.strip().split()[0]
    if seq is None:
      s.skip("bang expansion", "no redacted entry to point at")
      return
    out = plain(cli.run(f"!{seq}", 1.2))
    s.check("re-running a redacted entry is refused",
            "redacted" in out, out)
    s.check("and the refusal says why", "marker is not the value"
            in out, out)
  finally:
    cli.close()


def the_journal_survives_a_shell_that_never_exits(s):
  # kill -9 stands in for the power cut. The entry is fsynced before
  # dispatch, so every command typed is in the file even though the
  # process never got to write anything on the way out.
  home = tempfile.mkdtemp(prefix="ptycli-kill-")
  try:
    cli = _shell(home=home)
    cli.run("show env")
    cli.run("show schema")
    time.sleep(0.2)
    os.kill(cli.pid, signal.SIGKILL)
    time.sleep(0.3)
    raw = ""
    path = cli.history_path(USER)
    if os.path.exists(path):
      with open(path, encoding="utf-8") as f:
        raw = f.read()
    s.check("a killed shell still left both commands on disk",
            "show env" in raw and "show schema" in raw, raw)
    cli.close(remove_home=False)
  finally:
    shutil.rmtree(home, ignore_errors=True)


def the_explorer_opens_filters_and_leaves(s):
  cli = _shell()
  try:
    _seed(cli)
    cli.run("show env")
    # Wait for the title, not for a pause in the output: a slow first
    # frame (ASan, a loaded CI runner) read as silence after 0.15 s, so
    # the check saw a blank screen and failed two runs in three.
    opened = cli.send("history explore\r", 12.0, expect="history —")
    s.check("the browser draws the history", "history —" in plain(opened),
            opened)
    s.check("and lists a command", "set hostname alpha" in plain(opened),
            opened)
    cfg = cli.send("c", 1.0)
    s.check("`c` filters to configure mode",
            "filter: configure" in plain(cfg), cfg)
    s.check("and the operational command is gone",
            "show env" not in plain(cfg), cfg)
    back = cli.send("a", 1.0)
    s.check("`a` restores every entry", "filter: all" in plain(back),
            back)
    out = cli.send("q", 1.5)
    s.check("q leaves the browser and the shell is alive",
            cli.alive())
    s.check("it never asked the terminal for its cursor shape",
            CURSOR_QUERY not in opened + out, opened)
    s.check("and set none on the way out", CURSOR_RESTORE not in out, out)
    after = plain(cli.run("show env", 1.5))
    s.check("and the shell still answers afterwards",
            "caps" in after or "theme" in after or "target" in after,
            after)
  finally:
    cli.close()


def the_explorer_shows_the_commit_diff_confd_rendered(s):
  cli = _shell()
  try:
    _seed(cli, "alpha")
    cli.run("configure")
    cli.run("set hostname bravo")
    cli.run("commit", 1.5)
    cli.send("history explore\r", 12.0, expect="history —")
    grid = cli.send("K", 1.0)  # commits only
    s.check("`K` filters to entries that produced a commit",
            "filter: commits" in plain(grid), grid)
    out = cli.send("d", 1.5)
    s.check("`d` shows the diff the daemon rendered",
            "hostname" in plain(out), out)
    cli.send("q", 1.0)
  finally:
    cli.close()


def the_explorer_names_the_commit_before_the_selection(s):
  cli = _shell()
  try:
    _seed(cli, "alpha")
    cli.run("configure")
    cli.run("set hostname bravo")
    cli.run("commit", 1.5)
    cli.send("history explore\r", 12.0, expect="history —")
    cli.send("K", 1.0)
    out = cli.send("\x1b[B", 1.0)  # down to the SECOND commit
    s.check("the status line names the preceding commit as the "
            "rollback target", "rolls back to commit #1" in plain(out),
            out)
    cli.send("q", 1.0)
  finally:
    cli.close()


def the_explorer_refuses_a_rollback_it_cannot_target(s):
  cli = _shell()
  try:
    _seed(cli, "alpha")  # the FIRST commit — nothing precedes it
    cli.send("history explore\r", 12.0, expect="history —")
    cli.send("K", 1.0)
    out = cli.send("r", 1.5)
    s.check("rolling back before the first commit is refused",
            "first commit" in plain(out), out)
    s.check("and the refusal is a sentence, not a blank",
            "nothing precedes it" in plain(out), out)
    cli.send("q", 1.0)
  finally:
    cli.close()


def the_explorer_rolls_back_to_before_the_selected_command(s):
  cli = _shell()
  try:
    _seed(cli, "alpha")
    cli.run("configure")
    cli.run("set hostname bravo")
    cli.run("commit", 1.5)
    before = plain(cli.run("show config", 1.5))
    s.check("the box is on the second commit", "bravo" in before,
            before)
    cli.send("history explore\r", 12.0, expect="history —")
    cli.send("K", 1.0)
    cli.send("\x1b[B", 1.0)  # the second commit
    out = cli.send("r", 2.0)
    s.check("the rollback reports which commit it landed on",
            "rolled back to commit #1" in plain(out), out)
    cli.send("q", 1.5)
    after = plain(cli.run("show config", 1.5))
    s.check("and the box is back on the state before that command",
            "alpha" in after and "bravo" not in after, after)
  finally:
    cli.close()


def replay_lands_in_a_candidate_and_commits_nothing(s):
  cli = _shell()
  try:
    # Build a candidate, then throw it away. The values are now
    # recorded and NOT running, so a replay that really re-sends them
    # shows up as a non-empty diff — a replay that quietly did
    # nothing would leave `show diff` empty and be caught here.
    cli.run("configure")
    cli.run("set hostname alpha")
    cli.run("set admin_email ops@example.com")
    cli.run("rollback candidate", 1.5)
    table = plain(cli.run("history", 1.5))
    ids = []
    for line in table.splitlines():
      if ("set hostname alpha" in line or
          "set admin_email" in line):
        ids.append(int(line.strip().split()[0]))
    if len(ids) != 2:
      s.check("the two set lines are in the history",
              False, table)
      return
    out = plain(cli.run(f"history replay {min(ids)} {max(ids)}", 2.0))
    s.check("the replay says how many lines it sent",
            "replayed 2 line(s)" in out, out)
    s.check("and says nothing was committed",
            "commit or `rollback candidate`" in out, out)
    diff = plain(cli.run("show diff", 1.5))
    s.check("the candidate holds the replayed values",
            "hostname" in diff and "admin_email" in diff, diff)
    cli.run("rollback candidate", 1.5)
  finally:
    cli.close()


def replay_refuses_to_re_run_a_commit(s):
  # A replay that re-ran the commit in the middle of the run would
  # apply a candidate nobody has read — the thing "into a fresh
  # candidate" exists to prevent.
  cli = _shell()
  try:
    cli.run("configure")
    cli.run("set hostname alpha")
    cli.run("commit", 1.5)
    table = plain(cli.run("history", 1.5))
    ids = [int(ln.strip().split()[0]) for ln in table.splitlines()
           if ln.strip()[:1].isdigit()]
    if not ids:
      s.skip("replay refusal", "no history rows to point at")
      return
    out = plain(cli.run(f"history replay {min(ids)} {max(ids)}", 2.0))
    s.check("the replay stops rather than re-running a commit",
            "may not re-run a commit" in out, out)
    cli.run("rollback candidate", 1.5)
  finally:
    cli.close()


def the_explorer_needs_a_terminal_and_says_so(s):
  # A full-screen browser on a dumb terminal has to refuse in words
  # and name what to use instead, not paint garbage.
  cli = _shell(term="dumb")
  try:
    out = plain(cli.run("history explore", 1.5))
    s.check("the explorer refuses without a terminal",
            "needs a terminal" in out, out)
    s.check("and names the alternatives",
            "show commits" in out, out)
  finally:
    cli.close()


def history_is_discoverable_without_knowing_it_exists(s):
  # The deployment-rehearsal defect class: a surface nobody can find.
  cli = _shell()
  try:
    idx = plain(cli.run("help", 2.0))
    s.check("`help` lists the history verbs",
            "history" in idx, idx)
    detail = plain(cli.run("help history explore", 1.5))
    s.check("`help history explore` describes it",
            "full-screen" in detail or "Browse" in detail, detail)
    cli.send("history ")
    q = plain(cli.send("?", 1.2))
    s.check("`?` after `history` offers its subcommands",
            "explore" in q and "replay" in q, q)
    cli.send("\x03")
    cli.send("history ")
    tab = plain(cli.send("\t", 1.2))
    s.check("TAB offers them too", "explore" in tab, tab)
    cli.send("\x03")
  finally:
    cli.close()


CASES = [
    history_records_the_mode_and_the_commit,
    a_commit_that_failed_is_not_shown_as_one,
    history_outlives_the_session,
    ctrl_r_searches_the_previous_session,
    up_arrow_is_filtered_by_what_was_typed,
    up_arrow_on_an_empty_line_is_plain_history,
    a_secret_never_reaches_the_journal,
    the_schema_redacts_a_value_no_vocabulary_would_catch,
    a_redacted_entry_cannot_be_re_run,
    the_journal_survives_a_shell_that_never_exits,
    the_explorer_opens_filters_and_leaves,
    the_explorer_shows_the_commit_diff_confd_rendered,
    the_explorer_names_the_commit_before_the_selection,
    the_explorer_refuses_a_rollback_it_cannot_target,
    the_explorer_rolls_back_to_before_the_selected_command,
    replay_lands_in_a_candidate_and_commits_nothing,
    replay_refuses_to_re_run_a_commit,
    the_explorer_needs_a_terminal_and_says_so,
    history_is_discoverable_without_knowing_it_exists,
]

if __name__ == "__main__":
  if len(sys.argv) > 1:
    BINARY = sys.argv[1]
  sys.exit(main("history-pty", CASES, BINARY))
