# Branching

`fyai` keeps more than one line of work in one arena. Each line of work is a
**branch**. A branch holds its own conversation and its own configuration.

## 1. Why branches

Without branches, trying a different approach would require clearing the
conversation or making a second project directory. Both methods make earlier
work awkward to recover or compare.

A branch keeps each line of work separate. You can start a new approach, go back
to the first one, and compare the two.

`fyai` is not `git`, but the two are near. `git` must write files to the disk
when you change branch. `fyai` has no files to write. A branch change is only a
change of one reference. The arena keeps the data of all branches in one
content-addressed store, thus a new branch uses almost no space.

There are three important differences from `git`:

- **The configuration is part of the branch.** In `git`, the configuration is a
  property of the repository. In `fyai`, each branch has its own model, API
  mode, reasoning options and tool settings. Two branches are fully
  independent.
- **There are no numeric references.** You always identify state by name. Refer
  to section 5.
- **Branches nest.** A name is a path, thus a branch can hold branches below
  it. Sub-agent runs will use this. Refer to section 9.

## 2. Concepts

| `git` term | Meaning in `fyai` |
| --- | --- |
| Branch | A named conversation with its own configuration |
| `HEAD` | The name of the branch that the invocation uses |
| Commit | A stored append: user input, assistant output, or tool results |
| Commit chain | The turn chain, linked through `previous` |
| Start point | The turn at which a new branch starts |
| Reflog | The history of the tip of a branch |
| Working tree | Not applicable. `fyai` has no files to synchronize |

The default branch is `main`. `fyai init` makes it.

Each stored conversation has an opaque `conversation_id` in its branch store.
Ordinary publishes, branch renames, and model changes preserve it. New
branches get a fresh ID, and `clear`, `reset`, and `import` replace it. An
older branch gets an ID on its next publication. Portable exports omit the ID.

## 3. Selection of the branch

At the start of an invocation, `fyai` selects a branch in this sequence. The
first item that gives a name wins.

1. The `--branch NAME` or `-b NAME` option.
2. The `FYAI_BRANCH` environment variable.
3. The session the `resume` verb names, or the new session an interactive
   invocation with no named branch starts.
4. The `HEAD` value in the arena.
5. `main`.

Inside an interactive invocation, `/branch NAME` changes the selected branch
for the remainder of that session and durably moves `HEAD`.

A missing name selected with `--branch`/`-b` is an empty one-shot branch and is
materialized only if the invocation publishes. Its configuration is the
effective configuration loaded for that invocation, including the user
bootstrap or explicit `--config` file and command-line overlays; it does not
implicitly copy another branch. A bare interactive `/branch NAME` does create
from the current branch. For an explicit whole-state start point, use `branch
create NAME [START]` or `checkout -b NAME [START]`.

## 4. Names of branches

A branch name is a path. Use the `/` character to make a hierarchy:

```
main
main/experiment
main/explore-1
main/explore-1/grep-1
```

A branch is the parent of a second branch when its name is a prefix of the name
of the second branch. There is no other structure.

A name must obey these rules:

- The name is not empty.
- The name does not start or end with `/`, and does not contain `//`.
- The name does not contain a space or a control character.
- The name does not contain `~`, `^`, `@`, `:`, `?`, `*`, `[` or `\`.
- No component of the name is `.` or `..`.
- The name is not `HEAD`.

## 5. References

A reference identifies a turn. All references are symbolic.

| Form | Meaning |
| --- | --- |
| `<branch>` | The tip of the branch |
| `<branch>~N` | N turns before the tip |
| `<branch>^` | One turn before the tip; `^^` is two, and so on |
| `<branch>@{N}` | The tip as it was N entries before, in the reflog |
| `HEAD`, `HEAD~N`, `HEAD@{N}` | The same, for the current branch |

Examples:

```
main            # the newest turn on main
main~3          # three turns before that
main@{1}        # the tip of main before the last change
```

**A turn is one stored append, not one exchange.** `fyai list turns` shows the
unit: a question and its answer are two turns, and the initial system message
is one more. A simple exchange with no tools is therefore usually `~2`, while
a tool loop adds assistant-call and tool-result turns. Use `fyai list turns` to
count before you make a branch.

There are no numeric or hexadecimal references. This is deliberate. The `gc`
command moves objects in the arena and writes new addresses, thus an address is
not stable. A name stays correct after `gc`. If you give a numeric reference,
`fyai` refuses it and shows the symbolic forms.

### 5.1 The ref log

Every operation that publishes a branch appends an entry to that branch's own
ref log. An entry keeps the head, the store (the configuration, the catalogue
and the description), the time, the operation that made it and, for a rename,
the name the branch had before. Publishing a
different branch does not move this one's ref-log indices.

```sh
fyai list reflog            # the ref log of the current branch
fyai -b exp list reflog     # the ref log of another branch
```

```
 Index │ Ref       │ Kind     │ From │ Model │ When
───────┼───────────┼──────────┼──────┼───────┼──────────────────────
     0 │ flank@{0} │ rename   │ side │ m1    │ 2026-07-27T10:06:31Z
     1 │ flank@{1} │ describe │      │ m1    │ 2026-07-27T10:06:31Z
     2 │ flank@{2} │ checkout │      │ m1    │ 2026-07-27T10:06:31Z
     3 │ flank@{3} │ create   │      │ m1    │ 2026-07-27T10:06:31Z
```

The operation is **stored, not calculated**. A comparison of the head of an
entry with the head of the entry before it cannot tell you what happened: a
reset moves the head backwards and looks the same as a turn, and a rename does
not move the head at all and looks the same as a configuration change.

**The index is a position, not a name.** `@{0}` is always the newest entry,
thus every index moves by one each time an operation adds an entry to that
branch. Use an index promptly. To keep a point permanently, make a branch at
it:

```sh
fyai branch create keepme "main@{3}"
```

A branch name in a reference is resolved when you give it. No reference is kept
in the arena, thus a rename cannot make a stored reference wrong. Refer to
section 9.

### 5.2 Root handles for automation

A branch name is stable, but what it points to is not: it moves each time a
turn is added. For interactive use this is what you want. For automation that
must examine one exact state, and get the same answer each time, pin the root.

```sh
$ fyai root print
201000007d88
$ fyai --root 201000007d88 branch list
$ fyai --root 201000007d88 -b main dump state
```

`--root` also accepts a symbolic reference and changes it into a handle for
you. There is **no syntax that puts a handle inside a reference**. A reference
is always resolved in the root that is in effect, thus the two stay separate:

```sh
$ fyai root print main@{3}          # a reference to a handle, for a script
201000006a10
$ fyai --root main@{3} branch list  # or give the reference directly
$ fyai --root 201000006a10 -b main dump state
```

The last line shows the rule: `--root` selects the arena state, and `main` is
then read inside that state. A symbolic value such as `main@{3}` is resolved
again each time it is used and therefore moves as the reflog grows. Capture the
handle printed by `root print` when repeated reads must be identical.

The value identifies the published root in the arena. Published values are
immutable, so the state that a retained root gives is complete and does not
change. Garbage collection expires handles outside the retained root-reflog
window.

**A pinned invocation is read-only.** Each operation that writes is refused
with an error. `fyai` does not do the work and then discard it silently:
automation must not think that a write occurred.

```sh
$ fyai --root 201000007d88 --set model=x
--root is read-only; this command would change state
```

`fyai root show` gives the same handle with the state that it holds, which is
more useful when a person must decide if it is the correct state.

### Why this is safe

A handle comes from outside `fyai`, thus it is not trusted. `fyai` does not
examine the value as a pointer. It reads the roots that the arena published,
follows the `prev` chain from the current root, and compares the values. A
handle is accepted only if it is found. Thus an incorrect or invalid value can
never cause `fyai` to read memory that it did not write.

The cost of the comparison is small, because each step of the chain needs only
a check of the root itself. The full check of all the branches is made one
time, on the root that matches.

### Limits

- `gc` removes the roots that are outside the `--keep-reflogs` window. A handle
  to a removed root is refused. Thus a handle is good for a task, not for
  permanent storage. To keep a state permanently, make a branch at it.
- A handle belongs to one arena. Do not move it to a different machine or a
  different project.
- The value is an address. It has no meaning to a person, and two arenas can
  use the same value for different data.

## 6. Commands

### 6.1 The `branch` verb

```sh
fyai branch                          # list the branches
fyai branch --all                    # also list the sub-agent branches
fyai branch create <name> [<start>]  # make a branch
fyai branch delete <name>            # delete a branch
fyai branch rename <old> <new>       # rename a branch
fyai branch show [<name>]            # show the details of a branch
fyai branch describe <name> [<text>] # set or clear the description
```

`fyai branch` shows the name, the number of turns, the model, the time of the
last change, and a mark on the current branch.

`fyai branch create` uses the start point for the **whole** state: the new
branch gets the conversation *and* the store - the configuration and the
catalogue - that were in force there,
as a start point does in `git`. Without a start point the current branch is the
start point, which is what `git branch <new>` does with `HEAD`.

For `<branch>@{N}` the store comes from that ref-log entry, thus a
branch made at a ref-log entry restores the settings of that moment as well as
the turns.

`fyai branch delete` refuses to delete the current branch, and refuses to delete
the last branch. Use `--force` to delete a branch that has turns. Its children
move to its parent; children of a top-level branch move to the empty root.
Deletion fails if reparenting would overwrite another branch.

`fyai branch rename` changes the names of the children of the branch. If you
rename the current branch, `fyai` also changes `HEAD`. A renamed or reparented
branch gets a ref-log entry that keeps the name it had before.

Nothing in the arena holds a branch name except `HEAD` and the keys of the
`branches` mapping, and a rename writes both. A ref-log entry holds the head,
the configuration and the entry before it, all as direct references. Thus a
rename cannot leave a stale reference, and the full ref log of a branch stays
usable under the new name.

`fyai branch describe` sets a free-text line that says what the branch is for.
`git` has no place to keep this. `fyai` has one arena and one atomic reference,
thus the description is part of the branch. Give no text to clear it.

### 6.2 The `reset` verb

```sh
fyai reset HEAD^        # one turn back
fyai reset HEAD~4       # four turns back
fyai reset main@{2}     # to what the head was two operations ago
fyai reset other        # to the tip of another branch
```

`reset` moves the head of the current branch. **Nothing is discarded.** The head
that was there stays in the ref log of the branch, thus `<branch>@{1}`
immediately after a reset gives it back:

```sh
fyai reset HEAD^^       # went back too far
fyai reset main@{1}     # undo that
```

Only `gc --keep-reflogs N` finally removes an entry that is out of the window,
and with it any turn that no branch and no kept entry holds.

### 6.3 The `checkout` verb

```sh
fyai checkout <name>                # change to a branch
fyai checkout -b <name>             # make a branch and change to it
fyai checkout -b <name> <start>     # make it at a start point, and change to it
```

The form with a start point is one step, as `git checkout -b <new> <start>` is.
It is the same as `fyai branch create <name> <start>` and then
`fyai checkout <name>`.

A change of branch writes the new name to `HEAD` in the arena. The next
invocation uses that branch.

### 6.4 The `/branch` command

In an interactive session:

```
/branch                        list the branches
/branch <name>                 change to a branch, and make it if necessary
/branch new <name> [<start>]   make a branch
/branch delete <name>          delete a branch
/branch rename <old> <new>     rename a branch
/branch describe <name> <text> set the description
/branches                     open the branch browser
/branch attach <name>         attach to a reachable live agent
/branch detach                return from an attached view
```

A change of branch in a session applies the configuration of the new branch
immediately. `fyai` resolves the model, the API mode and the API key again. The
banner shows the name of the current branch.

The default prompt top row shows the current fyai branch and working directory.
The bottom row retains the model and usage information. Custom prompt templates
can use `{branch}`, `{cwd}`, and `{location}`. The directory abbreviates the
home directory as `~`. The UI library handles Unicode input and terminal-cell
clipping. Git branch discovery is not part of this display.

`/branches` opens a tile in the existing work pane. It includes stored branches,
agent branches, and live agents that have not published yet. Ancestor names
without stored branches are grouping rows. The selected branch and stored
`HEAD` have separate marks. Without a terminal, the command prints a branch list.

| Key | Action |
| --- | --- |
| Up/Down or `k`/`j` | Move selection; scroll an inspection |
| Left/Right or `h`/`v` | Collapse or expand descendants; in gitgraph mode the arrows move between lanes |
| `g` | Toggle tree and gitgraph without changing the selection |
| `p` | Cycle the session preview: off, right, foot, automatic |
| `/` | Filter names through the prompt editor |
| Enter | Switch to the selected branch and close the browser |
| `a` | Show action keys |
| `i` | Inspect the selected branch |
| `s` | Switch to the selected branch |
| `n` / `N` | Create / create and switch |
| `r` / `d` / `e` | Rename / delete / describe |
| `m` / `b` | Merge / rebase selected source into the current branch |
| `x` | Reset the current branch to a symbolic reference |
| `t` / `l` / `c` | Inspect transcript / reflog / configuration |
| `z` / `A` / `K` | Zoom / attach / stop the live owner |
| `R` | Refresh the published root |
| Escape | Cancel a form, leave inspection, or close the browser |

The default view is a Mermaid tree rendered in the terminal. It shows branch
hierarchy and activity. The gitgraph overview shows that hierarchy as parallel
lanes, with one marker per displayed branch. These
markers describe branch names and live activity, not conversation turns or Git
commits. Unrelated roots stay separate. Both views use the same selection,
filter, collapse state, and action keys.
The `g` key changes only the open browser. Use configuration to set the default:

```text
/config set display/branch_view tree
/config set display/branch_view gitgraph
/config set display/diagram_charset ascii
/config set display/diagram_theme mono
```

These changes also update an open browser. Press Ctrl-] to return to the prompt
before entering a command, then `/branches` to focus the browser again.
For one invocation, use command-line overrides:

```sh
fyai -i --set display/branch_view=gitgraph --set display/diagram_charset=unicode
```

| Setting | Values and behavior |
| --- | --- |
| `display/branch_view` | `tree` (default) or `gitgraph` |
| `display/diagram_charset` | `auto` selects from the locale; `ascii` uses simple rails; `unicode` uses box drawing; `rich` permits additional glyphs |
| `display/diagram_theme` | Empty follows the display's light/dark variant. Built-in names are `default`, `light`, and `mono` |
| `display/diagram_fit` | `legend` (default), `shrink`, or `clip`, passed to the Mermaid renderer |

In gitgraph mode, `legend` moves labels that do not fit below the drawing;
`shrink` reduces spacing before clipping; `clip` keeps natural spacing and
clips overflow. The tree has fixed spacing, so its fit policies clip long
rows at the pane edge. `rich` uses the same tree rails as `unicode`.
The renderer draws the selection. The browser names the selected element by
its path in the diagram model and the renderer highlights the cells it drew
for it, so the diagram source carries no selection marker of its own.

The renderer also answers the moves. In a diagram view, Up and Down go to the
branch drawn above or below the selected one, and in gitgraph mode the arrows
go to the branch drawn to the left or the right. A move that leaves the drawn
page falls back to the row order, which scrolls the browser.

The `i` key opens details with the full branch name. A resize renders the diagram
again at the granted pane width. The browser shows fewer branches per page
in gitgraph mode because each lane needs several rows. Up/Down moves through
the remaining branches.

The drawing is a window over the branches and the pane is a viewport that pans
on it. Moving the selection off the foot of the pane pans the drawing by a row
instead of turning a page, and the selection keeps a row of context beyond it
where the pane has one to give. The renderer says where the selected element
landed, so the pan follows the drawing and not the row order.

The window is measured, not estimated. The browser builds the diagram,
measures the rows it takes under the selected fit policy, and grows the window
while the drawing stays legible, up to four panes of rows; the header states
the branches it left out, as `· 4 more`. Two limits bound it. Rows: the
`legend` policy adds a row for each label it moves below the drawing, so a
window sized by lanes alone would lose its legend. Width: a lane the pane
cannot carry takes the labels of every branch into that legend, so a window
that reaches for more branches than the terminal is wide costs the names of
the ones it has. A legend is the renderer saying so, and the window stops
there. The fit of a paint is kept, so a keystroke measures once until the pane
or the view changes.

### The session preview

The browser renders the end of the selected session beside the branch view.
The preview is the same recap the transcript view replays, rendered at the
width of its own pane. It follows the selection and the stored state of the
branch, so a live agent branch shows what it has said last. A grouping row has
no conversation and shows no preview.

The preview uses the display settings of the branch it shows, not those of the
session that browses it. A branch that stores `display/theme: ember:dark` shows
its conversation in that theme. An `auto` theme takes the dark or light variant
of the session, because the browser does not ask the terminal again. The
resume picker renders its preview the same way.

`display/branch_preview` says where the preview stands. `auto`, the default,
takes the right of a wide pane and the foot of a tall one, and stands down
when neither the page nor the preview would be readable.
`display/branch_preview_size` is its share of the pane, in percent.
For a right-side preview, `display/branch_preview_width` overrides that share.
It accepts `half`, `quarter`, a percentage such as `40%`, or an integer number
of columns.

```text
/config set display/branch_preview bottom
/config set display/branch_preview_size 50
/config set display/branch_preview_width quarter
/config set display/branch_preview_width 40%
/config set display/branch_preview_width 48
```

| Setting | Values and behavior |
| --- | --- |
| `display/branch_preview` | `auto` (default), `right`, `bottom`, or `off` |
| `display/branch_preview_size` | 10 to 80, percent of the pane given to the preview |
| `display/branch_preview_width` | `half`, `quarter`, 10% to 80%, or an exact column count of 28 to 1000 |

The `p` key cycles the position for the session and leaves the configured
value alone. An inspection page keeps the preview beside it, so the reflog or
the configuration of a branch is read next to what that branch last said.

If a branch name contains Mermaid label delimiters, the browser uses the list
so the name remains literal. An unavailable diagram theme also falls back to
the list and reports that the diagram could not be drawn.

Forms use the normal prompt editor. Rename, delete, merge, rebase, and reset require
`yes` confirmation. Branch mutations require idle model and tool work, and are
disabled for a pinned root or attached view. The browser refreshes external
publication without adopting another invocation's current branch.

An attachment shows recent stored history and live document output. Its direct
children contribute detailed output to the view; deeper agents contribute
activity counts. Ctrl-T gives the view keyboard focus; `j` and `k` scroll it.
Ctrl-] or `/branch detach` restores the main prompt. Zoom promotes one selected
agent without promoting its descendants. Detailed remote output uses bounded
Markdown snapshots through the sink; it is not an interactive remote terminal.

### 6.5 The `rebase` and `merge` verbs

```sh
fyai rebase [--allow-unrelated] <branch>
fyai merge  [--allow-unrelated] <branch>
```

Refer to section 7.

### 6.6 The `root` verb

```sh
fyai root print              # the current root
fyai root print main@{3}     # the root behind that ref-log entry
fyai root print main~2       # the root at which main held that turn
fyai root show               # with a description of the state
```

`root print` always prints a root, never a direct reference to a turn or a
ref-log entry. That emitted handle can be given back to `--root`. For
convenience, `--root` also accepts a symbolic reference and first resolves it
to one of the roots the arena published.

Refer to section 5.2.

### 6.7 Sessions and the `resume` verb

An interactive invocation that names no branch starts a session of its own,
under the `session/` hierarchy, named for the UTC time it started:

```text
session/20260908T142355.123456
```

The conversation the last session left is thus kept rather than continued, and
is resumed deliberately. The name is invocation state until the session first
publishes, so a session that asks nothing stores nothing, and starting one does
not move `HEAD`.

`--branch`/`-b`, `FYAI_BRANCH`, `--new`, a batch prompt, a verb and a sub-agent
branch all keep their behaviour: a session is started only where no branch was
named.

```sh
fyai resume                  # choose a session from the picker
fyai resume <branch>         # resume one session by name
fyai resume --last           # resume the most recently updated one
fyai resume --all            # every starting directory, not only this one
```

A resumed session is selected for that invocation, as `--branch` is: `checkout`
remains the only command that moves `HEAD`. Resuming restores the conversation
and the branch configuration; it does not change the working directory of the
process.

Only symbolic names are accepted, for the reason section 5.2 gives: garbage
collection can relocate an object, so a numeric handle is not a reference.

A session records the directory it started in, and `resume` offers only the
sessions of the directory it runs in. `--all` offers every one of them, and
shows the directory of each. A session stored before this metadata existed
records no directory and appears only under `--all`; it stays resumable.

With no argument, `resume` opens the picker over the whole work pane. It uses
the branch browser tree and starts on the most recently used session. Branch
name components form collapsible groups.

| Key | Action |
| --- | --- |
| Up/Down or `k`/`j` | Move through the sessions |
| Left/Right or `h`/`v` | Collapse or expand a group |
| Enter | Resume the selected session |
| `/` | Filter the names |
| `f` | Show or hide unimported Claude Code and Codex sessions |
| `p` | Cycle the session preview: off, right, foot, automatic |
| `i` | Inspect the session |
| Escape | Leave the inspection, then cancel and exit |

Foreign sessions are hidden until `f` is pressed. They appear under
`import/claude-code` and `import/codex`, beside imported sessions in the same
tree. Gitgraph and branch actions are not part of resume selection.
The summary identifies the selected session with its turn and token counts.
The configured preview follows native and unimported sessions; `i` opens a
larger inspection. A cancelled picker publishes nothing.

The picker needs an interactive terminal. Without one, name a session or use
`--last`.

### 6.8 Views

`--branch` is a global option, thus it goes before the verb. Use it to examine
a branch that is not the current branch, without a change of `HEAD`.

```sh
fyai --branch exp transcript
fyai -b exp dump state
fyai -b exp list reflog
fyai -b exp config get model
```

`list reflog` shows the ref log of the selected branch. Each row gives a
`<branch>@{N}` reference that you can use as a start point.

## 7. Joining two branches

A `git` merge must reconcile edits to the same lines, thus it can end in a
conflict that a person must repair. `fyai` has no such problem. A conversation
is a list of messages, and a message is never changed after it is written. To
join two branches is therefore only to decide an **order**.

Both operations work in **exchanges**, not in turns. An exchange is a question
and the turns that answer it, thus a question is never separated from its
answer.

### 7.1 `rebase`

```sh
fyai rebase <branch>
```

The turns of `<branch>` are put first, then the turns of the current branch
after them. This is the same rule as `git rebase`: your work goes on top.

```
main:  [sys][A][C]
side:  [sys][A][B]        # side was made after A

fyai rebase side   =>   [sys][A][B][C]
                                 ^   ^ main's own turn last
```

### 7.2 `merge`

```sh
fyai merge <branch>
```

The exchanges of both branches are put in the order they happened.

```
A happened, then B on side, then C on main

fyai merge side    =>   [sys][A][B][C]
```

The time of an exchange comes from the ref log of its branch, which records
when each head was written. A turn holds no time of its own, and none was
added: the ref log knows already, and a turn stays a pure value.

An exchange that is older than the retained ref log has no time. Such an
exchange is put before all the exchanges that have one, and keeps its order.

### 7.3 Histories that never met

If the two branches have no turn in common, the join is refused:

```
$ fyai merge other
'main' and 'other' share no turn; pass --allow-unrelated to join them anyway
```

Use `--allow-unrelated` to join them.

Note that two branches usually **do** share a turn, even when one was made
empty. The store is content-addressed, thus two system turns with the same
prompt are one value, and that value is the shared turn.

A joined conversation keeps exactly one system prompt. The first is kept and
the others are removed, thus a join does not repeat the instructions.

### 7.4 What a join changes

A join writes to the current branch only. The source branch is not changed.
The head that the current branch had stays in its ref log, thus a join is
undone with a reset:

```sh
fyai merge side
fyai reset main@{1}     # changed your mind
```

The ref log records the join and the branch that it came from:

```
 Index │ Ref      │ Kind   │ From │ When
───────┼──────────┼────────┼──────┼─────────────────────────────
     0 │ main@{0} │ merge  │ side │ 2026-07-27T13:20:29.701846Z
```

## 8. Two invocations at the same time

`fyai` publishes state by one atomic compare-and-set of the arena root. If a
second invocation writes first, the first one loses that operation and must
read again.

Most of the time this is not a problem. A publish makes a new entry for **one**
branch and keeps all the other branches by reference, thus two invocations on
different branches do not obstruct each other. The one that lost reads the new
root, sees that its own branch did not move, and writes again.

A true conflict is only when the **same** branch moved. The
`branch/on_conflict` configuration key says what to do:

| Value | Result |
| --- | --- |
| `abort` | Write nothing and report the problem. The default. |
| `rebase` | Put our turns after theirs. |
| `merge` | The same as `rebase` here. Refer below. |
| `fork` | Save local turns on a new `session/` branch forked from the common base. `/split` enables this in both sessions. |

```sh
fyai config set branch/on_conflict rebase
```

`rebase` and `merge` give the same result for a conflict, and this is correct:
our turns are not published, thus the ref log gives them no time, but their
turns are published and thus already happened. To put them in the order of time
and to put ours on top are the same order.

The default is `abort` because to change the order of a conversation without
being asked is not a decision that a program should make.

A conversation that only one side moved is not a conflict: the publish takes
that head. Only two sides that both added turns need `branch/on_conflict`.

The store merges three ways against the store that this run started from. A
value that only they changed takes their value. A mapping that both changed
merges key by key, thus `fyai config set temperature` in one terminal and
`fyai config set top_p` in another both stay. A sequence of named items, such
as the models of the catalogue, merges item by item by `name` or
`canonical_id`. A value that both changed to different values is a conflict,
and `branch/on_conflict` decides it as it decides turns: `abort` writes nothing
and names each conflicting path, and `rebase` or `merge` keeps the value of
this command and says so. A branch without a catalogue merges against the
embedded catalogue, which both sides started from.

## 9. Sub-agent branches

Each sub-agent call makes a branch below the branch that started it:

```
main
main/agent:explore
main/agent:plan
```

The name of the agent *is* the name of the branch. The `agent:` marker says
that fyai made the name, not a user: `:` is not valid in a name that a user
gives, thus no user branch can look like a sub-agent branch, and no sub-agent
branch can be made by hand.

**The model selects the name of the agent, thus it is arbitrary text and cannot
be used as it stands.** `fyai` reduces the name to one safe path component: it
makes the name lower case, changes each other character to `-`, joins and
removes the runs of `-`, and limits the length. If nothing usable stays, the
component becomes `agent`. Thus a name such as `Code Reviewer` becomes
`code-reviewer`, and a name of punctuation only cannot make an invalid branch
name or add a level to the path.

**A name that is taken is a clash, and the call fails.** No number is added.
The model is told that the name already exists and chooses another one, thus
the name stays a usable handle for that agent. A sub-agent publishes from its
own process, thus fyai re-reads the branch table before it names a new one:
what a previous sub-agent made is not in the table that this invocation read
when it started.

The parent allocates the name, because it alone sees every sub-agent of one
turn, thus two of them cannot take the same name. It sends the name to the
child with the tool call.

The current sub-agent cannot delegate to another sub-agent. Therefore, an
agent branch has one component below the branch that started it. The
`agent/max_branch_depth` configuration key (8 by default) is a defensive limit
for the branch allocator and for a future recursive implementation.

### 9.1 A fork in the road

By default a sub-agent call is a **fork**: the branch of the sub-agent starts at
the head of the branch that started it, thus the sub-agent sees the
conversation up to the point where it forked and the caller does not have to
summarize it into the task. `context: fresh` on the call starts the sub-agent
from the task alone, which is cheaper and right for work that carries no
context.

A fork keeps the system turn of the conversation it came from, because the
request instructions come from the canonical system turn when the conversation
has one. That framing is what a fork is for. The persona of the sub-agent is
layered on as an instruction message immediately before the task, thus the
sub-agent knows what it is without a second system turn that would not take
effect.

A fork needs a branch to fork *from*, thus a sub-agent run with no branch of its
own is always fresh.

### 9.2 How a sub-agent writes to the arena

The arena is a shared file mapping, and the allocator keeps its free and dedup
state in process memory. A sub-agent runs in a forked child, thus it holds a
*copy* of that state over the *same* pages: if the parent and the child both
allocated, each would write where the other believes there is free space.

A sub-agent therefore drops the mapping that it inherited and opens the arena
again (`fyai_arena_reopen()`). This makes it an independent writer, exactly
like a second invocation, and the CAS in `fyai_publish_root()` arbitrates
between the two as section 8 describes. The teardown is safe in a child because
it is process-local: it unmaps the chunks that this process mapped and closes
its own descriptors. It writes nothing to the shared pages.

Everything that the child inherited stays usable, because the arena maps again
at its recorded base. Canonical data is address-stable across processes, thus
the same addresses hold the same values after the re-open.

The branch holds the full conversation of the sub-agent, and stays in the arena
after the agent stops, thus you can examine what the agent did:

```sh
fyai branch --all
fyai --branch main/agent:explore transcript
```

The forked child speaks the internal `tool/run` JSON-RPC protocol to its parent.
After reopening the arena it publishes its own branch as an independent writer;
the parent keeps its own branch and receives the final report as the tool
result. The separate `fyai agent --rpc` interface is a transient standalone
worker and is documented in `doc/agent-protocol.md`.

## 10. Examples

Try a different model on the same problem:

```sh
fyai "refactor the parser"
fyai branch create alt main        # fork at the newest turn
fyai checkout alt
fyai --set model=claude-opus-5     # only the alt branch changes
fyai "try again, but keep the old API"
```

Recover the state at a ref-log entry as a new branch:

```sh
$ fyai list reflog          # find the entry
 Index │ Ref      │ Kind   │ Model │ When
───────┼──────────┼────────┼───────┼─────────────────────────────
     0 │ main@{0} │ config │ m3    │ ...
     1 │ main@{1} │ config │ m2    │ ...
$ fyai checkout -b recovered main@{1}
```

The new branch has the conversation *and* the configuration of that entry.

**Read the index and use it promptly.** Every later publication to `main` moves
its indices. Creating another branch at `main@{1}` does not itself move
`main`'s branch-local reflog, but a turn, config edit, reset, checkout, or other
publication on `main` does. To keep a point, make a branch at it.

Go back three turns and take a different direction:

```sh
fyai branch create retry main~3
fyai checkout retry
```

Make a branch that the arena does not keep:

```sh
fyai --transient -b scratch "what does this macro do?"
```

Examine what a sub-agent did:

```sh
fyai branch --all
fyai --branch main/agent:explore transcript
```

## 11. Storage format

The arena root is a container mapping. Version 3 puts the state of a branch
that changes rarely in a store under its entry:

```yaml
fyai: 3
HEAD: main                    # the name of the current branch
branches:
  main:
    head:    <turn|null>
    updated: <timestamp>          # the publication of this entry
    op:      <string>             # what made this entry (turn, merge, ...)
    from:    <string|null>        # the previous name, on a rename
    prev:    <branch-entry|null>
    store:
      config:  <mapping>
      catalog: <mapping>          # absent: the embedded catalogue
      created: <timestamp>        # the first publication of the branch
      cwd:     <string>           # the directory the branch started in
      description: <string>
  main/explore-1:
    head:    <turn|null>
    updated: <timestamp>
    op:      <string>
    prev:    <branch-entry|null>
    store:
      config:  <mapping>
      created: <timestamp>
      cwd:     <string>
      agent:   { name: <string>, description: <string>,
                 context: <fork|fresh>, persona: <string|null> }
prev: <root|null>             # the reflog of the arena
```

An entry is one record of the ref log: the head, the time, the operation and
the link to the entry before it. The store holds everything else. A publish
that changes only the head makes a new entry that refers to the same store,
thus each entry between two configuration changes shares one stored object.

The store is an open mapping. A member that this version of `fyai` does not
know is kept on each publish, merged, and exported. A new kind of branch state
is a new member of the store, not a new key of the entry.

The catalogue is part of the store, thus each branch has its own. `fyai catalog
import`, `set`, `delete`, `edit`, `reset` and `update` change the current
branch. A new branch takes the catalogue of its
start point. A branch that is selected before it has an entry takes the
catalogue of the branch that `HEAD` names. A branch without a catalogue uses the
catalogue embedded in the program.

`created` and `cwd` describe where the branch began: the first publication sets
them and every later publication carries them. `updated` is the time of the
entry that holds it, so it advances on every publication, a configuration
change included. `resume` orders the sessions by it.

An arena of version 2 is not read. Run `fyai init --force` to start again.

There are two reflog chains. The `prev` key of the root links to the previous
root, and gives the history of the full arena. The `prev` key of a branch entry
links to the previous entry of that same branch, and gives the history of that
branch. The `<branch>@{N}` reference uses the second chain.

An entry holds no name. This is what makes a rename safe: to move a branch,
`fyai` changes the key in the `branches` mapping and, if necessary, `HEAD`. The
chain of entries below it is not touched and stays correct. The `op` and `from`
keys are a record of what happened, and are not used to find anything.

Each publish operation makes a new branch entry for one branch only, and keeps
the other branches by reference. Thus a change to one branch does not touch the
data of the other branches.

## 12. Compatibility

Version 2 of the root is not compatible with version 1. An older arena does not
open. Use `fyai init` to make a new arena.

An older `fyai` program cannot read a version 2 arena.

## 13. Limits

These functions are not available now:

- Automatic tracking of the branch of a `git` repository.
- Synchronization with a remote arena.
