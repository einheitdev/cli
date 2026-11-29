#!/usr/bin/env python3
"""Mutation testing pointed at the history journal, the redactor and
the history explorer.

A test that cannot fail is worse than no test: it occupies the line in
the report where the evidence should be. So for each defect this
feature could plausibly have — starting with the ones the design
argues against by name — the sweep plants it in the product, rebuilds,
runs the test that exists to catch it, and requires that test to go
RED.

The verdicts are three-valued, and the third one matters:

  discriminating  red with the defect planted, green without it.
  vacuous         green with the defect planted. Either the test is
                  measuring nothing, or the plant did not do what it
                  says — a substitution can compile and have no
                  effect. Reported, not deleted, and investigated
                  before it is believed.
  unrunnable      the question could not be put — the plant did not
                  apply, the build failed, or the test is red with no
                  plant at all. That is a defect in the SWEEP. Folding
                  it into pass or fail is how a sweep comes to report
                  on tests it never ran.

Everything runs on the workstation: no daemon to deploy, no target to
claim. The plants are in C++, so each one costs a rebuild.

One defect class is deliberately absent, because no plant here could
answer it: removing the `fsync` from AppendLineDurably leaves the
bytes in the page cache, where every test on this machine still finds
them. Only a real power cut separates "written" from "durable", and
the instrument for that is s5's `test/power_cycle.sh`. What IS planted
is the weaker, testable half — a buffered write, where the record is
not even in the file — and the difference is stated here rather than
left to look like coverage.

  vacuity_history.py run
  vacuity_history.py run --only redact_at_display_time
  vacuity_history.py restore
"""
import argparse
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
CLI = os.path.abspath(os.path.join(HERE, "..", ".."))
BUILD = os.path.join(CLI, "build")
# Whole-file copies of everything a plant touches, taken before the
# edit. The sweep restores BYTES, not patterns: undoing a plant by
# substituting the replacement text back out edits every line that
# happens to match, including ones no plant wrote.
BACKUPS = os.path.join(HERE, ".vacuity_history_backup")


class Plant:
  """One defect, planted deliberately, that a test must notice.

  `defect` says what is broken in the PRODUCT's terms — a plant
  described only by its diff is a plant nobody can check the relevance
  of. `catcher` names the one test that exists to catch it.
  """

  def __init__(self, ident, defect, path, find, replace, catcher):
    self.id = ident
    self.defect = defect
    self.path = path
    self.find = find
    self.replace = replace
    self.catcher = catcher

  def file(self):
    return os.path.join(CLI, self.path)

  def backup(self):
    return os.path.join(BACKUPS, self.path.replace(os.sep, "__"))

  def apply(self):
    """Returns '' on success or a sentence saying why not."""
    with open(self.file(), encoding="utf-8") as f:
      text = f.read()
    n = text.count(self.find)
    if n != 1:
      return (f"the pattern matches {n} times in {self.path}; a plant "
              f"that did not land makes a green run mean nothing")
    os.makedirs(BACKUPS, exist_ok=True)
    shutil.copyfile(self.file(), self.backup())
    with open(self.file(), "w", encoding="utf-8") as f:
      f.write(text.replace(self.find, self.replace))
    return ""

  def restore(self):
    if os.path.exists(self.backup()):
      shutil.copyfile(self.backup(), self.file())
      os.remove(self.backup())


# Test invocations. A gtest filter or the PTY suite; both answer with
# an exit code.
def gtest(binary, filt):
  return [os.path.join(BUILD, "tests", binary),
          f"--gtest_filter={filt}"]


def pty(case):
  return [sys.executable, os.path.join(HERE, "suite_history.py"),
          os.path.join(BUILD, "einheit")]


PLANTS = [
    Plant(
        "redact_at_display_time",
        "the raw command reaches the journal and only the SCREEN is "
        "redacted — the defect the whole design is against, and the "
        "one that looks correct in every screenshot",
        "src/shell.cc",
        "    const std::string recorded =\n"
        "        redaction.redacted ? redaction.line : line;",
        "    const std::string recorded = line;",
        # NOT the gtest disk test: that one drives RedactTokens and
        # AppendEntry directly and never touches the shell, so it
        # stayed green with this planted. The capture ORDERING is a
        # property of the REPL and only the PTY suite reaches it.
        # This is the first pass's finding, kept as the reason the
        # catcher is what it is.
        ("pty", "a_secret_never_reaches_the_journal")),
    Plant(
        "redaction_net_removed",
        "only DECLARED secrets are redacted, so a credential typed at "
        "a verb the tree does not have is written down verbatim",
        "src/redact.cc",
        "    if (IsSecretName(tok) && i + 1 < out.tokens.size()) {\n"
        "      replace(i + 1, RedactReason::NeighbourName);\n"
        "    }",
        "    (void)tok;",
        ("test_redact", "Redact.TheNetCatchesALineThatDoesNotParse*")),
    Plant(
        "schema_secret_ignored",
        "a schema node marked `secret: true` is written down anyway — "
        "the case where only the path knows the value is a credential",
        "src/schema.cc",
        "  return n != nullptr && n->secret;",
        "  return false;",
        ("test_redact", "Redact.TheSchemaRedacts*")),
    Plant(
        "commit_id_from_an_error_reply",
        "a commit id is read out of a FAILED reply, so a rejected "
        "commit is recorded as having produced the one before it",
        "src/confd/commit_reply.cc",
        "  if (r.status != protocol::ResponseStatus::Ok) "
        "return std::nullopt;",
        "  // plant: read it anyway",
        ("test_commit_join", "CommitJoin.An*")),
    Plant(
        "predecessor_by_arithmetic",
        "the commit before #N is computed as N-1 instead of being "
        "taken from the daemon's listing — the exact re-derivation "
        "the counter and rule work both got wrong",
        "src/history_explorer.cc",
        "  for (std::size_t i = 0; i < commits.size(); ++i) {\n"
        "    if (commits[i].id != id) continue;\n"
        "    if (i == 0) return std::nullopt;\n"
        "    return commits[i - 1].id;\n"
        "  }\n"
        "  return std::nullopt;",
        "  if (id <= 1) return std::nullopt;\n"
        "  return id - 1;",
        ("test_history_explorer", "Explorer.Predecessor*")),
    Plant(
        "journal_buffered_not_written",
        "the journal goes through a buffered stream, so a record is "
        "in this process's memory and not in the file until the "
        "process gets around to exiting",
        "src/history.cc",
        "  if (auto r = confd::AppendLineDurably(h.path, record); !r) {\n"
        "    return std::unexpected(\n"
        "        MakeError(HistoryError::IoFailed, r.error().message));\n"
        "  }",
        "  static std::ofstream buffered(h.path, std::ios::app);\n"
        "  buffered << record << '\\n';",
        ("test_history",
         "HistoryJournal.TheRecordIsOnDiskBeforeTheCommandRuns")),
    Plant(
        "torn_tail_parsed",
        "a record with no terminating newline is parsed anyway, so a "
        "command nobody finished typing enters the history",
        "src/history.cc",
        "        if (!terminated) {\n"
        "          if (!line.empty()) h.truncated_tail = true;\n"
        "          break;\n"
        "        }",
        "        (void)terminated;",
        ("test_history", "HistoryJournal.ATornTail*")),
    Plant(
        "join_states_collapsed",
        "\"the commit failed\" and \"this daemon returns no ids\" "
        "render as the same word, so two different boxes read alike",
        "src/history.cc",
        "    case CommitJoin::NoCommitProduced: return \"none\";\n"
        "    case CommitJoin::DaemonGaveNone: return "
        "\"daemon_gave_none\";",
        "    case CommitJoin::NoCommitProduced: return \"none\";\n"
        "    case CommitJoin::DaemonGaveNone: return \"none\";",
        ("test_history", "HistoryJournal.TheFourJoinStates*")),
    Plant(
        "rollback_target_guessed",
        "the browser offers a rollback target it was never given — "
        "the selected commit itself — instead of refusing",
        "src/history_explorer.cc",
        "  if (!prev) {\n"
        "    t.availability = RollbackAvailability::FirstCommit;\n"
        "    return t;\n"
        "  }",
        "  if (!prev) {\n"
        "    t.availability = RollbackAvailability::Available;\n"
        "    t.commit_id = e->commit_id;\n"
        "    return t;\n"
        "  }",
        ("test_history_explorer", "Explorer.EachRollbackRefusal*")),
    Plant(
        "order_unknown_folded_into_empty",
        "\"the daemon could not be asked\" is reported as \"there are "
        "no commits\", so a browser that lost its daemon looks like a "
        "box that was never configured",
        "src/history_explorer.cc",
        "  if (m.commits_unavailable) {\n"
        "    t.availability = RollbackAvailability::OrderUnknown;\n"
        "    return t;\n"
        "  }",
        "  // plant: treat an unaskable daemon as an empty history",
        ("test_history_explorer", "Explorer.RollbackIsRefused*")),
    Plant(
        "replay_sends_the_marker",
        "a redacted line is replayed literally, writing the marker "
        "into the candidate as if it were the password",
        "src/history_explorer.cc",
        "    if (rows[i]->redacted) {\n"
        "      sel.skipped_redacted += 1;\n"
        "      continue;\n"
        "    }",
        "    // plant: replay it anyway",
        ("test_history_explorer", "Explorer.ARedactedLineIsSkipped*")),
    Plant(
        "journal_dedups_retries",
        "a command repeated three times is recorded once, so the "
        "journal understates what was done to the box",
        "src/history.cc",
        "  entry.seq = h.next_seq++;\n"
        "  if (entry.timestamp.empty())",
        "  if (!h.entries.empty() &&\n"
        "      h.entries.back().command == entry.command) {\n"
        "    return h.entries.back().seq;\n"
        "  }\n"
        "  entry.seq = h.next_seq++;\n"
        "  if (entry.timestamp.empty())",
        ("test_history", "HistoryJournal.TheJournalRecordsRepeats*")),
    Plant(
        "history_not_seeded_into_the_reader",
        "the persisted journal is never loaded into the line editor, "
        "so Ctrl-R and the arrows see only this session — a history "
        "file the operator can read and cannot search",
        "src/shell.cc",
        "  reader->SeedHistory(CommandLines(history));",
        "  // plant: never seed the reader",
        ("pty", "ctrl_r_searches_the_previous_session")),
    Plant(
        "up_arrow_unfiltered",
        "the arrow keys walk raw history instead of filtering by what "
        "has been typed, so `show` + up offers the last command "
        "whatever it was",
        "src/line_reader.cc",
        "          return rx_.invoke(\n"
        "              replxx::Replxx::ACTION::"
        "HISTORY_COMMON_PREFIX_SEARCH,\n"
        "              replxx::Replxx::KEY::meta('p'));",
        "          return rx_.invoke(\n"
        "              replxx::Replxx::ACTION::HISTORY_PREVIOUS,\n"
        "              replxx::Replxx::KEY::meta('p'));",
        ("pty", "up_arrow_is_filtered_by_what_was_typed")),
]


def build():
  r = subprocess.run(["cmake", "--build", BUILD, "--parallel"],
                     capture_output=True, text=True, check=False)
  return r.returncode == 0, (r.stdout + r.stderr)[-2000:]


def run_catcher(catcher):
  """Returns (green, detail)."""
  kind, filt = catcher
  if kind == "pty":
    cmd = [sys.executable, os.path.join(HERE, "suite_history.py"),
           os.path.join(BUILD, "einheit")]
  else:
    cmd = gtest(kind, filt)
  r = subprocess.run(cmd, capture_output=True, text=True,
                     timeout=600, check=False)
  out = r.stdout + r.stderr
  if kind == "pty":
    # The suite runs every case; this plant is about ONE of them, so
    # the verdict is that case's line rather than the exit code.
    for line in out.splitlines():
      if line.startswith("== ") and line[3:].strip() == filt:
        idx = out.splitlines().index(line)
        block = out.splitlines()[idx + 1:]
        cases = []
        for b in block:
          if b.startswith("== "):
            break
          cases.append(b)
        green = all("FAIL" not in c for c in cases)
        return green, "\n".join(cases)
    return True, "the named case did not run at all"
  return r.returncode == 0, out[-2000:]


def restore_all():
  for p in PLANTS:
    p.restore()
  if os.path.isdir(BACKUPS) and not os.listdir(BACKUPS):
    os.rmdir(BACKUPS)


def main():
  ap = argparse.ArgumentParser()
  ap.add_argument("action", choices=["run", "restore"])
  ap.add_argument("--only", default=None)
  args = ap.parse_args()

  if args.action == "restore":
    restore_all()
    print("restored")
    return 0

  plants = [p for p in PLANTS
            if args.only is None or p.id == args.only]
  if not plants:
    print(f"no plant named {args.only}")
    return 2

  print("== baseline (no plant) ==")
  ok, detail = build()
  if not ok:
    print("UNRUNNABLE: the tree does not build before any plant")
    print(detail)
    return 2
  for p in plants:
    green, _ = run_catcher(p.catcher)
    if not green:
      print(f"UNRUNNABLE: {p.catcher} is already red with no plant")
      return 2
  print("baseline green\n")

  results = []
  for p in plants:
    print(f"== {p.id}")
    print(f"   defect: {p.defect}")
    why = p.apply()
    if why:
      results.append((p, "unrunnable", why))
      print(f"   UNRUNNABLE  {why}\n")
      continue
    ok, detail = build()
    if not ok:
      p.restore()
      results.append((p, "unrunnable", "the planted tree failed to "
                                       "build"))
      print("   UNRUNNABLE  the planted tree failed to build")
      print(detail)
      continue
    green, detail = run_catcher(p.catcher)
    p.restore()
    if green:
      results.append((p, "vacuous", detail))
      print(f"   VACUOUS  {p.catcher} stayed green with the defect "
            f"planted\n")
    else:
      results.append((p, "discriminating", ""))
      print(f"   discriminating — {p.catcher[0]} went red\n")

  print("== restoring and rebuilding ==")
  restore_all()
  ok, detail = build()
  if not ok:
    print("WARNING: the restored tree does not build")
    print(detail)
    return 2

  d = sum(1 for _, v, _ in results if v == "discriminating")
  v = sum(1 for _, v, _ in results if v == "vacuous")
  u = sum(1 for _, v, _ in results if v == "unrunnable")
  print(f"\n{d} discriminating, {v} vacuous, {u} unrunnable "
        f"(of {len(results)})")
  for p, verdict, why in results:
    if verdict != "discriminating":
      print(f"  {verdict}: {p.id} — {why[:300]}")
  return 1 if (v or u) else 0


if __name__ == "__main__":
  sys.exit(main())
