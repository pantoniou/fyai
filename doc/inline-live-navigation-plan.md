# Live panel navigation for inline tool display

## Goal

With `display/tool_display: inline`, keep every live call as a block of the
transcript at its own size, show every live item in the live panel, and let a
click on a panel line or on a block take the user to that call.

## Present state

- `ui_live_level()` (`src/front/fyai_ui.c`) shrinks a block when the calls that
  run do not fit the work rows, then drops it from the transcript
  (`l->collapsed`). `ui_live_panel_add()` lists only collapsed blocks.
- `ui_work_panels()` builds the panel as Markdown through `fyai_panel_list`.
  Its lines carry no click region.
- `fyai_transcript_view_show_block()` scrolls a block into view. `Ctrl-T`
  already uses it (`fyai_ui_inline_keys()`).
- `ui_click_off_tiles()` knows tiles and `panel:` slots, not blocks.
- The page has an `act` node (`{action, arg, text}`) that routes to `ui_act()`.

## Design

1. **`display/live_panel: overflow | always`** (default `overflow`,
   `x-fyai-scope: session`, `x-fyai-model: read`). With `always`:
   - `ui_live_level()` does not shrink or collapse a block; the block keeps the
     rows it asked for.
   - `ui_live_panel_add()` lists every live item, not only collapsed ones.
   - The panel stays under the quarter-of-page cap; the last line counts the
     lines left out.
2. **Panel lines are acts.** Each work line becomes `act: {action: live.goto,
   arg: KEY}`. Open point: `fyai_panel_list` writes Markdown, so check whether
   the page `markup:` node can carry an act; if it cannot, give the list an
   entry type that the page expands to an `act` node. Do not hand-write
   regions in C.
3. **`live.goto`** in `ui_act()`: resolve the call by key, focus it as
   `fyai_ui_inline_keys()` does for a block, then
   `fyai_transcript_view_show_block()`. A call collapsed out of the transcript
   (overflow mode) gets only focus. A fleet member has no block: its action is
   the existing focus of that member. Verify what that is before the patch.
4. **Click on a block.** Extend `ui_click_off_tiles()` to resolve a
   transcript row to a block (`fyai_transcript_view_block_top()` over the
   region rows) and focus it. This is the item of
   `doc/inline-tool-display-plan.md` step 4 that is still open.
5. **Zoom on a block.** A second click, or a `[zoom]` control on the block
   head, opens the block as an overlay of the page, as
   `ui_tile_maximize()` does for a tile, and gives the keys back on close.
   A terminal block shows its full `fyai_terminal_view`; a text block shows
   the last `tool_preview_lines` rows. Zoom stays separate from focus.
   `display/work_controls: none` draws no control and grabs no mouse.
6. **Inline page.** No transcript view, so the terminal owns the scrollback:
   `live.goto` focuses only. State this in the setting description.

## Patch series

1. config key `display/live_panel`, schema, docs-commands if a verb uses it.
2. `ui_live_level()` and `ui_live_panel_add()` honour it (unit test).
3. panel lines as acts, `live.goto` handler, page source golden
   (`FYAI_PAGE_GOLDEN_WRITE`, say why).
4. block click focus.
5. block zoom.
6. PTY cases, then `doc/terminal-ui-rules.md` and `CLAUDE.md`.

## Verification

- Unit: level and list with `always` for 1, 3 and 8 live calls.
- PTY (`tests/cases/ui_live_panel_*.sh`): with `always`, three long `shell`
  calls keep their blocks and three panel lines; a click on a line scrolls a
  scrolled-back view to its block and moves the edge marker; a click on a block
  focuses it; zoom opens and closes with the keys returned. Wait on screen
  state, never on a delay.
- Normal and ASAN suites; `ctest -j96 --repeat until-fail:5` for the PTY cases.

# Collapsed per-turn diff

## Goal

Show what a group of tool calls changed as a count, `N files, +A -D`, with one
line for each file, and keep the whole diff one action away.

## Present state

- `fyai_turn_run_tool_diff()` (`src/core/fyai.c`) captures the project after a
  group of calls and calls `fyai_present_tool_diff()`
  (`src/front/fyai_display.c`).
- `fyai_present_tool_diff()` draws one fenced `diff` block, limited by
  `fyai_tool_preview_lines(cfg, "diff")`, which is -1 (whole) for the default
  `tool_detail`. It stores the whole source as a `tool_text` fragment, so replay
  draws the same block.
- A patch or file-write call, while the turn is tracked, names its files only
  (`fyai_emit_patch(..., true)`).
- No code counts added and removed lines of a unified diff.

## Design

1. **`display/tool_diff_view: full | stat | total | none`** (default `full`,
   `x-fyai-scope: session`, `x-fyai-model: read`: it hides model work from the
   user only when `none`, which makes it `review`; use `review`). `view/tool_diff`
   still decides whether the project is recorded; this key decides only what is
   drawn.
2. **One counting function**, `fyai_diff_stat()` in `src/core/fyai_diff.c`:
   it reads a unified diff and returns, in a builder, a sequence of
   `{path, added, removed, binary}`. It counts lines that start with `+` or
   `-` inside a hunk, and does not count the `+++` and `---` header rows. Test
   it with renames, a new file, a deleted file, a binary file and a
   "\ No newline" row.
3. **`total` render.** One line, `N files changed, +A -D`, with the counts in
   the roles `diff.lineno.add` and `diff.lineno.del`, from the same
   `fyai_diff_stat()`.
3. **`stat` render.** In `fyai_present_tool_diff()`, build a Markdown table
   with `fyai_generic_to_markdown()` and a `renderopts` generic, as the
   rules require for every table: path, `+A`, `-D`. A total row follows when
   there is more than one file. The roles `diff.added` and `diff.removed`
   colour the counts; do not write an escape in C. Limit the rows to a
   `display/` cap and end with a line that counts the files left out.
4. **Stored form.** The stored fragment stays the whole diff. Replay and the
   fullscreen view derive the summary from it with the same function, under the
   setting of the replaying session. A session that sets `full` later sees the
   whole diff of an old turn. Export (`fyai_export_view()`) always writes the
   whole diff: it is outside the sink.
5. **Expand.** On the fullscreen page the summary is a block with an
   `act: {action: diff.toggle, arg: KEY}`, drawn through the same click path as
   `live.goto` (step 3 of the live-panel plan). One action shows the whole diff
   under the table and a second hides it. A page with no mouse uses
   `Ctrl-T` focus and Enter on the block, as for a terminal block. The state
   is per view and is not stored. On the inline page, with no click path, the
   summary is not interactive: `full` is the only way to see the diff.
   `view diff` shows the whole of any state at any time.
6. **Interaction with the other settings.** `tool_detail: none` already gives
   0 rows; the summary is still drawn, because it costs one table. `brief`
   and `full` leave the key alone.

## Patch series

1. `fyai_diff_stat()` and unit tests in `tests/fyai_diff_test.c`.
2. config key, schema, `fyai_present_tool_diff()` and replay.
3. expand action (after patch 3 and 4 of the live-panel series).
4. PTY and output cases; `doc/user-guide.md`, `doc/terminal-ui-rules.md`.

## Verification

- Unit: the counts for each diff shape listed above.
- `tests/cases/tool_diff.sh`: with `stat`, a two-file change shows the table
  and the counts, not `diff --git`; replay under `full` shows the whole diff;
  `--output` of export keeps the whole diff.
- PTY: click on the summary shows the diff; a second click hides it; wait on
  screen state.
- Normal and ASAN suites.
