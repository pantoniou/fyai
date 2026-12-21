# Software Design Document: Durable event delivery

- **Project:** pantoniou/fyai
- **Status:** Steps 1 to 4 are built (sections 14 to 17): the inbox, the
  lanes and fences, the replay, the accept commit and the `inbox` command,
  for the built-in sources, the cursor of the sources that send again in
  the store, the delivery of conversation events through the inbox of the
  member, and the age of a delivery that waited (a note for the model, and
  `max_age` after which it is not delivered). It rests on the event
  core (`src/events/fyai_evcore.[ch]`, `doc/event-sources-sdd.md`), on
  attached sources (`doc/event-attach-sdd.md`) and on the store: the arena,
  the CASed root and the ref log (`doc/branching.md`, `fyai_publish_root()`).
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
4. **The cursor of an attached source** was a separate file
   (`.fyai/sources/NAME.cursor`). Publishing a turn and writing the file were
   two writes: a crash between them replayed an event that is already in the
   transcript. (Gone in step 2: section 3.3.)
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

## 3. Lanes, the inbox and the fence

A delivery is one event handed to one branch. The deliveries that a session
accepts for its branch are written in **lanes**.

- A **lane** is one writer of deliveries into a branch: a built-in source of
  the session (`agents`, `fleet`, `monitor`, `subagents`; a supervisor's
  message is a delivery of `agents`), and later an owner (the conversation
  lane of step 3). The name of the lane names its writer, and **a lane has
  one writer**: two writers must not share one.
- Each accepted delivery takes the next integer **seq** of its lane,
  1, 2, 3, ... (61 bits, one inline value). It is numbered when the core
  accepts it, in memory.
- The branch holds two members of its **store**, next to `config`, `pending`,
  `fleet` and `tasks`, and not keys of the branch entry:

```
store: { ..., inbox: { LANE: { "SEQ": {id, kind, principal, trust,
                                       received, data, text} } },
              fence: { LANE: SEQ } }
```

- The **fence** of a lane is the seq of the last delivery that a turn took:
  a delivery whose seq is at most the fence of its lane **is in a turn**, and
  one past it **waits**. Nothing is removed per id for correctness: the
  fence alone says what is done.
- A **turn** records the fence that it passes: its metadata has
  `fence: {LANE: SEQ}`, the audit copy, so that the head says what it holds
  without the store.

Why lanes and a fence, and not an inbox that removes each delivery: a turn
takes several deliveries from several sources, so removing each id would be
as many edits as the turn has deliveries, and the atomic rule "in the inbox or
in a turn, never both and never neither" would hold over a set of keys. With a
fence it is **one integer per lane in the same root CAS that publishes the
turn**. The two writers of a branch touch different keys, so the generic store
merge unions them: the session that runs the branch advances `fence/LANE`,
and the writer of a lane adds `inbox/LANE/SEQ`. A delivery is acked when the
fence passes its seq, and the cursor handed back is that integer.

The entry itself is built from a fixed list of members
(`fyai_branch_build()`), so a key added to the entry would be dropped by the
next publish. The store is open: a member that a fyai does not know is carried
through every publish and every merge (section 13, items 1, 2 and 4). That
also decided where the members live: moving them to the entry would need the
merge of the entry extended, and the store merge is already generic.

- **Accept.** The core numbers the delivery, builds its entry and queues the
  event. The next publish of the branch stores the entry; if none comes
  first, a flush of the loop publishes (`fyai_inbox_flush()`, deferred), so
  events that arrive together are one commit. The **accepted** ack of a
  message of `agents` goes out after that commit. A commit costs a barrier
  (section 8), so it is made only for an event that nobody can resend
  (section 6). A branch that is not stored yet cannot be published to: its
  deliveries are in memory until the first exchange stores it.
- **Take.** A turn takes the queued events in accept order, so a lane's
  deliveries enter the head in seq order, in turns whose metadata records the
  fence.
- **Publish.** The root that stores a head holds the fence of every delivery
  that the head records, and the entries below the fence leave the inbox in
  that root (a lane's own writer prunes: they are garbage, since the fence
  already says they are done). The fence of a lane passes only deliveries
  that the **head of the publish holds**: a turn still in flight is not in
  the head that a checkpoint or a flush stores, and its deliveries stay. The
  **published** ack goes out after the publish, as it does today
  (`fyai_waitq_published()`).
- **Crash.** On a restart the last committed root is the state. A delivery
  past the fence of its lane in the inbox was accepted durably and is
  replayed; a delivery that was only in memory was never acked as accepted.
  A lane restarts at the larger of its fence and its last stored seq, plus
  one, so a new delivery never takes the number of one that waits.
- **A fork starts empty.** `fyai_branch_create()` copies the whole store of
  its start point, unknown members included, and clears `created`, `cwd`,
  `description`, `agent`, `import` and now `inbox` and `fence`: a branch
  forked from a conversation with waiting deliveries does not replay them.
- **Code:** `inbox` and `fence` in `struct fyai_branch` with their decode and
  store-build lines, a containment check in `fyai_branch_entry_contained()`,
  the staged deltas `inbox_add` and `fence_adv` in `struct fyai_branch_state`
  that `fyai_branches_commit()` applies to the store of the entry it builds
  (`fyai_inbox_apply()`), and the module `src/events/fyai_inbox.[ch]`.

### 3.1 Deliveries, in the turn and in the queue

A queued event that is a delivery carries its lane, its seq, the entry the
inbox stores for it, and whether a stored root holds it. The record is one
arena value: the entry is the same value in the inbox, in the queue and in
the arena dedup. A turn that takes an event writes `metadata.fence`
(`fyai_turn_event_meta()` in `fyai_turn_append_event()`); an event that a
`wait` call took has no turn node of its own, and the next publish passes it.

- **Replay.** At the start and when the session follows its branch
  (`fyai_branch_follow()`, every turn start and a 500 ms timer while idle),
  the entries of the current entry past the fence and not held by the
  session are queued, in seq order per lane, and `FYAI_FOLLOW_INBOX` is
  reported. The queue wakes an idle session. A lane that this session starts
  replays its own entries first, before it numbers a new one, so order inside
  a lane holds. A one-shot run (`fyai -b B PROMPT`) restores the inbox at its
  start, but takes no events, so what it finds stays for the next session.
- **Ids of sources that resend.** The fence does not replace id dedup: a
  source that sends an event again (an MCP or an attached source, which the
  ops table marks `resends`) gets a new seq for the resend. Its turns keep
  the compact id, `metadata.seen: {SOURCE: [ID]}`, and a session reads the
  ids of its head back, as far back as the ring is long (256 ids, at most 4096
  nodes), the first time it is asked, so the resend of an event that a stored
  turn holds is dropped. A built-in source never resends and needs only the
  fence.
- **Audit.** `fyai inbox list [BRANCH]` lists what waits, and
  `fyai inbox list --fences` the fence of each lane, as the published root
  has them (`--root` pins the state).

### 3.2 Two writers

A branch can be written by more than one process: the session that runs on it
and a writer of another lane. They are independent writers, as a second
invocation is, and the CAS of the root arbitrates.

- **The session** publishes through `fyai_publish_state()`. Its staged
  changes are deltas, `inbox_add` and `fence_adv`, applied at each attempt to
  the store of the entry the publish builds on, so a lost CAS that merged
  another writer's change loses nothing. On a lost CAS it reconciles; the
  store merges three ways key by key (`publish_store_merge()`,
  `store_merge3()`), and the unknown members of a store are merged and kept.
  Two writers that each add a key to the inbox give the union; a fence of the
  session and an add by another lane are different keys.
- **A writer outside the session** uses `fyai_inbox_add()`: read the root,
  take the next seq of the lane from the fence and the lane's stored seqs,
  add the key, build the entry, publish, and on a lost CAS read again and redo
  it, up to 16 times. It never moves the head, so the session's reconcile
  takes the merge path. `fyai inbox add BRANCH LANE TEXT` is that primitive
  by hand. It cannot use `fyai_publish_branches()`: on a lost race that
  function reapplies a table delta only if the entry did not change, and
  otherwise fails with "changed concurrently".
- **The session notices** the commit when it follows the branch, and takes
  the delivery as an event.
- **A branch that was never stored** cannot be published to; the owner
  creates the branch first, as it does for a conversation
  (`fyai_branch_create_empty()`).

### 3.3 The cursor of a source

The cursor of a source that sends again (an MCP or attached source, which
holds an event until fyai acknowledges it) is a store member beside the fence:
`cursor`, a mapping from the name of the source to the cursor that it gave the
newest event that fyai stored. It is written by the root that stores the turn
that holds that event, as the fence of its lane is, so no root holds a turn
without the cursor of its events, and no root holds a cursor of an event that
no root holds. It replaces the file `.fyai/sources/NAME.cursor`.

- **Events that the owner takes in a turn.** The event has the seq of a lane
  of its source, with no entry in the inbox (the source holds the event, so
  the owner does not). The fence of the lane passes it with the turn, and the
  cursor of the newest event that the fence passes goes in the same publish.
- **Events that went to a member of a conversation.** The owner has no turn
  for them: the member's branch holds the event. The member's `published` ack
  is a note on the owner (`fyai_inbox_note_cursor()`), and the next publish of
  the owner's branch stores it, by a flush on the loop. The window between the
  member's turn and that flush is the one in which a crash of the owner makes
  the source send the event again: it can be delivered twice, and the source
  is told the cursor of the last stored event. Delivery through the member's
  inbox (section 4, step 3) closes it.
- **The branch is stored for it.** A session whose branch was named with
  `-b` and has no exchange yet does not store the branch; a delivery or a
  cursor that waits is state, so the publish stores the branch, empty as it
  is. (The root session of `fyai -b NAME serve` is the case.)
- **Reading.** The attach and `initialize` of a source read `cursor` of the
  entry that the session last read or wrote, and a note not stored yet is
  newer.

**After step 9 of `doc/mcp-modern-plan.md`** (plan §9.6). A source of the
Events extension can have more than one subscription: one per pair of event
type and arguments. The member `cursor` then maps the name of the source to a
mapping from the subscription key to its cursor:

```
store: { ..., cursor: { SOURCE: { KEY: CURSOR } } }
```

- The key is the event type name when the arguments are `{}`, else the name,
  `#`, and the first 12 hex digits of SHA-256 of the canonical JSON of the
  arguments.
- `fyai_inbox_cursor()` and `fyai_inbox_note_cursor()` take the key.
- The stored cursor of a key is the cursor of the newest event of that
  subscription that the published turn holds. When the turn holds no event of
  it, it is the last heartbeat cursor that fyai saw with no event in flight.
  An event without a cursor does not move it.
- fyai gives the cursor back as the `cursor` of the next `events/stream` or
  `events/poll` of that subscription, and in the attach answer. It sends no
  acknowledgement.
- **An old store.** A string value of a source is the cursor of its
  subscription when the source has exactly one subscription; otherwise it is
  dropped. The next publish writes the mapping (section 9).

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
| received | the core has the event and numbered it | no |
| accepted | a root with the entry in the inbox is published | yes |
| published | a root with the fence past the seq, and the turn in its head | yes |

The **accepted** commit exists only for the durable kinds of section 6. The
**accepted** ack is the answer of `session send` for a message of `agents`:
the worker commits before it answers (`fyai_inbox_flush()` in
`fyai_agents_source_message()`), and `session send --wait` goes on to the
published ack. A delivery is **published** when the fence of its lane has
passed its seq, and the ack hands back that seq as the cursor. A source that
needs to hear only one ack (the `fyai/events` extension, with its cursor)
gets **published**, as today; the cursor moves then.

After step 9 of `doc/mcp-modern-plan.md`, the Events extension has no ack.
A source that declares the delivery extension (plan §9.10) still hears
**published**, as the outcome `published` with the stored cursor. For any
other source the **published** level stays inside fyai. It is the cursor that the publish stores
(section 3.3), and the source learns it when fyai sends that cursor in the
next `events/stream` or `events/poll`, or in the attach answer. The source
keeps its events (or can replay them from a cursor) for as long as it wants
to resend them; the id ring drops a resend that fyai has. Built-in sources
and `session send` keep their acks.

If the commit cannot be made (a branch that is not stored yet, or a store
that refuses the write), the message is still accepted in memory and the
reason is a diagnostic: the ack degrades to what it was before this design,
and says nothing false about a root.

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
  of section 5 for its events. **The `lines` of a monitor are `durable:
  false`**: a monitor that was lost runs again, and its output prints again,
  so nothing is lost that the command cannot say again, and a burst of lines
  costs no commit. Its `ended` and `restarted` notices are durable.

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
(`dropped`). Section 17 is how it is built, and where it differs from this.
After step 9 of `doc/mcp-modern-plan.md`, an MCP or attached source is told
only when it declares the delivery extension (outcome `dropped`, `reason:
expired`). The cursor still passes the event at
the next publish, so the source does not send it again.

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

None is kept. A branch without the members has an empty inbox and no
fences. The members are in the store, which carries what a fyai does not know
through its publishes and merges, so an older fyai does not lose waiting
deliveries; it only never replays them. The root version did not change: the
root carries no checksum that a new member could break (section 13, item 1).

The member `cursor` changes its shape at step 9 of `doc/mcp-modern-plan.md`
(section 3.3): a string per source becomes a mapping per subscription key. A
new fyai reads a string as the cursor of the only subscription of the
source, or drops it when there are several. The offset cursor of a line source
keeps its meaning, so a line source resumes across the upgrade.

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

1. **Built.** The inbox and the fence, their commit with the root, the
   replay at start and on follow, the ids in turns (for sources that
   resend); the dedup ring rebuilt from them. Built-in and in-process
   sources only.
2. **Built.** The cursor of sources that send again in the store, stored
   by the root that stores the turn; the `.cursor` file removed (section 15).
   (The two-level ack on the real commits is built for `agents`; see
   section 14.)
3. **Built.** Delivery to a member through its inbox (section 16).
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

With the lane and fence model the findings hold, and change in these ways:

- **Items 1 and 4 (store members).** `inbox` and `fence` are store members as
  the first design said; they are decoded and built like `tasks`, checked for
  containment, and cleared at a fork.
- **Item 2 (merge).** The two writers of a branch touch different keys: the
  session sets `fence/LANE` and prunes `inbox/LANE/SEQ`, a writer of another
  lane adds `inbox/OTHER/SEQ`, so `store_merge3()` unions them with no
  conflict. The staged changes are deltas applied at each attempt, so a lost
  CAS loses nothing.
- **Item 3 (follow).** The gap is closed: `FYAI_FOLLOW_INBOX`, and the replay
  runs in `fyai_branch_follow()` whether or not the entry moved.
- **Item 5 (`pending`).** Still not reusable for events with an acknowledgement;
  the inbox does not use it.
- **Item 6 (cost).** Unchanged: the accept commit is one publish, and the turn
  publish carries the fence at no extra cost.

## 14. Step 1, as built

**Layout.** The inbox and the fence are **store members** (`inbox`, `fence`),
not entry fields: the entry is a fixed list that the next publish rebuilds,
and the store is open and merged generically (sections 3 and 13). The turn
records `metadata.fence` and `metadata.seen`. The root version is unchanged.

**Where it is.**

| What | Where |
|---|---|
| members, decode, store build, fork clear | `src/store/fyai_branch.[ch]` |
| containment, `fyai_inbox_add()`, `fyai_inbox_list()`, follow and `FYAI_FOLLOW_INBOX`, the stage and done hooks in `fyai_publish_state()` | `src/store/fyai_storage.[ch]` |
| staged deltas, publish counter | `src/store/fyai_branch_state.h` |
| lanes, seq, entries, stage, apply, flush, replay, ids | `src/events/fyai_inbox.[ch]` |
| lane and delivery in the queue, collect and done | `src/loop/fyai_waitq.[ch]` |
| `durable` and `resends` in the ops table, the queue path | `src/events/fyai_evcore.[ch]` |
| `metadata.fence` and `metadata.seen` | `src/core/fyai_turn.c`, `fyai_turn_append_event()` |
| the `inbox` command | `src/cmd/fyai_cmd_inbox.c`, `data/commands.yaml` |

**Differences from section 3 as first written.**

- The fence replaces the removal of each delivery. Entries below the fence are
  pruned in the publish that passes it, by the lane's own session, as garbage.
- The head of the publish decides what the fence may pass: a mid-turn
  checkpoint or a flush stores the head without the turn in flight, so only
  deliveries whose turn node is in that head count (`inbox_held()` walks the
  head back to the head of the previous entry).
- The ids of resending sources are in the turn, not in the store.
- The accept commit of `agents` is made at once, in the request that carries
  the message, because the sender waits for the answer; the other built-in
  sources are committed by a flush of the loop, so a burst is one commit.
- A delivery that a `wait` call took is passed by the next publish: its text
  returns in a tool result, which has no node with the fence.

**Not built, and not tested.**

- Steps 2 to 4 of section 11: the cursor of attached sources from the fence,
  delivery to a member through its inbox, age and `max_age`.
- That a burst of events is one commit is by construction (the deferred flush
  collects every queued entry), and no test counts the commits.
- That the fence and the turn are in the same root is by construction
  (`fyai_inbox_apply()` is in `fyai_branches_commit()`); the tests show its
  effect (the fence passes, the entry leaves, nothing replays twice), and
  breaking it fails them, but no test reads each root of the ref log.
- A branch that is not stored yet keeps its deliveries in memory.
- A flush that fails to publish is a diagnostic; the event is retried by the
  next publish.

**Tests.** `inbox_replay` (a killed worker leaves the accepted message in the
inbox; the next session takes it once, before the message that started it,
and numbers that after it), `inbox_follow` (a second writer in two lanes wakes
an idle session; each lane has its own fence, numbers go on after it, the turns
record the fences), `inbox_fork` (a fork starts with no deliveries and no
fences), `inbox_seen` (the resend of an event that a stored turn holds is
dropped after a restart). Breaking the fence, the replay (follow and lane
start), the ring rebuild or the clear at the fork each fails one of them.

## 15. Step 2, as built

**What it does.** The cursor of a source that sends again is the store member
`cursor` of the branch of the owner (section 3.3), listed by
`fyai inbox list --cursors [BRANCH]`. The attach answer and `initialize` read
it. The file `.fyai/sources/NAME.cursor`, its writing, its `fsync`, its
loading and its limits are gone. A started MCP source gets its cursor from the
branch at `initialize` too, when fyai has none in memory (before, only a
source that restarted inside one session did).

**Where it is.**

| What | Where |
|---|---|
| the member: decode, store build, containment, fork clear | `src/store/fyai_branch.[ch]`, `fyai_storage.c` |
| the staged cursors | `src/store/fyai_branch_state.h` (`cursor_adv`) |
| lane of a source that sends again, cursor with the fence, notes | `src/events/fyai_evcore.c`, `src/loop/fyai_waitq.[ch]` |
| stage, apply, read, `fyai_inbox_note_cursor()` | `src/events/fyai_inbox.[ch]` |
| attach and `initialize` read the cursor, the file code removed | `src/mcp/fyai_mcp.c` |
| `inbox list --cursors` | `src/store/fyai_storage.c`, `src/cmd/fyai_cmd_inbox.c`, `data/commands.yaml` |

**Differences from the first plan.**

- **The cursor is not in the turn.** The plan put it in the turn's metadata
  (`metadata.seen` or beside it), and the attach would read the newest turn
  that has one. An event that goes to a member of a conversation is in no turn
  of the owner's branch, and that is the case of the Slack source, so the
  cursor is a store member written by the root that stores the turn, or by the
  flush after the member's ack. The ids of resending sources stay in the turn.
- **An event of a source that sends again has a lane.** It takes a seq and
  passes with the fence like a built-in event, but it has no entry in the
  inbox. Its ack now waits for the publish that passes the fence, as a durable
  event's does, so the cursor in the ack is the one that the root holds.
- **The branch is stored for a cursor.** `storage_session_defer()` and the
  skip of a branch with no state both yield to a delivery or a cursor that
  waits. This also stores a branch that step 1 kept in memory.

**Tests.** `serve_attach_resume` reads the cursors of the owner's branch
(`short` k1 after the grace, `slack` c6) and finds no `.fyai/sources`.
`serve_attach_cursor` kills the owner and the server with no word while the
model of the owner waits in the turn of the first of two events: the root
holds the cursor of the stored event (c1), not of the one that waits behind
it, no file keeps it, and an attach to a server that started again is told c1
in the answer and in `initialize`. Breaking the read of the cursor, the cursor
that the fence carries, and the note of a member's ack each fails one or both
of them.

**Not built, and not tested.**

- A cursor over 1024 bytes is not stored.
- A source that is not in `sources` and attaches under `sources_attach: any`
  gets a cursor like any other; nothing removes the cursor of a source that
  never comes back.
- With no durable arena (a transient session) no cursor is kept.
- The member's ack of a conversation event is stored by a flush: a crash of
  the owner in that window delivers the event twice (section 3.3).
- That the cursor and the turn are in one root is by construction (the cursor
  is staged with the fence and applied in `fyai_branches_commit()`); no test
  reads each root of the ref log.

## 16. Step 3, as built

**What it does.** The owner of a conversation commits each event to the inbox
of the member's branch before it sends the message to the member
(`sdk_conv_sink()` in `src/remote/fyai_claude_sdk.c`). The lane is
`conv.SOURCE` (a name outside letters, digits and `-_` becomes `_`), which
only the owner writes, so the lane keeps one writer. The entry is
`{id, source, kind: conversation, received, text}`, the text being what the
member would queue, `[message 'SOURCE']` and the event. The commit is
`fyai_inbox_deliver()`: it reads the root, adds the entry under the next seq
of the lane, and publishes, again on a lost race, as `fyai inbox add` does,
without the member running and without moving its head.

The message (`fyai_conv_send`, then `fyai_message` to the member) names the
lane, the seq, the source and the id. In the member
(`fyai_inbox_conversation()`):

- a delivery that the inbox replay queued already gets the message's ack
  (`fyai_waitq_lane_attach()`), so the event is one turn, not two;
- a delivery that the fence of the lane has passed is acknowledged as
  published at once;
- otherwise the text is queued as a delivery of the lane, committed, and the
  deliveries of the lane below its seq that the root holds and the session
  has not read are queued before it (`fyai_inbox_peek()`), so a lane keeps its
  order whichever of the replay and the message comes first.

**Acks.** The ack that the source sees stays **published**: the member's
publish that passes the fence of the lane. The owner's commit is the
**accepted** level; nothing is sent to the source for it, because the source
needs one ack and `published` is the one that moves its cursor. A member that
publishes a turn that holds several deliveries of the lane acknowledges each
in the order of delivery, each with its own ack id (`fyai_waitq_published()`
walks the list oldest first), and the owner acknowledges each to the source
with its own cursor.

**A member that ends, an owner that restarts.** When the server reports the
message lost (the member ended before it published, or could not start), the
owner sends it again, with the same ack id, up to `SDK_CONV_TRIES` (3) times;
the server starts the member, which finds the entry in its inbox. After that
the event stays in the inbox and the owner tells the source to send it again.
A resend, from the source or after a restart of the owner, is looked up
first (`fyai_inbox_lookup()`): a turn of the branch that records the id means
it is done, and the owner acknowledges it as published with no message; an
entry of the lane means it waits, and the owner sends the message for that
seq. The lookup reads the ids that the turns keep (`metadata.seen`, as far
back as 4096 turns), which the member records for an event it takes from the
inbox or from a message. This closes the window of section 3.3: an owner that
dies between the member's turn and the flush of the cursor gets the event
again from its source, and does not deliver it twice.

**Fixes found on the way.**

- `fyai_inbox_deliver()` and `fyai_inbox_add()` publish a root as another
  writer, so they set the branch table of the session that calls them to the
  table that they published; without it the next publish of the owner built
  its root from a table that lacked the delivery and dropped it (the second
  event of a room got seq 1 again).
- `fyai_inbox_apply()` removes the entries below the fence in every lane,
  not only in the lanes that advance: a member that took a delivery from a
  message while the owner added the entry gets the entry back from the merge,
  below its own fence.

**Answers to the questions of the review.**

- There is **no cap** on the deliveries that a turn takes. The loop that
  takes the queued events (`fyai_turn_run_take_pending_user()` and the
  other takers in `fyai_agent.c` and `fyai_claude_sdk.c`) takes all that are
  queued; the 64 of the plan was never built. The order is the order of the
  queue, which is the order in which the events were accepted, and each lane
  numbers its deliveries in that order.
- **Replay order.** A lane replays in seq order (`inbox_replay_lane()` sorts
  by seq). The replay of what the root holds happens at the start of a batch
  run (`fyai_inbox_restore()`) and at every follow of the branch of a worker
  or a terminal session (`fyai_branch_follow()`), which is at the start of
  each turn and on the idle timer; a delivery that reaches a session before
  that is queued first, so across a restart it is not true that the replay
  comes before every new event. For the lane of a conversation it is now true
  by `fyai_inbox_peek()`: a message reads the earlier deliveries of its lane
  first. Lanes are independent writers, so no order is kept between two
  lanes. The agents lane is covered by `inbox_replay` (the replayed message
  before the one that started the session), the lane of a conversation by
  `serve_conv_inbox_order`.

**Tests.** `serve_conv_inbox` (the events that wait for a busy member are in
the lane of its inbox with the model's text, one turn takes two, the
acknowledgements come once and in order), `serve_conv_inbox_kill` (a member
killed with an event in its inbox takes it once after the server starts it
again, and the generator does not send it again; after a restart of the
server a resent event that a turn holds is acknowledged and not read twice),
`serve_conv_inbox_order`. Disabling the lookup of the turn, the resend of a
lost message, or the read of earlier deliveries each fails one of them.

**Not tested.**

- The join of a message to a delivery that the replay queued first
  (`fyai_waitq_lane_attach()`): the message comes before the replay in every
  test, and disabling the join fails nothing.
- A crash of the owner exactly between the member's turn and the flush of the
  cursor; the test restarts the owner after the cursor was stored, and the
  dedup that it exercises is the one that covers the window.
- The owner and the member publishing to the branch at the same moment (two
  writers); the merge is the generic one of section 3.2, and no test forces
  the race.
- A conversation of a session with no durable arena: the member falls back to
  the message path of step 2 (no lane), as before.
- After three tries the event stays in the inbox until the source sends it
  again or another event wakes the member.

## 17. Step 4, as built

**The limits.** Three settings say how old a delivery may get; each is a
number of seconds, 0 for no limit.

| | Where | Default |
|---|---|---|
| `stale` | `events.stale`, or `stale` in the definition of a kind | 60 |
| `max_age` | `events.max_age`, or `max_age` in the definition of a kind | none |

The kind wins over the settings. A kind of a source that fyai starts or that
attached sets it in the definition that it lists; the built-in kinds can set
it in theirs (`evcore_age()` reads both keys, as it reads `durable`). The
limits that a kind sets are resolved when the event is accepted and stored in
its inbox entry (`stale` and `max_age`, only when the kind set them), so a
member that takes the entry hours later, in another process, applies the limit
of the kind that it did not list itself; the value of the settings is read
where the event is queued, at replay or accept, in the session that queues it.

**Where it is applied.** A delivery has when it was received (`received` in its
entry) and its two limits from the moment it is queued, whether it was
accepted by this session, replayed from the inbox at start or follow, or read
by a member from the inbox of its branch. The check is where a turn takes the
event, `fyai_event_take_live_input()`, which every taker reaches through
`fyai_inbox_take()`, so an event that waited in the queue behind a long turn
is aged too. Only events that are deliveries with an entry have an age: an
event of a source that sends again, which the source holds, and a plain
event of the session, have none.

- Older than `stale`: the text gets `(received 3 h ago)` at the end of its
  first line when that line is a header in brackets (`[message 'x']`,
  `[event 'src/kind'] id from P (trust)`), or a first line `[received 3 h ago]`
  when the text has no header (`fyai inbox add`). fyai writes the note, outside
  the frame of the data, which is as it was; an event that did not wait reads
  exactly as before. The units are `s`, `min`, `h` and `day`/`days`, rounded
  down. The transcript draws the note in the header of the card
  (`fyai_event_pretty()` takes it only in this exact form, so a line of the
  body that says "(received" is not one).
- Older than `max_age`: the event is not delivered. The queue traces it,
  counts it (`expired` of the queue and of the source, shown in the rows of
  the sources), tells its source, and keeps a mark without a text that the
  fence passes: the next publish passes the fence of the lane over it, with
  its cursor, so nothing replays it and nothing behind it waits. When the
  mark is the only thing that moved, a flush of the loop publishes it
  (`fyai_inbox_take()` queues it).

**What the source hears.** The source's ack is `dropped` with the reason
`expired`, the credit of the event returned and no cursor of its own, as for
a drop by a route: for an MCP or attached source `notifications/fyai/ack`
carries `{id, credits: 1, dropped: true, reason: "expired"}`. A conversation
event that expires in a member: the member sends `fyai_event_ack {id,
expired: true}`, the server hands it to the owner as `{published: false,
expired: true}`, and the owner does not send the message again (it would be
as old) but acknowledges the source as above; an event that expired in the
queue before its message reached the member is told so when the message
joins it. A message of the source `agents` (a `session send`) that expired
tells its sender through the server: a sender that waits gets a refusal, "the
message expired: the session took it later than events.max_age allows".

After step 9 of `doc/mcp-modern-plan.md`, an MCP or attached source hears
of an expired event only through the delivery extension (plan §9.10); the
`fyai_event_ack` between a member and the owner does not change.

**`fyai inbox`.** `inbox list` has an `AGE` column, how long ago each
delivery was received. `inbox add` takes `--received TIME`, epoch seconds or a
time before now (`-90s`, `-30min`, `-3h`, `-2d`), so that a delivery that
waited can be planted. (Write `--received=-3h`: a separate `-3h` reads as an
option.)

**Deviations from sections 7 and 11.**

- The note is not only for a replay: any delivery that waited past `stale` in
  the queue gets it, because the age is checked where the turn takes the event.
- An expired event is not dropped "at replay": it is queued with the others,
  and dropped when its turn comes, which keeps the order of the lane and the
  fence in order. An expired delivery below a fresh one passes the fence with
  it.
- `/event` shows no age: an event made by hand is always new.
- The ring of ids of an expired event is not kept: a source that sends it
  again after a crash that lost the `dropped` ack gets it as a new event.

**Tests.** `inbox_age` plants three deliveries (3 hours, 30 seconds, now) and
checks the note on the first alone, and the ages in the list; `inbox_expire`
sets `events.max_age` and checks that the old delivery is never read, that the
lane is not blocked, that the fence passes it, even alone, and that a session
that starts later does not replay it; `serve_conv_expire` runs the
conversation path with a kind whose `max_age` is 2 seconds: the generator is
told `dropped`/`expired`, the lane goes on, and the model never reads the
event; `serve_conv_stale` has a kind with `stale` 1 and `max_age` 3600 against
a setting of 1 second, so the kind wins, and the event carries its age;
`agents_expire` expires a `session send` and checks the refusal that its
sender gets; `inbox_age_card` runs a terminal session and checks the header of
the card and the text the model reads; `event_fmt/age` is the unit test of
the words and the card. Each of the note, the expiry, the fence of the mark
and the override of the kind was disabled in turn, and a test failed for each.

**Not tested.** The message of a conversation event that reaches a member
after the event expired there (`fyai_waitq_lane_attach()` tells the source
then; every case has the message first). An event that ages in the queue of a
running session (no inbox between): the age is checked there by the same code, but no case holds a
turn longer than 60 seconds. The `expired` count in the rows of the sources is
not asserted. A `max_age` that a kind lists on an MCP server over HTTP is read
like any other key and is not exercised separately.
