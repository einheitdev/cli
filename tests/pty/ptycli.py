#!/usr/bin/env python3
"""Drive an einheit CLI on a real pseudo-terminal.

Everything in the framework that only exists at a terminal — Ctrl-R,
the arrow keys, the completion menu, a full-screen FTXUI browser,
`?`, colour, width — is invisible to a test that calls the adapter or
runs one-shot commands. `f`'s deployment rehearsal proved the cost of
that: `--help` listing nothing, `?` answering "no matching command"
and `--width` silently squeezing output were all found by a person
walking the box and by no test.

This is the s5 `test/pty_suite.py` pattern lifted into the framework
so every product can point it at its own binary rather than growing a
private copy. A suite supplies the binary, the environment and the
cases; the driver supplies the terminal.

Suites import it as a module:

    from ptycli import Cli, Suite

    def show_version_runs(cli):
      out = cli.send("show version\r", 1.0)
      cli.check("show version answers", "product" in out, out)
"""
import os
import pty
import select
import shutil
import signal
import sys
import tempfile
import time


class Cli:
  """One CLI process on its own pty, with its own state directory."""

  def __init__(self, binary, args=(), term="xterm-256color",
               env_extra=None, home=None, cols=100, rows=30,
               settle=2.0):
    """Fork a CLI onto a pty.

    Args:
      binary: absolute path to the CLI executable.
      args: argv tail passed to it.
      term: TERM value; "dumb" exercises the plain-output path.
      env_extra: extra environment entries.
      home: HOME for this process. A caller that wants two sessions to
        share a history file passes the same one twice.
      cols: terminal width, so width-sensitive rendering is testable.
      rows: terminal height.
      settle: seconds to wait for the banner before the first send.
    """
    self.binary = binary
    self.suite = None
    env = dict(os.environ)
    env["TERM"] = term
    env["EINHEIT_ROLE"] = "admin"
    env["COLUMNS"] = str(cols)
    env["LINES"] = str(rows)
    # The framework pages output taller than the terminal. `less`
    # waiting for a keypress inside a test harness is a hang, and a
    # harness that hangs is a harness that gets disabled.
    env["PAGER"] = "cat"
    env.pop("NO_COLOR", None)
    self.home = home or tempfile.mkdtemp(prefix="ptycli-home-")
    env["HOME"] = self.home
    env["EINHEIT_HISTORY_DIR"] = os.path.join(self.home, "history")
    env.update(env_extra or {})
    self.pid, self.fd = pty.fork()
    if self.pid == 0:
      os.execve(binary, [binary] + list(args), env)
    self._set_size(rows, cols)
    self.banner = self.drain(settle, until_prompt=True)

  def _set_size(self, rows, cols):
    # Without a real window size the CLI reads 80x24 defaults and the
    # width-dependent behaviour under test never fires.
    import fcntl
    import struct
    import termios
    fcntl.ioctl(self.fd, termios.TIOCSWINSZ,
                struct.pack("HHHH", rows, cols, 0, 0))

  def drain(self, timeout=0.8, idle=0.15, until_prompt=False,
            expect=None):
    """Read what the CLI has to say.

    Two stopping rules, and the choice between them matters.

    `until_prompt` waits for the shell prompt to come back, which is
    the only correct rule for a whole command: the echo of the typed
    line arrives instantly and the ANSWER can be a second later, so an
    idle-based read returns the echo and calls it the output. That
    silent truncation is what makes a PTY suite report failures that
    are really the harness reading too early.

    `expect` waits for a substring instead. A full-screen browser
    never returns to a prompt and may take a moment to draw — long
    enough for the idle rule to return the echo of the line that
    opened it and nothing else, which reads as "the browser drew
    nothing" when it simply had not drawn yet.

    Otherwise it returns after `idle` seconds of silence — right for a
    single keystroke, where there is neither a prompt nor a known
    string to wait for (a highlight moving, an incremental search).

    Either way `timeout` is the ceiling.
    """
    out = b""
    end = time.time() + timeout
    last = time.time()
    while time.time() < end:
      r, _, _ = select.select([self.fd], [], [], 0.05)
      if r:
        try:
          chunk = os.read(self.fd, 65536)
        except OSError:
          break
        if not chunk:
          break
        out += chunk
        last = time.time()
        if until_prompt and _at_prompt(out):
          break
        if expect is not None and expect in plain(
            out.decode("utf-8", "replace")):
          break
      elif (not until_prompt and expect is None and out and
            time.time() - last >= idle):
        break
    return out.decode("utf-8", "replace")

  def send(self, data, timeout=0.8, **kw):
    """Write raw bytes to the terminal and return what came back."""
    os.write(self.fd, data.encode())
    return self.drain(timeout, **kw)

  def flush(self):
    """Discard anything already sitting in the terminal buffer.

    A previous command's trailing prompt left unread is the reason a
    `run` can return before its own command has said anything: the
    until-prompt rule sees that stale prompt, stops, and hands back an
    empty answer. Reading as "the command printed nothing" is the
    worst possible way for that to present, because it is exactly what
    a broken command looks like.
    """
    out = b""
    while True:
      r, _, _ = select.select([self.fd], [], [], 0)
      if not r:
        return out.decode("utf-8", "replace")
      try:
        chunk = os.read(self.fd, 65536)
      except OSError:
        return out.decode("utf-8", "replace")
      if not chunk:
        return out.decode("utf-8", "replace")
      out += chunk

  def run(self, line, timeout=8.0):
    """Type one command line, press Enter, and wait for the prompt."""
    self.flush()
    os.write(self.fd, (line + "\r").encode())
    return self.drain(timeout, until_prompt=True)

  def alive(self):
    try:
      done, _ = os.waitpid(self.pid, os.WNOHANG)
    except ChildProcessError:
      return False
    return done == 0

  def history_path(self, user):
    return os.path.join(self.home, "history", user, "history")

  def history_bytes(self, user):
    """Raw bytes of the journal — what an auditor with `cat` sees."""
    path = self.history_path(user)
    if not os.path.exists(path):
      return ""
    with open(path, "r", encoding="utf-8", errors="replace") as f:
      return f.read()

  def close(self, remove_home=True):
    try:
      os.write(self.fd, b"\x03exit\rexit\r")
      self.drain(0.4)
    except OSError:
      pass
    for sig in (signal.SIGTERM, signal.SIGKILL):
      try:
        os.kill(self.pid, sig)
      except (OSError, ProcessLookupError):
        break
      try:
        for _ in range(20):
          done, _ = os.waitpid(self.pid, os.WNOHANG)
          if done:
            break
          time.sleep(0.05)
        else:
          continue
        break
      except ChildProcessError:
        break
    try:
      os.close(self.fd)
    except OSError:
      pass
    if remove_home:
      shutil.rmtree(self.home, ignore_errors=True)


def _at_prompt(raw):
  """True when the accumulated output ends at a shell prompt.

  Every einheit prompt ends in `> ` (operational) or `# ` (configure),
  possibly followed by a colour reset.
  """
  tail = plain(raw.decode("utf-8", "replace")).rstrip()
  return tail.endswith(">") or tail.endswith("#")


def plain(text):
  """Strip ANSI escape sequences.

  Assertions about CONTENT run against this; assertions about
  behaviour that IS escape sequences (reverse video, cursor moves)
  run against the raw text.
  """
  out = []
  i = 0
  while i < len(text):
    c = text[i]
    if c == "\x1b":
      j = i + 1
      if j < len(text) and text[j] == "[":
        j += 1
        while j < len(text) and not ("@" <= text[j] <= "~"):
          j += 1
        i = j + 1
        continue
      if j < len(text) and text[j] in "P]X^_":
        # A string sequence, terminated by ST or BEL.
        end = text.find("\x1b\\", j)
        bel = text.find("\a", j)
        if end == -1 or (bel != -1 and bel < end):
          end = bel
          i = end + 1 if end != -1 else len(text)
        else:
          i = end + 2
        continue
      i = j + 1
      continue
    out.append(c)
    i += 1
  return "".join(out)


class Suite:
  """Case runner with a three-valued report, not two.

  A case that could not be PUT — the binary is missing, the daemon
  never came up — is reported as `skipped` rather than folded into
  pass or fail. Counting an unaskable question as an answer is how a
  suite comes to report on cases it never ran.
  """

  def __init__(self, name):
    self.name = name
    self.passed = 0
    self.failed = 0
    self.skipped = 0
    self._case = ""

  def case(self, name):
    self._case = name
    print(f"== {name}")

  def check(self, desc, cond, detail=""):
    if cond:
      self.passed += 1
      print(f"  PASS  {desc}")
    else:
      self.failed += 1
      print(f"  FAIL  {desc}")
      if detail:
        print(f"        {plain(str(detail))[:400]!r}")
    return bool(cond)

  def skip(self, desc, why):
    self.skipped += 1
    print(f"  SKIP  {desc} — {why}")

  def run(self, cases, binary):
    if not os.path.exists(binary):
      print(f"{self.name}: no binary at {binary}")
      return 2
    for fn in cases:
      self.case(fn.__name__)
      try:
        fn(self)
      except Exception as e:  # noqa: BLE001 - a crashed case is a fail
        self.failed += 1
        print(f"  FAIL  {fn.__name__} raised {type(e).__name__}: {e}")
    print(f"\n{self.name}: passed {self.passed}, failed {self.failed}, "
          f"skipped {self.skipped}")
    return 1 if self.failed else 0


def main(name, cases, default_binary):
  binary = sys.argv[1] if len(sys.argv) > 1 else default_binary
  suite = Suite(name)
  suite.binary = binary
  return suite.run(cases, binary)
