# Plan: terminal hosts for `!cmd`, pty shells and fleet panes

Goal: show a bang command (`!cmd`), a pty shell session of the model, and a
pane of `fleet top` in a pane of the terminal manager (Rex, tmux, later
kitty, wezterm, zellij) instead of a fyai tile, without giving up what fyai
does for the program.

## Decisions

- **fyai owns the program; the pane mirrors it.** The program keeps running
  under the tool child: the sandbox and view, the record in the transcript and
  CAS, and `shell_output` / `shell_input` for the model are unchanged. The
  external pane runs `fyai session terminal NAME`, a client that mirrors one
  terminal session and forwards keys and resizes.
- **A setting decides.** With `display/terminal_host` set to an external host
  (or `auto` finding one), every tile that would open for a bang or a pty
  shell opens in an external pane instead; `/zoom NAME` focuses that pane.
- **Closing the pane closes the program**, as closing its tile does. A way
  to detach is left for later (background sessions and daemons).
- **Rex and tmux in this round**, behind one host module that `fleet top`
  uses too.

## Hosts

| Host | open | close | focus | alive |
|---|---|---|---|---|
| `tiles` | work-pane tile (today) | – | – | – |
| `rex` | `rex run --split=… --focus=false --label … --json -b ANCHOR -- CMD` | `rex block close ID` | `rex block focus ID` | `rex block ls --json` |
| `tmux` | `tmux split-window -d -P -F '#{pane_id}' -t $TMUX_PANE -- CMD` | `tmux kill-pane -t ID` | `tmux select-pane -t ID` | `tmux list-panes -s -F '#{pane_id}'` |

`auto`: `tmux` when `$TMUX` is set, `rex` when `$REX_BLOCK` is set, else
`tiles`. Each external host is tested with a fake CLI on PATH that logs its
arguments.

## Status

Step 1 is done: `fyai session terminal NAME [--in SESSION]`
(`src/cmd/fyai_cmd_session_terminal.c`, test `session_terminal`). It watches
the session (`fyai_remote_watch_open()`), asks for the UI model, mirrors it,
and writes the bytes of the terminal text of NAME as they are; the keys, the
size and, on a hangup or SIGTERM, the close go to the worker as
`fyai_terminal_input`, `fyai_terminal_size` and `fyai_terminal_close`, which
the server now takes from a watcher. Its status is the status of the program
(128 + the signal for a signal). It writes no frames of its own, so a pty
driver step reads the capture (`wait`, `wait-count`), not the window.

Steps 2 to 5 are done:

- `src/remote/fyai_term_host.{c,h}` opens, closes, focuses and lists the
  panes of Rex and tmux; `fleet top` uses it, and `display/terminal_host`
  (`tiles|auto|rex|tmux`) selects the host of a session.
- The client of a session (`remote_ui_term_external()` in
  `fyai_remote_ui.c`) opens a pane for each new terminal that is not of a
  sub-agent, a bang or a shell of the model, and starts a server
  (`serve --once`) when none runs. A notice of the client names the pane.
  The client keeps the pane id, and `/zoom NAME` focuses it
  (`remote_ui_zoom_external()`). When the host fails, the terminal shows in
  a tile.
- Tests: `terminal_host_tmux` (two bangs: keys, output, a close by hangup)
  and `terminal_host_tmux_shell` (a shell of the model: no focus, `/zoom`,
  keys, output, a close by hangup), each with a fake `tmux`.
- Checked against a live Rex 1.0.1: `rex version` for detection, the
  `block_ids` key of `rex run --json`, the `{blocks: [{block_id, ...}]}` shape
  of `rex block ls --json`, and `rex block close ID` / `rex block focus ID`.
- Docs: user guide (14, "Terminals in panes of tmux or Rex"), CHANGELOG.

## Steps

1. **`fyai session terminal NAME`.** A remote client of the session that shows one
   terminal session full screen, built on the mirrors that the remote client
   already has (`fyai_remote_ui.c`, `fyai_tools_mirror_open()`). It ends when
   the program ends or the session goes. Test: a pty shell started in one
   session, typed into and read from a second client under the pty driver.
2. **Host module.** Move the rex host out of `fyai_cmd_fleet_top.c` into a
   shared module (open/close/focus/alive by id); add `tmux`; add
   `display/terminal_host` (`auto|tiles|rex|tmux`). `fleet top --host` takes
   the same names.
3. **`!cmd` in an external pane.** The bang starts as today; instead of a tile
   the host opens `fyai session terminal bang-N --in SESSION`. The transcript shows a card that
   names the pane, and the output is recorded on exit as now. Closing the
   pane ends the program, as closing its tile does today: the mirror sees
   the hangup and closes the session (`fyai_tools_session_close()`), so the
   program gets SIGHUP and SIGTERM and its output is recorded.
4. **Pty shells in external panes.** The same for the model's tty sessions;
   the pane closes when the program ends, and closing the pane ends the
   program; `/zoom NAME` focuses it.
5. Docs (user guide, commands, config sample), contrib/rex README, CHANGELOG.

## Open questions

- A session in the terminal process (`FYAI_NO_SPLIT`) has nothing to attach
  to, and keeps tiles. A split session with no server starts one.
- Background sessions and daemons: a program that should outlive its pane
  (a server, a watcher) needs a way to detach instead of close. Decide later,
  together with how `/background` and parked sessions treat external panes.
- Sub-agent tiles: same treatment later?
