#!/usr/bin/env python3
"""PTY suite for the configure edit lock — the cases that need real
processes on real terminals.

The design note is cli/docs/EDIT_LOCK.md. Its central claim is about
what happens when a session's PROCESS goes away: an editor open over an
SSH connection that dropped is the common failure, and the operator who
then wants the box back is very often the same person whose dead
session is holding it. There is no way to test that without a real
process to kill, on a real terminal, which is why these cases live here
and not in test_confd_edit_lock.cc.

Two shells share one HOME, so they share one confd state directory —
the embedded deployment, one Runtime per logged-in operator, which is
exactly the arrangement that makes edit locking necessary.

  suite_edit_lock.py [path-to-einheit]
"""
import os
import re
import signal
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ptycli import Cli, main, plain  # noqa: E402

BINARY = "build/einheit"
STASH = re.compile(r"stash-[A-Za-z0-9._-]+")


def _shell(home, **kw):
  return Cli(BINARY, args=["--confd"], home=home, **kw)


def _shared_home():
  return tempfile.mkdtemp(prefix="ptycli-lock-")


def a_second_operator_is_refused_and_told_who_has_it(s):
  home = _shared_home()
  alice = _shell(home)
  bob = _shell(home)
  try:
    alice.run("configure")
    alice.run("set hostname alices-box")
    out = plain(bob.run("configure"))
    s.check("the second configure is refused",
            "session_busy" in out or "held by" in out, out)
    s.check("and names the holder", "confd-local" in out, out)
    # The refusal is also the menu.
    s.check("it names the way in", "configure force" in out, out)
    # And the three-valued verdict reaches the screen rather than a
    # bare "busy": whether the holder is typing or unreachable is the
    # whole basis for deciding to force.
    # The box wraps long messages, so the words are checked rather
    # than the sentence.
    s.check("it says whether their session is still running",
            ("session is still" in out and "running" in out) or
            "cannot be told" in out, out)
  finally:
    alice.close(remove_home=False)
    bob.close(remove_home=False)


def show_status_reports_the_holder_and_a_liveness_verdict(s):
  home = _shared_home()
  alice = _shell(home)
  bob = _shell(home)
  try:
    alice.run("configure")
    free_then_held = plain(bob.run("show status"))
    s.check("show status names the holder",
            "lock_holder" in free_then_held, free_then_held)
    s.check("and gives a three-valued verdict",
            "lock_holder_state" in free_then_held, free_then_held)
    s.check("which is one of the three words",
            any(w in free_then_held
                for w in ("alive", "gone", "cannot tell")),
            free_then_held)
  finally:
    alice.close(remove_home=False)
    bob.close(remove_home=False)


def a_forced_takeover_never_costs_the_other_operator_their_work(s):
  """The whole loop, in the deployment this product actually is.

  Two `einheit --confd` processes are two Runtimes over one state
  directory, so the thief CANNOT see the candidate it is displacing —
  it lives in the other process's memory. The design note answers that
  with two halves: the thief says plainly that it could not look, and
  the LOSER stashes its own work the moment it finds out. Both halves
  are asserted here, and the last assertion is the one that matters:
  the value alice typed comes back.
  """
  home = _shared_home()
  alice = _shell(home)
  bob = _shell(home)
  try:
    alice.run("configure")
    alice.run("set hostname alice-spent-an-hour-on-this")
    taken = plain(bob.run("configure force"))
    s.check("the takeover says whose session it ended",
            "confd-local" in taken, taken)
    # It must not claim to have saved something it never saw.
    s.check("and does not pretend to have stashed what it could not see",
            "not ours to save" in taken, taken)

    refused = plain(alice.run("commit"))
    s.check("the displaced session stashes its own work",
            STASH.search(refused) is not None, refused)
    # The NAME is read out of `show configs`, one per line, rather than
    # out of the refusal: the error box wraps, and a name split across
    # its border is a name the test would go looking for and not find
    # — which reads as "no stash was written" when one was.
    listed = plain(bob.run("show configs"))
    m = STASH.search(listed)
    s.check("the stash is a real saved configuration", m is not None,
            listed)
    if not m:
      return
    name = m.group(0)
    # The claim that matters: following the instruction gets the work
    # back. Not "a file exists" — the VALUE alice typed.
    bob.run(f"load replace {name}")
    diff = plain(bob.run("show diff"))
    s.check("and loading it restores what they typed",
            "alice-spent-an-hour-on-this" in diff, diff)
  finally:
    alice.close(remove_home=False)
    bob.close(remove_home=False)


def the_displaced_session_is_refused_and_told_where_its_work_went(s):
  home = _shared_home()
  alice = _shell(home)
  bob = _shell(home)
  try:
    alice.run("configure")
    alice.run("set hostname alices-draft")
    bob.run("configure force")
    refused = plain(alice.run("commit"))
    s.check("the displaced commit is refused",
            "taken over" in refused or "lock_lost" in refused, refused)
    s.check("nothing was committed", "commit_id" not in refused,
            refused)
    m = STASH.search(refused)
    s.check("and the refusal names where their work is", m is not None,
            refused)
    if m:
      s.check("with the command that brings it back",
              "load replace" in refused, refused)
  finally:
    alice.close(remove_home=False)
    bob.close(remove_home=False)


def a_killed_session_leaves_a_lock_the_next_configure_reclaims(s):
  """The dropped SSH connection, for real.

  This is the case the whole design note turns on and the one nothing
  but a PTY suite can put: a process holding the lock is killed
  outright — no exit hook, no release — and the next operator must get
  the box back without having to force anything.

  What they must NOT be told is that the dead session's candidate was
  saved. In this deployment the Runtime lives inside the operator's own
  CLI, so the candidate was in that process's memory and went with it.
  Nothing can stash what no longer exists, and a reclaim that claimed a
  stash would be pointing at a file that is not there.
  """
  home = _shared_home()
  alice = _shell(home)
  alice.run("configure")
  alice.run("set hostname typed-before-the-line-dropped")
  # SIGKILL: no chance to release the lock, exactly like a severed
  # connection.
  os.kill(alice.pid, signal.SIGKILL)
  try:
    os.waitpid(alice.pid, 0)
  except ChildProcessError:
    pass

  bob = _shell(home)
  try:
    out = plain(bob.run("configure"))
    s.check("the next configure is NOT refused",
            "session_busy" not in out and "held by" not in out, out)
    s.check("configure mode is genuinely open",
            "#" in bob.run("show status"), out)
    s.check("the reclaim says whose session it cleaned up",
            "confd-local" in out, out)
    s.check("and calls it a reclaim rather than a takeover",
            "reclaim" in out, out)
    s.check("saying the candidate went with the process",
            "gone with that process" in out, out)
    s.check("and inventing no stash name to point at",
            STASH.search(out) is None, out)
  finally:
    bob.close(remove_home=False)


def clear_lock_frees_the_box_without_taking_it(s):
  home = _shared_home()
  alice = _shell(home)
  bob = _shell(home)
  try:
    alice.run("configure")
    refused = plain(bob.run("clear lock"))
    s.check("a live holder is not released on a bare `clear lock`",
            "holder_alive" in refused or "still has a running" in refused,
            refused)
    forced = plain(bob.run("clear lock force"))
    # Rendered as a table, so the field and its value are checked
    # rather than the wire spelling.
    s.check("`clear lock force` releases it",
            "cleared" in forced and "yes" in forced, forced)
    # Freeing is not taking: bob is still in operational mode and can
    # now enter configure normally.
    opened = plain(bob.run("configure"))
    s.check("and configure mode is free afterwards",
            "session_busy" not in opened, opened)
  finally:
    alice.close(remove_home=False)
    bob.close(remove_home=False)


def clearing_your_own_dead_sessions_lock_costs_nothing_you_still_have(s):
  """The reconnect case, end to end.

  The same operator: their old session's process is gone, they log back
  in, they want the box. Two things must hold. They must not be made to
  say `force` to clean up after themselves — `force` is the word for
  ending a colleague's live session, and wearing it out on dead ones is
  how it stops meaning anything. And the box must be straight about
  what became of the candidate rather than implying it saved it.
  """
  home = _shared_home()
  first = _shell(home)
  first.run("configure")
  first.run("set hostname work-that-went-with-the-process")
  os.kill(first.pid, signal.SIGKILL)
  try:
    os.waitpid(first.pid, 0)
  except ChildProcessError:
    pass

  again = _shell(home)
  try:
    cleared = plain(again.run("clear lock"))
    s.check("a dead holder needs no `force`",
            "holder_alive" not in cleared, cleared)
    s.check("and the release says the holder was gone",
            "gone" in cleared, cleared)
    s.check("without claiming a stash it does not have",
            STASH.search(cleared) is None, cleared)
    opened = plain(again.run("configure"))
    s.check("configure mode is available again",
            "session_busy" not in opened, opened)
    # And the commits that WERE made are still there — the durable half
    # survives the process every time.
    again.run("set hostname after-the-reconnect")
    committed = plain(again.run("commit"))
    s.check("committing after the reconnect works",
            "commit_id" in committed, committed)
  finally:
    again.close(remove_home=False)


CASES = [
    a_second_operator_is_refused_and_told_who_has_it,
    show_status_reports_the_holder_and_a_liveness_verdict,
    a_forced_takeover_never_costs_the_other_operator_their_work,
    the_displaced_session_is_refused_and_told_where_its_work_went,
    a_killed_session_leaves_a_lock_the_next_configure_reclaims,
    clear_lock_frees_the_box_without_taking_it,
    clearing_your_own_dead_sessions_lock_costs_nothing_you_still_have,
]

if __name__ == "__main__":
  if len(sys.argv) > 1:
    BINARY = sys.argv[1]
  sys.exit(main("edit-lock", CASES, BINARY))
