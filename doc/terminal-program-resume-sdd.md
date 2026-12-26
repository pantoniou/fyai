# Software Design Document: Terminal program resume (OSC 7577)

- **Project:** pantoniou/fyai
- **Status:** Proposed; implementation has not started
- **Date:** 2026-12-06
- **Repository path:** `doc/terminal-program-resume-sdd.md`
- **Sources:** the Rex "Session Restore" page and the Program Resume Protocol (OSC 7577) specification, read 2026-12-06 from `superlogical.com/rex/docs`; the unofficial client `shuv1337/rex-rune` (a viewer of resume records, with test reporters in `scripts/program-resume-*.py`). The Rex server source is not public. Repository facts were checked by source inspection only; nothing was built or run.

## 1. Purpose

When a terminal that hosts fyai restarts (Rex server restart, reboot, crash), the pane should come back in the same fyai session instead of an empty shell. fyai already restores a conversation with `fyai resume <branch>`. What is missing is telling the terminal that command.

OSC 7577 is a generic terminal protocol, not Rex-specific. A program reports its own resume command in an escape sequence authenticated by a per-terminal token. The terminal stores it and may run it after a restart. fyai becomes a *reporting program*. It is not a terminal.

### 1.1 Goals

1. Report `fyai resume <branch>` (plus `cwd`) while an interactive session on a stored branch is live.
2. Keep the record correct when the branch changes, and remove it when the user ends the session.
3. Never leak the token, and never let a child process of fyai register a resume command.
4. Do nothing when the terminal does not offer the feature.

### 1.2 Non-goals

- Acting as a terminal or consuming records. fyai does not read OSC 7577 and does not implement the `program_resume_records` Rex API.
- Restoring terminal state (modes, alternate screen, scrollback). The spec says a resumed program starts with default modes.
- Restoring live work itself. The core keeps it (see 3.7); the resumed frontend only reattaches.
- Writing Rex trust rules. See section 9.

## 2. Protocol summary

A report is `ESC ] 7577 ; BODY ESC \`.

```text
BODY  := pair (":" pair)* ":mac=" hex64
pair  := key "=" value            key [a-z]+, value [A-Za-z0-9_.,+/=-]*
```

| Key | Meaning |
| --- | --- |
| `pid` | Owning process: the one the command brings back. Required. |
| `time` | Unix seconds. Required. The terminal ignores a report more than about 60 s off its clock, or older than the last accepted one for the same pid. |
| `argv` | `base64(elem),base64(elem),…`. First element is a bare command name (not starting with `-`) or an absolute path. Required unless `clear`. |
| `cwd` | base64 of an absolute directory. Optional. If it is gone at resume time, the terminal does not resume. |
| `clear` | `1`. Removes the record. Exactly one of `argv` and `clear`. |
| `need` | Keys the terminal must understand. fyai does not use it. |
| `mac` | Last key. `hex(SHA-256(BODY_BEFORE_":mac=" ":" TOKEN))`. Plain SHA-256, not HMAC. |

- **Feature detection:** the report is only valid if `OSC7577_TOKEN` is set in the environment of the first process on the pty. There is no query or reply.
- **Token:** 22–64 characters of `[A-Za-z0-9_-]`, random, new for each terminal.
- **Text rules:** decoded values must be valid UTF-8 with no control characters (U+0000–U+001F, U+007F, U+0080–U+009F). Empty argv elements are allowed except the first.
- **Limits (minimums terminals accept):** 2048 bytes for the whole sequence including the OSC prefix and terminator, and 64 argv elements. A command that does not fit should be preceded by a `clear`.
- **Test vector.** Token `dummy-token-replace-me`; body `pid=74877:time=1795543200:clear=1` gives mac `c30603369f98fef581a4098be889175b0c74f0641e49f8b25f4326cb38f97c93`. The spec publishes more vectors, which become unit tests.

## 3. Design

### 3.1 Component

One new unit, `src/front/fyai_resume_report.c/.h` (frontend layer, next to the terminal code). It has no dependencies beyond libc and a SHA-256 routine.

```c
/* Take OSC7577_TOKEN out of the environment; NULL without a valid token. */
struct fyai_resume_report *fyai_resume_report_open(void);
void fyai_resume_report_enable(struct fyai_resume_report *r);   /* the frontend */
void fyai_resume_report_lost(struct fyai_resume_report *r);     /* the terminal ends */
int  fyai_resume_report_set(struct fyai_resume_report *r, const char *const *argv,
                            size_t argc, const char *cwd);
int  fyai_resume_report_clear(struct fyai_resume_report *r);
void fyai_resume_handoff(void);        /* the token for the next image, before an exec */
void fyai_resume_handoff_end(void);    /* the exec failed: take it out again */
void fyai_resume_report_close(struct fyai_resume_report *r);    /* sends nothing */
```

- Body building, base64 and the mac are pure functions, separately testable against the spec vectors. The time source is injectable so tests do not need delays.
- `set` is idempotent: it skips the write if argv and cwd equal the last report and less than a refresh interval has passed. Calling it from several places is harmless.
- `set` rejects what it cannot report (control characters, over 2048 bytes, over 64 elements). It then sends `clear` so a stale command does not stay (spec: a command that cannot be reported SHOULD clear).
- The write goes directly to the controlling terminal (`/dev/tty`, or the already-open tty fd). It must not go through the transcript sink or stdout. Rex's own reporters do the same. fyai's rule that transcript output left stdout does not apply here: this sequence is control traffic, not transcript.

### 3.1.1 State machine

The reporter is a state machine (`doc/rules/components-and-diagnostics.md`), not a set of flags:

| State | enable | set(cmd) | clear | terminal lost |
| --- | --- | --- | --- | --- |
| `INERT` (token held, no frontend enabled it) | `IDLE` | refused | refused | `ENDING` |
| `IDLE` (no record at the terminal) | n/a | send, `REPORTED` | nothing | `ENDING` |
| `REPORTED` (record live) | n/a | send if changed | send `clear`, `IDLE` | `ENDING` |
| `ENDING` (terminal going away) | n/a | nothing | nothing | n/a |

`ENDING` is absorbing: on SIGHUP, SIGTERM or tty loss the record must stay. A failed write leaves the state unchanged, so the next call retries. The exec handoff (3.3) is allowed in `IDLE` and `REPORTED` only.

### 3.1.2 Who knows the branch

In a split session the worker owns the branch and the client owns the terminal, and the client only mirrors the UI model. So the two halves are separate:

- **Engine** (`fyai_session_resume_publish`): writes the `resume` member of the session store, `{branch, cwd}`, or null when nothing is stored, transient or pinned. It runs on a head change and a branch switch, and is idempotent.
- **Terminal process** (`ui_resume_model` in `fyai_ui.c`): subscribes to the session store and drives the reporter from `resume`: a mapping becomes `set(<exe> resume <branch>, cwd)`, null becomes `clear`.

The same code serves an unsplit session, where one process is both.

### 3.2 SHA-256

The mac is a plain hash, so no HMAC, but fyai has no standalone SHA-256 in `src/` (only OpenSSL's `EVP_sha256` inside `lib/libfyauth/fyai_idtoken.c`). Options:

**Decision:** link OpenSSL in the frontend and use `EVP_Digest` with `EVP_sha256()`. No vendored implementation. The build must make the frontend target link OpenSSL (it is already used by `lib/libfyauth/fyai_idtoken.c`); check the macOS build too. The token is secret material, so the hash input buffer is wiped afterwards (`OPENSSL_cleanse`).

### 3.3 Who reports (process model)

The report must come from the process attached to the terminal, and `pid` must be the process that the command brings back.

| Mode | Reporter | `pid` | Note |
| --- | --- | --- | --- |
| Local interactive (`fyai`, `fyai resume`) | the frontend process | its own pid | Main case. |
| `fyai --remote` / attached client | the client process | its own pid | It owns the tty. The server and worker must not report. Resume command is `fyai --remote … resume <branch>`, reusing the original remote arguments. |
| `fyai serve`, the core or worker, ACP, `-p`/batch, web | none | n/a | No terminal, or the terminal is not the user's. Same as Rex skipping `claude -p`. |

**Enabling.** `main()` takes the token out of the environment in every process, and the reporter stays inert until the frontend enables it. The frontend does so in `fyai_ui_open`, after its check that the interactive config is on and stdin and stdout are ttys. Until then the reporter sends nothing, and `fyai_resume_handoff` hands nothing to an exec. The core, a worker, a server and a batch run never enable it. A worker started by a server or a split client does not even hold a token, since its parent removed it before the fork.

The token is read once at startup in the frontend and removed from the environment immediately (`unsetenv`), keeping a private copy. This single step also meets the "remove the token from everything you start" rule (section 4) for all later children. The earlier it runs, the fewer children can see it.

### 3.4 Command and cwd

- `argv[0]`: absolute path of the running binary (`/proc/self/exe`, or the macOS equivalent), since the environment at resume time may differ and the spec advises an absolute path when the target depends on `PATH`. A bare `fyai` is the fallback.
- `argv`: `resume`, then the branch name. `resume` rejoins the live session of that branch when its worker runs, and starts it from the store when it does not, so one command covers both cases. The configuration and conversation come from the store, so no other flags are needed, and no secrets or system prompts go into the record (Rex stores argv in plain text).
- **Decision:** v1 carries no location flags, only `resume <branch>`. The environment is not restored, so a session that depended on a state or arena override (or `--source-root`) may fail to resume in a new terminal. That is expected and is how we find out which flags matter. Each failure found this way is added to argv as a resolved value, following the spec rule about resolved values going into argv.
- Remote: add the original `--remote` target. Never add credentials.
- `cwd`: the session's recorded start directory, which `resume` already uses to list sessions. If the session has no stored directory, use the process cwd. The spec says that if `cwd` is gone, the terminal does not resume at all. That is the wanted behaviour for a session tied to a directory.
- An unnamed or not-yet-stored session has no branch. Do not report until the first branch write exists. If a session moves to a state with no branch (`/reset` on a fresh session), send `clear`.

### 3.5 When to report

| Event | Action |
| --- | --- |
| Interactive session starts on a stored branch, or `resume` selects one | `set` |
| First persisted turn of a new session creates its branch | `set` |
| `/resume`, `/checkout`, `/session new`, branch rename or fork | `set` for the new branch, or `clear` if none |
| `/clear`, `/reset` | Nothing changes: both stay on the same branch, so the command is the same. |
| Terminal returned after SIGCONT (foreground again) | `set` |
| A child that received the terminal exits (editor, pager, `!` shell) | `set` (last-write-wins terminals) |
| User ends the session (`/quit`, EOF, Ctrl-D, normal exit) | `clear` |
| `/background` or `/detach` | `clear`. The user chose to leave the terminal; the session runs on at the server. |
| `/session new` or `/resume` leaves a busy session running | `set` for the new branch. The old one is no longer this terminal's. |
| SIGHUP, SIGTERM, tty loss, crash | nothing. The terminal is ending and the record is needed. The frontend's existing handoff of busy work to the server runs as before, so the restored pane reattaches. |

Rex drops a record about 2 s after the owning process exits on its own, so `clear` is only needed for a user quit. This also means a crash that exits the process just before the terminal ends still resumes. This is the intended behaviour.

Hook points: the branch-change paths in `src/front/fyai_session.c` and the shutdown path. The exact functions are found during implementation. A single `session_resume_sync(ctx)` function that computes the wanted state from the context and calls `set` or `clear` keeps the call sites small.

### 3.6 Resumed fyai

A resumed fyai is a new process in a terminal with default modes. It sets up the screen as it normally does and reports again on start (spec: "A resumed program SHOULD report again when it starts"). Nothing special is needed beyond 3.5.

A resumed frontend attaches as the controller of the live session. If another client already controls it, the normal attach rules apply (a watcher, or a refusal). A session that was idle and parked is stopped by the server after 30 s and starts again on demand, so the same command works after a long absence.

A resume that fails to find the branch (deleted, store moved) falls back to the normal `fyai resume` error. Rex does not retry a failed resume, so there is no loop.

### 3.7 Live resume

The restart cases, for a frontend that reported `fyai resume B`:

| What happened | Core of B | Restored pane |
| --- | --- | --- |
| Terminal or Rex server restarted, core kept running by a server | live, possibly mid-turn | Attaches; the UI, transcript, running tools and open questions come back (`doc/fyai-background-sessions-sdd.md`). |
| Same, and the session was idle for longer than the idle time | stopped, branch saved | Starts the worker from the store. |
| Whole machine rebooted | gone | Starts from the store. The durable restore of waits and monitors applies (`doc/user-guide.md`). |
| The frontend ran with no server (nothing registered) | ended with the frontend | Starts from the store. |

Whether the core survives the loss of the terminal is the existing behaviour: a terminal that closes while work is active hands the session off to the server. This design adds no new core behaviour. It only makes sure the record names `resume`, which reattaches.

Open point: a frontend with no server cannot be reattached, so the report adds nothing over the store case. It is still sent, since `resume` is correct in both.

## 4. Security

The record is a command the terminal later runs as the user, so this is the part to get right.

1. **Never print the token.** It is not written to the terminal, logs, transcript, crash output (`src/core/fyai_crash.c`), the debug trace, or any config dump. The private copy lives in a wiped buffer.
2. **Remove the token from every child.** After the startup `unsetenv`, no child can inherit it. Also check the places that build an environment from something other than `environ`:
   - `fyai_env_sanitize()` in `lib/libfysandbox/fyai_sandbox.c` is an allow-list (`fyai_env_keep`), so it already drops the token for sandboxed tools. A test pins this so a future allow-list entry cannot reintroduce it.
   - Other spawn sites need an audit that they do not pass an explicit or saved environment containing the token: MCP stdio servers (`lib/libfymcp/fyai_mcp.c`), the editor and pager (`src/front/fyai_editor.c`), the pty driver and terminal session (`src/front/fyai_ptydrv.c`, `fyai_terminal_session.c`), the transport boot (`src/transport/fyai_transport_boot.c`), source/event commands (`src/cmd/fyai_cmd_source*.c`), the claude CLI provider (`src/provider/fyai_claude_cli.c`), and `fyai_selfjob.c`.
   - A `!` shell that the user opens is a child that does not report. The spec says a non-reporting program passes the token on. We still remove it, so a shell started from fyai cannot report on its own. This is the conservative choice and costs only that programs started from that shell cannot register resume commands.
3. **Never forward the token** over ssh, into containers, or to a remote worker. The `--remote` client reports locally with its own token. The server never sees it.
4. **No secrets in argv.** Only the branch name, the binary path and the few location flags in 3.4.
5. **Escape on display.** If fyai ever shows a resume command (a debug view), it must escape it. Out of scope for v1.
6. **Root.** Rex does not resume as root. fyai need not special-case this, but it should not report when the effective uid is 0 unless the user opts in, to match the spec's advice for elevated terminals. Config: `display/resume_report` = `auto` (default), `off`, `always`.
7. **Time.** Use the system clock. The terminal and fyai run on one machine.

## 5. Configuration

One key under the `display` settings: `resume_report` with values `auto` (default: on when the token is present and the checks in 3.3 pass), `off`, and `always` (also when root). No per-session state. It follows the usual layering (config, branch, invocation).

## 6. Failure behaviour

Reporting is a hint, so every failure is silent and non-fatal:

- Token absent or malformed: the feature is off for the process.
- Write to the tty fails (`EIO`, `EAGAIN`): drop the report and try again on the next event. Never block the UI. Use a non-blocking write, and drop a report that would block.
- Report too long or not representable: send `clear` (3.1), log once at debug level.
- No more than one report per event, and a simple floor on the rate (for example, coalesce within the same loop iteration) so a burst of branch changes sends one report.

## 7. Testing

Following the repo rules: fix first, then its test; no delays in tests.

1. **Unit** (`FYAI_TEST_ENTRY`; rerun cmake after adding it): base64, body building, mac against the published spec vectors (the clear vector above and the neovim, lazygit and `resume-wrap` examples with token `dummy-token-replace-me`), limits (2048 bytes, 64 elements), control-character and invalid-UTF-8 rejection, `clear` on unreportable input, idempotent `set`. Injectable clock.
2. **pty_driver** (`doc/pty-driver.md`): start fyai under a pty with a known `OSC7577_TOKEN`, read the sequence from the master side, verify the mac, decode and check argv and cwd. Cases:
   - Report after the branch exists; second report after `/resume` and `/checkout`.
   - `clear` on `/quit` and on EOF.
   - No `clear` when the process receives SIGHUP or SIGTERM.
   - Nothing when the token is unset, when stdout is not a tty, and in batch mode.
   - Remote client reports its own command (needs the existing remote test harness).
3. **Environment**: a tool and an MCP stdio child both print their environment; the token is absent in both and in a `!` shell. Also assert the token never appears in the transcript or a crash dump.
4. **Integration, optional** (not in CI, needs a Rex server): the `program-resume-private.py` approach from rex-rune against a real Rex with a trust rule for fyai.

Use `pty_driver` wait-frames after an action (see the project notes); verify with a stress run (`ctest -j96`) before pushing.

## 8. Documentation

- `doc/features.md`: one entry, "Terminal program resume (OSC 7577)", with the config key.
- `doc/user-guide.md`: a short section under resume: what it does, how to enable it in Rex (section 9), the security note that the record holds only the branch name and paths, and `display/resume_report`.
- `doc/commands.md` and the command schema only if a command or flag is added (none planned).
- `CHANGELOG.md`.

## 9. Open questions

1. **Rex trust rule (decided).** Rex resumes only commands a rule trusts. It ships rules for `claude`, `codex`, `opencode` and others, but none for fyai. We will ask Superlogical for a built-in `fyai` rule. Until it exists, the user guide documents a user rule for `init.lua` (the rule format is on the Resume Rules page, read 2026-12-06: `rex.set("resume.trust.fyai", { command = { "fyai", "resume", rex.match.name } })`. Rex builds the command from the rule, takes the report only as a cross-check, and does not trust a program that runs under a non-shell parent. Untested against a real Rex.). Without a rule, reporting has no effect in Rex, though it is still correct for other OSC 7577 terminals.
2. **SHA-256 source (decided):** OpenSSL in the frontend, see 3.2.
3. **Location flags in argv (decided):** start with none, see 3.4.
4. **Remote:** how much of the original `--remote` invocation is available to the client at report time, and does it include anything that must not be stored in plain text?
5. **Non-Rex terminals:** only Rex is known to implement the receiving side. Confirm that emitting the sequence is harmless where it is unsupported. By spec, a terminal ignores a report it cannot verify, and the sequence is only sent when the token variable exists, so a terminal without the feature never gets one.
6. **Pid rule for a wrapper.** If users launch fyai through a wrapper script, the pid in the report is fyai's, not the wrapper's. The spec allows this. Decide whether to document it.

## 10. Implementation order

0. Make the frontend link OpenSSL.
1. `fyai_resume_report` unit with vectors (fix first, then its tests).
2. Token read-and-unset at frontend startup, plus the spawn-site audit and its environment tests. This is also the part with security value even if reporting is deferred.
3. Hook points and `session_resume_sync`.
4. `pty_driver` tests, config key, docs.
