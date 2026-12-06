# Output and terminal UI

`doc/terminal-ui-rules.md` is the authoritative specification for `src/front/`.
Read it before making terminal UI changes.

## Sink, rendering, page, and work pane

- **Single rendering sink:** `src/front/fyai_sink.c` is the sole rendering
  component. Route every user-visible byte through it: producers supply
  Markdown and the sink handles presentation (`tests/sink-only.sh`,
  `tests/sink-only-allow.txt`).
- **Logical streams:** Tag output by semantic stream—`TRANSCRIPT`, `NOTICE`
  (command results, tables), `STATUS` (banners, spinners, usage, tool echo),
  `DIAG`, and `MACHINE` (never decorated). Use `fyai_result()`,
  `fyai_report()` (plain text), `fyai_sink_markdown()`, and
  `fyai_sink_write()`.
- **Backend abstraction:** Sinks implement `struct fyai_sink_ops` (any hook
  may be `NULL`), and producers must never inspect which backend is active.
  While the terminal UI is running, output goes through `fyai_ui_present()`,
  never directly to stdout.
- **Separation policy:** `src/front/fyai_flow.c` owns all vertical spacing
  rules. Producers declare semantic units with `fyai_sink_unit()` and never
  count blank lines; every output commit path calls `fyai_flow_observe()`.
- **Transcript documents:** `src/front/fyai_output.c` owns transcript
  documents and persists them as `display_outputs`. Do not add a second
  transcript renderer; tool headers are rendered exclusively by
  `markdown_render_tool_head()`. Sub-agents and tool children must not write
  to fd 1 (`sink_may_present()`) and must never redirect streams to stderr.
- **Render-path reentrancy:** Never call `fytim_pump()` from a render path;
  set `frame_pending` instead.
- **Stateless page layout:** `fyai_page.c` (`data/page.yaml`) rebuilds the
  page every frame purely from `struct fyai_page_state`; never cache rendered
  page state. Whenever the page source changes, regenerate
  `tests/data/page-source-golden.txt` with `FYAI_PAGE_GOLDEN_WRITE` and
  explain the change in the commit message.
- **Work pane and chrome:** `src/front/fyai_workpane.c` owns pane layout,
  focus, and zoom; `src/front/fyai_chrome.c` owns tile chrome. Producers
  declare intent without calculating dimensions, and must use
  `fyai_sink_band_*()` rather than `fyai_ui_*` band helpers.
- **Markdown and themes:** Construct all Markdown renderers with
  `markdown_renderer_new()`. Derive all colors, glyphs, and gutters from theme
  roles; never hard-code ANSI color escapes or theme name lists in C. Keep
  `libfypalette` optional.
- **Terminal probing and tables:** Query terminal capabilities exclusively via
  `fyai_terminal_probe()`. Render Markdown tables with
  `fyai_generic_to_markdown()` and a `renderopts` generic (`stats` retains its
  custom formatter). Export (`fyai_export_view()`) operates outside the sink
  and must work without `display_outputs`.

## Interactive behavior

Test terminal input, signals, and resize handling under a real PTY; non-TTY
tests exercise the blocking fallback.

- `/` invokes a slash command; `//` sends a literal leading slash.
- `Ctrl-C` clears non-empty input, exits at an idle prompt, or cancels an
  active turn; both `Escape` and `SIGINT` route through `fyai_ui_interrupt()`.
  Keep `ISIG` enabled on the terminal.
- `/resume` switches sessions without moving `HEAD`; `/checkout` moves `HEAD`
  (checking out a historical ref forks a new `session/` branch). `/reset` and
  `/rewind` move the branch head. `/btw` forks a sub-agent onto `agent:btw-N`.
- Request-shaping settings persist through the normal commit path; display
  settings remain session-only. `/compact` records `compacted_from`.
