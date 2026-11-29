# The configure edit lock, and what an external editor does to it

Design note for APPLIANCE_PLAN Tier 1 item 8 — "external editor for the candidate config". The plan asks for this note before the implementation, on the grounds that the picker is not the hard part: the hard part is that an editor session holds the candidate lock for as long as the editor is open, and everything that follows from that.

Written against `cli/include/einheit/cli/confd/edit_lock.h`, `cli/src/confd/edit_lock.cc`, the Runtime semantics in `cli/src/confd/runtime.cc`, and the behaviour already pinned by `cli/tests/test_confd_edit_lock.cc`.

## What the lock is today

One file, `configure.lock`, beside the confd state. `HOLDER` / `SESSION` / `PID` / `AT`, in the same `TAG value` line shape as the store, so it can be read with `cat`. The uncontended acquire is a single `O_CREAT|O_EXCL`, which is the atomic step that makes two processes racing for configure mode resolve to exactly one winner. It lives in a file rather than in a process because a product like s5 embeds its confd `Runtime` in the CLI binary, so two logged-in operators are two processes with two Runtimes and an in-process flag would let both hold a candidate.

Three rules are already right and this note does not touch them. A lock file that cannot be parsed is treated as stale rather than as a permanent lockout — it is a cache of who is editing, not a security boundary. A session that was displaced by `configure force` cannot commit afterwards (`StillHoldsLock`), so the operator who was locked out cannot clobber the work of the one who took the lock. And `ReleaseEditLock` only removes a lock whose session id matches, so a displaced session does not delete the thief's lock on its way out.

## Finding 1 — the PID in the lock is the daemon's, not the operator's

`HandleConfigure` writes `want.pid = ::getpid()`. In the **embedded** deployment that is exactly right: the Runtime lives inside the operator's own CLI process, so "the lock dies with the session" is true by construction, and an SSH connection that drops kills the pid the lock names.

In the **daemon-hosted** deployment it is a no-op. `f-confd` is a long-lived daemon with a state directory; every lock it writes carries the daemon's own pid, and the daemon is alive by definition whenever anybody is around to read the lock. `EditLockHolderAlive` therefore answers `true` forever, `AcquireEditLock` never reaches its reclaim path, and the stale-lock rule — the thing that exists precisely so a dead session does not wedge the box — cannot fire on the only deployment where the common failure is a client dying.

So on a daemon-hosted confd, today, an SSH drop mid-`configure` wedges configure mode until somebody runs `configure force`. And `configure force` discards the candidate (Finding 3).

**The fix is that the lock must name the client, and liveness must be asked of the client.** The `configure` request carries the client's pid, its process start time, and a host identity; the Runtime records them beside the daemon pid. The start time is not decoration — a pid alone is recycled, and a recycled pid makes a dead holder read as live for the rest of the box's uptime.

## Finding 2 — liveness is three-valued, and pretending otherwise is the bug

A boolean `alive` has nowhere to put "this client is on another machine and I cannot probe it", which is what a CurveZMQ remote session is, and nowhere to put "this lock was written by a client too old to say who it was". Both currently collapse into `alive`, which is the safe direction but is not the same as being true, and an operator who is told "held by karl" cannot tell whether karl is typing or whether karl's laptop went into a tunnel forty minutes ago.

`HolderLiveness` is therefore `kAlive` / `kGone` / `kUnknown`:

- no client identity recorded → fall back to the daemon-pid rule, which is right for the embedded product and honest about being a fallback;
- client host is not this host → `kUnknown`, because a remote pid is not a pid we can ask about;
- client pid present and local → probe `/proc/<pid>`, compare the recorded start ticks, and answer `kAlive` or `kGone`.

`kUnknown` still refuses, for the same reason it did before: refusing is the safe answer when we cannot tell. What changes is that the refusal says **which** of the three it is, so the operator deciding whether to force knows whether they are displacing a person or a corpse.

Idle time — how long since the holder's session last sent anything — is **reported and never acted on**. An external editor session is silent by construction: the CLI is blocked in `waitpid` on the editor and sends nothing for as long as the operator is typing. An idle timer would expire exactly the sessions this feature exists to support, and a slow operator losing twenty minutes of work to a clock is a worse outcome than a lock that has to be released by hand. Idle time is a number the operator uses to make that decision; it is not a number the box uses to make it for them.

## Finding 3 — force discards, and with an editor in the flow that becomes unacceptable

`ConfdEditLock.ForcedTakeoverDiscardsThePreviousCandidate` is a test asserting today's behaviour, and today's behaviour was defensible: a candidate was a handful of `set` lines the displaced operator could retype. An external editor changes the size of the loss. The plan says it plainly — force-release must not become a way to silently discard someone's edits — and the specific reason it is tempting to get this wrong is that on this box **the operator forcing the lock is very often the same person whose dead session holds it**. They dropped their SSH connection, they logged back in, and the box asks them to destroy their own work to get back in. Whatever the mechanism is, it must not require that answer.

**Force stashes.** Before a forced takeover overwrites the lock, the displaced session's candidate is written out as a saved configuration under a reserved, self-describing name — `stash-<holder>-<timestamp>` — through the config-file surface confd already has (`save` / `load merge|replace`, `ValidConfigName`, `WriteConfigFile`). Reusing that surface rather than inventing a stash format means the recovery verb already exists, already validates names, already writes atomically, and already appears in `show configs`. The takeover response and the audit record both name the stash, and the displaced operator's next `configure` is told the stash is there.

There are two halves, because there are two deployments:

- **Daemon-hosted (one Runtime, many clients):** the displaced candidate is in this Runtime's memory, so `configure force` stashes it directly.
- **Embedded (many Runtimes, one state directory):** the displaced candidate is in another *process's* memory and this Runtime cannot reach it. There the loser stashes its own candidate the moment it discovers it lost — `LockLostResponse` is already that funnel — and its refusal names the stash instead of only naming the thief.

**Whose edits survive, stated once:** the thief's. The thief holds the lock and is the only session that can commit. The displaced operator's edits survive as a **named saved configuration, not as a live candidate**, and both operators are told so — the thief in the takeover message, the displaced one at their next `configure` and in the refusal they get if they try to commit. Nothing is silently discarded, nothing is silently merged, and at no point are two candidates live at once.

## Finding 4 — `f`'s policy candidate has no lock at all

The framework's lock protects a confd candidate. `f` has two configuration documents and only one of them goes through confd. `apply system` drives `system.yaml` through `f-confd` and gets the lock. `configure` / `commit` / `rollback candidate` drive the **firewall policy** — the `.fw` files — and that lifecycle lives entirely in `f/adapters/cli/src/transport.cc` as a per-process `candidate_.active` bool with a map of file snapshots.

Two SSH sessions are two `einheit-f` processes. Both enter configure. Both snapshot `/etc/f/*.fw`. Both edit the same files, and because `f`'s candidate *is* the file on disk, each operator's editor is showing them the other's half-finished work. The second `commit` compiles whatever is on disk, and afterwards either operator's `rollback candidate` writes back **their** snapshot — silently reverting a policy the other one committed. Nothing on the box detects any of it.

This is the item that most needs the external editor to wait for it: an editor session is long, so the window in which two operators overlap stops being a race and becomes the normal case.

**`f`'s policy candidate adopts the framework lock.** `AcquireEditLock` / `ReadEditLock` / `ReleaseEditLock` are free functions over a state directory, so `f` uses them directly without standing up a confd Runtime. One lock implementation, one file format, one set of semantics.

It also lands the stale-session case correctly for free, and the reason is worth stating because it is the mirror image of Finding 1: `f`'s policy transport runs **inside** `einheit-f`, so the pid the lock records is the operator's own login process. An SSH connection that drops kills it, and the next `configure` reclaims the lock silently and says in the audit record that it did. That is the deployment the original pid rule was written for, and it is right here for exactly the reason it is wrong in `f-confd`.

## Finding 5 — validate-on-save, and what "left intact" has to mean

`HandleEdit` runs the editor and returns. The first validation is `commit`'s `fwl check`. By then the broken text has been on disk in `/etc/f/rules.fw` for however long the operator took, which is the file `reload firewall` reads, the file `fd` reads on a cold start, and the file the other operator's editor is showing. A rejection at commit time is a rejection after the damage.

The editor therefore runs **on a scratch copy**, not on the candidate:

1. copy the target into a per-session scratch directory;
2. run the editor on the scratch file;
3. `fwl check` the scratch file;
4. only on a clean check, write it over the candidate;
5. on a failed check, the candidate is byte-for-byte what it was, and **the operator's text is kept** — the scratch path is named in the refusal and `edit --retry` reopens it.

Point 5's second half is the one that is easy to leave out. Refusing a broken save and deleting the broken text turns validate-on-save into a reason to avoid the editor. The refusal must cost the operator a compile error, not their session.

"Left intact rather than half-applied" is a claim about bytes and is tested as one: a control proves a good save reaches the candidate, and the broken save's refusal is checked against the candidate's contents, not against the absence of an error.

## What this note does not do

It does not add an idle expiry, for the reason in Finding 2. It does not make the lock a security boundary — an operator who can write the state directory can take configure mode, and a product that needs more than that needs roles, not a better lock file. It does not attempt a merge: two candidates never become one, they become a candidate and a stash, and the operator decides.

And it leaves one thing open on purpose. A lock whose client is `kUnknown` — a remote session over CurveZMQ — can only ever be released by hand. Making that probeable means the client heartbeating over the transport, which is a protocol change and a liveness model of its own, and it should be designed when a remote confd session is a thing somebody actually has rather than guessed at now.
