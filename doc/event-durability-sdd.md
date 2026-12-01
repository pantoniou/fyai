# Software Design Document: Durable event delivery

- **Project:** pantoniou/fyai
- **Status:** Design. Nothing here is built. It rests on the event core
  (`src/events/fyai_evcore.[ch]`, `doc/event-sources-sdd.md`), on attached
  sources (`doc/event-attach-sdd.md`) and on the store: the arena, the CASed
  root and the ref log (`doc/branching.md`, `fyai_publish_root()`).
- **Repository path:** `doc/event-durability-sdd.md`
- **Verified against the code** (HEAD `4b183f25`): the claims about the store
  that this design relies on were checked, by reading the code and by
  measurement; section 13 lists each with its evidence, and where a claim was
  wrong the design below already carries the fix.

## 1. Problem

Event delivery is at-least-once only for a source that can resend. Where an
event is lost or doubled today:

1. **Built-in sources** (`fleet`, `agents`, `monitor`, and the sub-agent and
   supervisor events) live in the session. An event accepted but not yet
   published dies with the session, and nothing resends it.
2. **The queue of accepted events** is in memory until the next turn.
3. **The seen-id ring** is in memory, so a resend after a restart is
   delivered twice even if the first copy is in the transcript.
4. **The cursor of an attached source** is a separate file
   (`.fyai/sources/NAME.cursor`). Publishing a turn and writing the file are
   two writes: a crash between them replays an event that is already in the
   transcript.
5. **A conversation event handed to a member** through `remote_deliver` is
   lost if the member ends before it publishes. The owner is told, and only a
   source that resends can recover.

## 2. Principle

The store already has the guarantee we need. The root is published with a CAS
(`fyai_publish_root()`), the ref log keeps the earlier roots, and a state that
was not committed is rolled back by the view machinery. **Nothing is fsynced
by the event path.** An event is durable when a root that contains it has been
published, with exactly the guarantee that a turn has. If a crash loses the
last uncommitted writes, the loss is a rollback to a consistent root, and the
protocol below is built so that a rollback is always safe.

## 3. The inbox

Each branch gets an **inbox**: a mapping from delivery key to delivery, in the
arena, committed with the branch by the same root CAS that commits its head.
It is a member of the branch's **store**, next to `config`, `pending`, `fleet`
and `tasks`, and not a key of the branch entry:

```
branch entry: { head, updated, op, from, prev, project?,
                store: { config, catalog, todos, pending, skills, ..., inbox: {
                         KEY: {source, id, kind, principal, trust, cursor,
                               received, data} } } }
```

The entry itself is built from a fixed list of members
(`fyai_branch_build()`), so a key added to the entry would be dropped by the
next publish. The store is open: a member that a fyai does not know is carried
through every publish and every merge (section 13, items 1, 2 and 4).

- **Accept.** The core adds the event to the inbox of the branch that will
  receive it, and the next publish of that branch commits it. The
  **accepted** ack goes out after that publish, never before. Events that
  arrive together are committed by one publish (a batch). A commit costs a
  barrier (section 8), so it is made only for an event that nobody can
  resend (section 6).
- **Publish.** The turn that carries the events is published in the **same
  root** that removes its deliveries from the inbox and records them in the
  turn (section 3.1). The CAS makes this atomic: in every committed root an
  event is in the inbox, or in a turn, and never in both and never in
  neither. The **published** ack goes out after that publish, as it does
  today (`fyai_waitq_published()` runs after the publish succeeds).
- **Crash.** On a restart the last committed root is the state. Events in its
  inbox were accepted durably and are replayed; events that were only in
  memory were never acked as accepted, so their source still holds them and
  resends. For an in-process source nothing is owed: it died with the session
  and states such as the fleet's are asked for again at attach.
- **Staged like `pending`.** The session stages the inbox for its publish as
  `fyai_pending_stage()` stages the pending table, through `bstate->store`,
  which a publish consumes. Replay at start is the counterpart of
  `fyai_pending_restore()`.
- **A fork starts empty.** `fyai_branch_create()` copies the whole store of
  its start point, unknown members included, and clears only `created`,
  `cwd`, `description`, `agent` and `import`. The inbox must be cleared there
  too, or a branch forked from a conversation with waiting events would replay
  them. (The same copy carries `pending` and `tasks` today; that is not
  changed here.)
- **Code the member needs:** a field `inbox` in `struct fyai_branch` and its
  decode and store-build lines, and a containment check for it in
  `fyai_branch_entry_contained()`, which checks the known members only.

### 3.1 Deliveries: the unit under a turn

The unit of durability is a **delivery**, one event handed to one branch. A
turn carries several: the events that waited when it was built, from several
sources, in the order they were accepted. The store therefore has three
levels, and the granularity of each is its own:

```
branch entry
  inbox: { DELIVERY-KEY: delivery }          deliveries not yet in a turn
  head -> turn -> deliveries: [ delivery ]   deliveries that this turn took
```

A **delivery** is `{source, id, kind, principal, trust, cursor, received,
data}`. Its key in the inbox is `source` and `id` together, because two
sources may use the same id. The record is the same in the inbox and in the
turn: publishing moves the entries, it does not rewrite them.

- **A turn takes a set.** It takes the inbox deliveries in accept order, up to
  a limit per turn (a safety cap, default 64; the rest wait for the next turn).
  The order is kept per source, so the cursor of a source moves forward only.
- **One commit, many acks.** The root that publishes the turn removes all its
  deliveries from the inbox. After it, each delivery is acked on its own, in
  order, with its own cursor; the credits come back together. An event whose
  turn did not publish is not acked, whatever its neighbours did.
- **Cursor per source.** The cursor of a source is the cursor of its last
  delivery in the newest turn that has one. It is derived, not stored apart,
  so the `.cursor` file goes away and the window of item 4 closes.
- **Dedup after a restart.** The seen ring is rebuilt from the keys of the
  inbox and of the deliveries of the most recent turns, as far back as the
  ring is long. A resend of a delivery that is in a turn is dropped.
- **Audit.** `fyai events` can list the deliveries of a turn and say which
  source and id each came from.
- **Several turns, one delivery.** A retry of a turn (a rollback after a
  failed publish) takes the same deliveries again: they leave the inbox only
  in the root that publishes the turn, so they cannot be lost between.
- **Where in the turn.** A turn is `{previous, messages, metadata, ...}`; the
  deliveries go in `metadata.deliveries`, a sequence, with the index of the
  message that holds each. `metadata` already carries per-turn provenance, and
  the merge, rebase and relink code keeps it (it re-assocs `previous` and does
  not rebuild the turn). A compaction starts a new chain, so the ids of the
  compacted turns leave the dedup window; that is accepted.
- **Size.** The arena dedups equal strings and shares equal values, so a
  delivery that moves from the inbox to the turn is one stored value
  referenced twice; the repeated `source`, `kind` and `principal` cost
  nothing.

### 3.2 Two writers

A branch can be written by more than one process: the session that runs on it
and the owner that accepts an event for it. They are independent writers, as a
second invocation is: each process maps the arena itself, and the CAS of the
root arbitrates.

- **The session** publishes through `fyai_publish_state()`. On a lost CAS it
  reconciles: when the other writer left the head alone, the store merges
  three ways key by key (`publish_store_merge()`, `store_merge3()`), and
  unknown members are merged and kept. Two writers that each add a key to the
  inbox give the union, also when the inbox did not exist before; a removal
  by the session and an add by the owner give both. No `branch/on_conflict`
  decision is involved unless both changed the same key differently.
- **The owner** cannot use `fyai_publish_branches()`: on a lost race it
  reapplies the table delta only if the entry did not change
  (`branches_delta_apply()`), and otherwise fails with "changed concurrently;
  nothing was written", which a session that publishes a turn would trigger
  every time. The owner needs a primitive of its own, `fyai_inbox_add(branch,
  deliveries)`: read the entry, add the keys to its store, build the entry,
  publish, and on a lost CAS read again and redo it, a bounded number of
  times. It never moves the head, so the session's reconcile always takes the
  merge path.
- **Ref log.** Each such publish makes an entry in the ref log of the branch.
  The primitive uses the amend operation (`FYAI_BRANCH_OP_AMEND`, as
  `pending_publish()` does), which replaces the previous entry and does not
  lengthen the log.
- **The session notices** the owner's commit when it follows the branch
  (`fyai_branch_follow()`): at the start of every turn, and on a 500 ms timer
  while the session is idle (`interactive_follow_cb`, `sdk_follow_cb`). It
  rereads the root, sees that the entry of its branch moved, and merges the
  store into `bstate->store`. Follow reports only the head and the
  configuration today; it needs a third flag, `FYAI_FOLLOW_INBOX`, so that an
  idle session wakes for new deliveries. The owner's wake request makes it
  immediate; the timer is the fallback.
- **A branch that was never stored** cannot be published to (a publish of a
  branch with no state is skipped, and a fresh session stores nothing until its
  first exchange). The owner creates the branch first, as it does for a
  conversation (`fyai_branch_create_empty()`).

## 4. Delivery to a member

For a conversation event the owner today sends the text to the member's
worker with `remote_deliver` and the member's ack travels back. With an inbox:

1. The owner commits the event to the **member's branch inbox**. The member
   need not run. The owner's **accepted** ack to the source goes out after
   that commit.
2. The owner tells the server to wake the member, as it does when it starts
   one. A running member sees the inbox change when it follows
   the branch (within 500 ms when idle, and at the start of every turn), or
   immediately through the wake request.
3. The member takes the inbox events into a turn, publishes it, and the owner
   (watching the branch) sends **published**.

If the member ends, nothing is lost: its branch holds the event, and the next
start replays it. `remote_deliver` keeps its job for a message to a running
session that has a reply channel; the inbox is what makes the event durable.

## 5. Acks, in order

| Level | When | Durable? |
|---|---|---|
| received | the core has the event | no |
| accepted | a root with the event in the inbox is published | yes |
| published | a root with the turn, and the event out of the inbox, is published | yes |

The **accepted** commit exists only for the durable kinds of section 6. A
source that needs to hear only one ack (the `fyai/events` extension, with its
cursor) gets **published**, as today; the cursor moves then. The two-level
ack of `session send` (`accepted`, then `--wait` for published) gains a real
meaning at the first level.

## 6. Which events

A commit is not free (section 8), so the inbox is for the events that nobody
can resend:

- **Always durable:** events of the built-in sources (`fleet`, `agents`,
  `monitor`, `subagents`), and an event handed to a member for a conversation.
- **Not committed on accept:** events of an MCP or attached source. The source
  holds the event until the **published** ack and resends after a loss; the
  ring rebuilt from the turns keeps the resend from doubling. These sources
  hear one ack, as today.
- A kind may set `durable: false` for events that are only worth delivering
  live, and a source may ask for `durable: true` to get the **accepted** ack
  of section 5 for its events.

The existing `pending` table already stores text of events, but only those
without an ack (`fyai_events_pending()` skips the events that carry an ack
callback, which is every event of the core), and it is process-local: its
merge keeps the value of the session that holds it. It cannot take the writes
of an owner, which is why the inbox is a separate member.

## 7. Age

A replayed event can be hours old. Each record keeps the time it was received,
and the text for the model says so when it is older than a threshold (default
one minute): `[event 'x/k'] id (received 3 h ago)`. A kind may set `max_age`;
an older event is dropped at replay, with a trace, and the source is told
(`dropped`).

## 8. Cost

The event path adds **no explicit fsync**. A root publish is not free, though:
`fyai_publish_state()` publishes with `FY_ALLOC_REFS_CHECKPOINT`, and the
durable allocator then runs `msync(MS_SYNC)` over the content and index
regions before it swaps the root (`fy_durable_op_refs_publish()`). That barrier
is what makes a published root consistent, and it is what an inbox commit pays.

Measured with `FYAI_PROFILE=1` on a publish that moves no head (a setting
change, which builds the entry and the root as an inbox commit would):

| Disk | build | CAS with barrier | publish total |
|---|---|---|---|
| nvme, ext4 (`/`) | 0.15 ms | 0.8 to 1.7 ms | 1.3 to 2.2 ms |
| second nvme, ext4 (`/mnt/980-linux`) | not shown | 5.2 to 14 ms | 5.7 to 14.5 ms |

The build (entry, branch table, root) is under a quarter of a millisecond; the
barrier is nine tenths of the cost. Therefore:

- **Batch.** One commit for the events that arrive together; a Slack burst is
  one barrier.
- **Commit only what must be.** Section 6: the events of a source that can
  resend are not committed on accept, so the common case adds no commit, and
  the turn publish that moves deliveries out of the inbox costs nothing extra.
- **Size.** An event stays in the inbox only until its turn publishes; the
  arena shares the value with the turn.

## 9. Compatibility

A branch without the member has an empty inbox. An older fyai that does not
know `inbox` ignores it when it reads, carries it through its own publishes
(the store is rebuilt from the previous store with only the known members set)
and through a merge, so it does not lose queued deliveries; it only never
replays them. The root version does not change, and the root carries no
checksum that a new member could break (section 13, item 1). A turn with
`metadata.deliveries` is ignored by an older fyai in the same way.

## 10. Tests

Hermetic, with a store that a killed process leaves:

- an event accepted and the process killed with SIGKILL before the turn: the
  restart replays it, once;
- a resend after the restart of an event already in a turn: dropped;
- an attached source: the cursor in the attach answer is the one of the last
  published turn, with no `.cursor` file;
- a conversation event for a member that is not running: the owner commits,
  the member starts, takes it, publishes;
- two writers: the owner adds events while the member publishes a turn: both
  survive the merge;
- a built-in source event (an agents message) and a fleet state change
  survive a crash of the receiving session;
- an old event is marked old in the text, and dropped by `max_age`;
- the usual: default text unchanged, rollback of an uncommitted state.

## 11. Work, in order

1. The inbox field, its commit with `fyai_publish_root()`, the replay at
   start, and the ids in turns; the dedup ring rebuilt from them. Built-in
   and in-process sources only.
2. The two-level ack on the real commits; the cursor of attached sources from
   the turn; the `.cursor` file removed.
3. Delivery to a member through its inbox, with the wake request.
4. Age and `durable`/`max_age` per kind.

## 12. Open questions

- **Who wakes a stopped member?** The owner asks the server to start it, as
  `session send` does for a stored session. If no server runs, the event waits
  in the inbox until the next start of that branch.
- **Several inbox writers for one branch** beyond owner and session (a
  supervisor, another owner): the merge above covers them, but a limit on the
  inbox size (default 1000 events) should refuse with a reason before it
  grows without bound.
- **The ring size** after a restart: the ids of the last 256 turns' events
  may be more than the in-memory ring holds; the rebuild should read as far
  back as the ring size and no further.

## 13. What was verified

Each claim the design relies on, with the evidence (`HEAD 4b183f25`).

1. **Root validation: partly.**
   - There is **no root integrity checksum**. `fyai_root_build()` says so
     (`src/store/fyai_storage.c`, the comment at 127-137); the earlier text of
     this document was wrong. `fyai_root_validate()` checks the shape (a
     mapping, the version, containment in the arena) and the containment of
     the **known** members of each branch entry (`fyai_branch_entry_contained()`,
     183-221). A member it does not know is not checked and not rejected.
   - The branch entry is built from a fixed list (`fyai_branch_build()`,
     `src/store/fyai_branch.c`, 682-701): a key added to the entry is dropped
     by the next publish. The store is open: `fyai_branch_store_build()`
     (443-462) starts from the previous store and sets the known members.
     Hence the inbox is a store member (section 3).
   - Places to touch: `struct fyai_branch` and its decode/build
     (`fyai_branch.h`, `fyai_branch.c` 335-395, 443-462), the containment list
     in `fyai_branch_entry_contained()`, the clear in `fyai_branch_create()`
     (1289-1330), and `store_merge3()` only if the inbox needs a special rule
     (it does not: section 3.2).
   - Turns accept extra keys; `metadata` already exists
     (`fyai_make_turn()`, `fyai_turn_meta_set()`, `src/core/fyai_turn.c`).
2. **Merge: verified.** `store_merge3()` (`fyai_branch.c`, 575-660) is generic
   over mapping keys, descends key by key, and has special rules only for
   `pending` (ours wins) and `todos`. Two adds of different keys, with or
   without a pre-existing mapping, give the union; a removal and an unrelated
   add give both. `publish_reconcile()` (`fyai_storage.c`, 1806-1870) takes
   this merge path whenever one side left the head alone. A conflict arises
   only when both changed the same key differently, and then
   `branch/on_conflict` decides (`publish_store_merge()`, 1728-1803). The
   conflict path text is limited to 256 bytes; a key longer than that only
   shortens the report.
   - **But** `fyai_publish_branches()` (2166-2260) does not merge the store: on
     a lost race it fails if the entry changed. The owner needs its own
     primitive (section 3.2).
3. **Follow: verified, with a gap.** `fyai_branch_follow()` (`fyai_storage.c`, 1894-1950) rereads
   the root and, if the entry of the branch moved and the session has no
   unstored turns, merges the store into `bstate->store`. It runs at the start
   of every turn and from a 500 ms timer when the session is idle
   (`src/core/fyai.c` 3513-3618, `src/remote/fyai_claude_sdk.c` 5384-5427).
   Another process can publish to the entry safely: each process is an
   independent writer, and the session's next publish reconciles
   (`storage_branch_moved()` forces the reconcile even if the CAS would win).
   The gap: follow reports only `FYAI_FOLLOW_HEAD` and `FYAI_FOLLOW_CONFIG`.
   It needs `FYAI_FOLLOW_INBOX`.
4. **Older binary: verified.** An older fyai ignores unknown store members on
   read (`fyai_branch_decode_store()` reads known keys only), keeps them on its
   own publish (the store is rebuilt from the previous store) and through a
   merge. It drops an unknown **entry**-level key at the next publish; that is
   why the inbox is not one.
5. **Existing queue: partly reusable.** The branch store already has a
   `pending` member with rows of kind `event`, staged at every publish
   (`fyai_pending_stage()`, `src/tools/fyai_pending.c`) and restored at start
   (`fyai_pending_restore()`). It cannot hold core events: `fyai_events_pending()`
   (`src/loop/fyai_waitq.c`, 346-363) skips every event with an ack, and its
   rows are only `{kind, text}`; it is stamped with the pid of its owner and
   merged as "ours wins", so a second writer's rows would be lost. The
   staging and restore mechanism is the pattern to follow. The waitq already
   keeps the set a publish must acknowledge (`delivered`,
   `fyai_waitq_published()`), which is the set of deliveries of the turn.
6. **Cost: measured, and worse than assumed.** Publishing is dominated by the
   `msync(MS_SYNC)` barrier of `FY_ALLOC_REFS_CHECKPOINT`
   (libfyaml `fy_durable_op_refs_publish()`), not by building the root.
   Section 8 has the numbers. One publish per turn today
   (`fyai_publish_state()`), plus the amend publishes of `pending`.
