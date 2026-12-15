# fyai in Rex

Use [Rex](https://www.superlogical.com/rex/) as the window manager of a fyai
fleet. fyai keeps the fleet: workers, tasks, questions and history. Rex keeps
the terminal blocks, their layout and the keys. A fleet needs nothing here to
run. `fyai fleet top` works in any terminal, and these files only add
Rex shortcuts to it.

| File | What it does |
| --- | --- |
| `fyai.lua` | Actions for the Rex configuration: `fyai_top` opens the overview beside the focused terminal, `fyai_next_question` selects the next session that waits. |
| `fleet-window.lua` | A script that opens a window holding the overview of a fleet. |
| `fleet-label.lua` | A script that keeps the label of the overview block showing how many sessions wait, from `fyai fleet watch`. |

## The overview in Rex

Run `fyai fleet top` in a Rex terminal (or `fleet top --host rex`). The
overview finds Rex through `REX_BLOCK` and opens its panes as blocks beside
its own:

- a question pane (`fleet pane --view question`) for each session that waits
  on a question;
- a watch (`fleet pane --view compact`) for each session that runs.

It opens at most `--max-panes` panes (`fleet/top/max_panes`, 4) and closes a
pane a few seconds after its session stops needing it (`fleet/top/hold_ms`).
It never moves the keys by itself. `n` selects the next session that waits
and focuses its pane. A block that you close stays closed while its session
keeps doing the same thing. The doc/user-guide.md section "The overview:
`fleet top`" lists the keys.

## Install

1. Put `fyai` on the `PATH` of the shell that Rex starts, or pass
   `program = "/path/to/fyai"` to `setup`.
2. Load the actions from `~/.config/rex/init.lua`:

   ```lua
   package.path = "/path/to/fyai/contrib/rex/?.lua;" .. package.path
   require("fyai").setup{
     keys = { top = "shift+cmd+f", next = "shift+cmd+j" },
   }
   ```

3. Run `rex config reload`. `rex actions` now lists `fyai_top` and
   `fyai_next_question`.

The terminal that `fyai_top` starts uses the directory passed as `dir`
(`rex do fyai_top dir=/path/to/root`). Without `dir`, Rex picks the
directory, so a key binding that should always open one fleet can pass it:

```lua
rex.bind("shift+cmd+f", "fyai_top", { dir = "/path/to/root" })
```

## Scripts

Open a window for a fleet. The panes split it beside the overview:

```sh
rex do contrib/rex/fleet-window.lua dir=/path/to/root panes=6
```

Show the number of waiting sessions in the label of the overview block
(`fyai-top (2 waiting)`). The label updates as questions open and close:

```sh
rex do contrib/rex/fleet-label.lua dir=/path/to/root
```

`fleet-label.lua` shows how to read the stream. `fyai fleet watch --output
json` writes one JSON object per line: first a `snapshot` of every session,
then `member.added`, `member.removed`, `member.restarted`, `state`,
`question.opened` and `question.closed`. Each event has a `seq` that counts
up from 1 with no gaps.

## What these files never do

They answer no question and type nothing into a worker. Answers go through
fyai (`a` in the overview, the question pane, or `fyai session answer
--request ID`). fyai checks that the question is still open before it
delivers an answer. The only keys the actions send go to the overview
(`n`).

## Status

The Lua follows the Rex documentation for actions, layouts, `rex.block` and
`rex.exec.start`. Nobody has run the Lua against a live Rex yet.
tests/cases/fleet_top.sh tests the fyai side (`fleet top --host rex`) with a
fake `rex` program. The commands that fyai runs (`rex version`, `rex run
--json`, `rex block ls --json`, `rex block close`, `rex block focus`) were
checked against a live Rex 1.0.1.
