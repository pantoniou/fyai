# Subscription backends

A subscription has usage limits that `/usage` and the footer of a session
show. Each subscription is a backend, as each provider grammar is
(`provider-grammars.md`). The core does not name one.

| Subscription | File | Meters from |
| --- | --- | --- |
| ChatGPT | `src/auth/fyai_sub_chatgpt.c` | `codex app-server`, `account/rateLimits/read` |
| Claude Code CLI | `src/auth/fyai_sub_claude.c` | the CLI, `get_usage` |
| OpenCode Go | `src/auth/fyai_sub_go.c` | the `usage_url` of the catalogue |

## The interface

`src/auth/fyai_sub.h` defines `struct fyai_sub`. Each backend exports one
table, which `src/auth/fyai_sub.c` lists.

- `serves` says that the subscription serves the requests of a configuration;
  `fyai_sub_of()` asks it.
- `target` gives the configuration that asks for the meters of a provider
  name, as in `fyai auth PROVIDER usage`.
- `start`, `collect`, `cancel` and `release` run one query on the event loop.
  `state_size` is the state that the backend keeps for it. `start` and
  `collect` return why they failed, and the core raises the diagnostic, so
  that the footer asks without one.
- `title` and `plan` name the subscription in the footer, with and without
  meters.
- `recorded_fallback` makes `/usage` show the recorded usage when there are no
  meters.

A meter is a row with `provider`, `window`, `percent` and `observed_at`, and
`plan`, `status`, `duration_s` and `resets_at` when the subscription reports
them. A window is named by its length, so windows of any length show.

## ChatGPT

The sign-in of fyai cannot read the limits of the plan. When the Codex CLI is
installed and signed in (`codex login`), fyai starts `codex app-server` and
asks it for the limits. It sends no model request, and Codex keeps its login.
The limits count only when Codex and fyai are signed in with the same email;
an account with several workspaces can have other limits in each. Otherwise
the footer shows the plan and `/usage` shows the recorded token totals.

Under credential isolation the credential transport starts the Codex CLI and
compares the two accounts. The agent asks with the usage profile of the login
and receives only the limits: it has no channel to the program.
