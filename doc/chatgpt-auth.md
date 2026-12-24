<!-- SPDX-License-Identifier: MIT -->

# ChatGPT subscription authentication

fyai uses OpenAI's direct token-sharing flow for local open-source clients.
The first login registers the client dynamically. There is no developer
console registration step, client secret, or borrowed Codex client ID.
This flow requires an eligible ChatGPT account and permission to use its plan.
See OpenAI's [sign-in contract](https://developers.openai.com/siwc/token-sharing-open-source/sign-in),
[token reference](https://developers.openai.com/siwc/token-sharing-open-source/token-reference),
and [preview limits](https://developers.openai.com/siwc/token-sharing-open-source/preview-limitations).

## Select the billing route

```sh
fyai auth openai login
fyai auth status
fyai config set auth chatgpt
```

`auth: auto` prefers an available API key, then uses a saved ChatGPT login.
`auth: api-key` selects API credentials. `auth: chatgpt` requires subscription
credentials and never falls back to an API key after an authorization,
refresh, or inference failure. A successful browser login alone does not change
the configured mode.

```mermaid
flowchart TD
    Start[Resolve authentication mode] --> Mode{Configured mode}
    Mode -->|api-key| Key[Resolve API key]
    Mode -->|chatgpt| Plan[Require validated subscription credentials]
    Mode -->|auto| Available{API key available?}
    Available -->|Yes| Key
    Available -->|No| Plan
    Key --> API[API account billing]
    Plan --> Valid{Credentials and endpoint valid?}
    Valid -->|No| Fail[Stop and report error]
    Valid -->|Yes| Public[Public Responses API with direct plan scope]
    Public --> Permission[ChatGPT app limits and credit permissions]
```

The granted `chatgpt.tokens.use.direct` scope authorizes the subscription route.
ChatGPT Settings can permit credit use after plan limits. Subscription access
therefore does not promise zero charges. With the Codex CLI signed in to the same account, `fyai auth usage`,
`/usage` and the footer of a session show the limits of the plan
(`subscription-backends.md`). Without it, `/usage` shows the recorded token
totals of the selected conversation and links to
[ChatGPT usage settings](https://chatgpt.com/settings/usage), and the footer
shows the plan. fyai queries no private usage endpoint itself. The
implementation has mock coverage, but live account eligibility and billing
behavior require verification with the account in use.

## First registration and returning login

Before authorization, fyai saves a UUID host URI. It reuses this URI across
invocations and logout. The initial client ID is `dynamic_agent_client`.
OpenAI returns an issued client ID bound to the selected account or workspace.
fyai saves that registration before exchanging the code, so an exchange failure
does not lose the issued ID.

The browser request uses PKCE S256, state, an OIDC nonce, resource
`https://api.openai.com/v1`, and scopes `openid profile email offline_access
resource.invoke chatgpt.tokens.use.direct`. New registration also sends
`agent_name_hint=fyai` and the host URI. The exact loopback redirect URI is used
again in the token exchange. The receiver binds to `127.0.0.1` and tries ports
1455, 1457, then an available port.

```mermaid
sequenceDiagram
    actor User
    participant F as fyai invocation
    participant S as Local credential store
    participant O as auth.openai.com
    F->>S: Save or load stable host URI
    F->>F: Start loopback receiver#59; generate state, nonce, PKCE
    F->>User: Open authorization URL
    User->>O: Sign in and grant plan permission
    O-->>F: Callback with state, code, issued client ID
    F->>F: Check state and callback result
    F->>S: Retain pending issued registration
    F->>O: Exchange code with issued ID, verifier, redirect, resource
    O-->>F: Access, refresh, ID tokens, scope, expiry
    F->>O: Retrieve JWKS
    O-->>F: Signing keys
    F->>F: Verify identity and direct plan scope
    F->>S: Lock and atomically save validated token set
    F-->>User: Report active registration
```

ID token validation checks the RS256 signature, issuer, issued client audience,
expiry, issued-at time, optional not-before time, and login nonce. Returning
login and refresh must preserve the saved subject. A supplied authorized-party
claim must match the client ID. Missing direct plan permission is a failure.
Tokens are activated only after validation. A failed login does not replace
another active account's credentials.

```sh
fyai auth accounts
fyai auth login --account CLIENT_ID
fyai auth login --new-account
fyai auth login --no-browser
fyai auth login --manual
```

A returning login uses the saved issued client ID. fyai omits ID tokens from
printable authorization URLs. `--new-account` starts another registration.
`--no-browser` prints the URL while retaining the loopback receiver.
`--manual` reads a complete pasted callback URL for a browser on another
machine. It also works as `/auth login --manual` in a session.

For SSH login:

1. Run `fyai auth login --manual` or `/auth login --manual` on the SSH host.
2. Open the displayed authorization link in your local browser.
3. Complete sign-in. The loopback callback can fail to load locally; copy its
   complete URL from the browser address bar.
4. Paste that URL into fyai on the SSH host. No port forwarding is required.

The callback contains a one-use code, state, and the issued registration ID.
fyai checks the callback URI and state, then exchanges the code with its PKCE
verifier. A raw access token or bare code is insufficient for this validated
registration flow. Pasted callbacks are consumed before session history or
transcript recording. Invalid URL input can be corrected while the session
continues to wait. `^C` or Escape cancels. Device-code login is unsupported.
Legacy
Codex-compatible credentials require a new login.

## Inference

Subscription requests use `https://api.openai.com/v1/responses` with a bearer
token, `stream:true`, and `store:false`. fyai sends the full required history,
converts system input to developer input, and groups local function/custom tools
in the `fyai` namespace. Hosted web search remains a top-level tool. Native
shell and hosted MCP tools are unavailable through this path; local MCP tools
can be exposed as functions.

Custom endpoints and response chaining are rejected. Unsupported preview
parameters are omitted. Model discovery uses public `/v1/models` and preserves
the visible server ordering. Server-side compaction is disabled; context
compaction uses streamed summarization. See OpenAI's
[models and inference contract](https://developers.openai.com/siwc/token-sharing-open-source/models-and-inference)
and fyai's [compaction documentation](openai-compaction.md).

Plan-limit and eligibility errors stop the request without API-key fallback.
Transient provider failures follow the ordinary retry policy. A streamed
request is retried only before content has been presented.

## Refresh and concurrent invocations

Refresh uses the issued client ID and the same resource. A cross-process lock
protects rotation. Waiting for the lock uses timers in the invocation event
loop. After acquiring it, fyai reloads the latest saved credentials so another
invocation's completed rotation can be reused. It refreshes near expiry or
when a forced refresh is required.

```mermaid
sequenceDiagram
    participant F as fyai invocation
    participant S as Local credential store
    participant O as auth.openai.com
    F->>S: Acquire lock and reload latest registration
    alt Saved token remains valid and refresh is not forced
        S-->>F: Reuse latest access token
    else Refresh required
        F->>O: Retrieve JWKS before redeeming refresh token
        O-->>F: Signing keys
        F->>O: Refresh grant with issued client ID and resource
        O-->>F: Rotated token set
        F->>F: Validate identity, expiry, and retained direct scope
        F->>S: Atomically replace token set
    end
    F->>S: Release lock
```

One refresh runs in a process at a time. A request that needs a token while
the refresh runs waits for it. A request that the server rejects with HTTP 401
forces one refresh, unless the stored token is not the one that the request
sent. In that case the request repeats with the stored token. The agent and
the transport use the same component (`doc/credential-sources-plan.md`).

A cancel of a request that waits for the refresh removes only that request. A
cancel after the token request started lets the request end, because the
provider can rotate the refresh token when it receives the request. The new
tokens are saved under the lock. One timer starts a refresh five minutes
before the token expires. It reads the store first, so a token that another
process renewed starts no refresh.
At exit, fyai waits up to 30 seconds for a token request that a cancel left
out, so that the rotated tokens are saved.

A signing-key retrieval failure leaves the rotating refresh token unredeemed.
Refresh may retain the previous scope if the response omits it, but a narrowed
scope is rejected. Validation or refresh failure stops subscription use.

## Logout and storage

```mermaid
sequenceDiagram
    actor User
    participant F as fyai invocation
    participant S as Local credential store
    participant O as auth.openai.com
    User->>F: auth logout
    F->>S: Acquire lock and load active registration
    F->>O: Discover revocation endpoint
    F->>O: Attempt refresh-token revocation with issued client ID
    O-->>F: Revocation result or failure
    F->>S: Clear active tokens#59; retain host and registration identity
    F->>S: Release lock
    F-->>User: Report local logout and any unconfirmed revocation
```

Remote revocation is best effort. Local logout clears the active access,
refresh, and ID tokens, scope, and expiry even if remote revocation cannot be
confirmed. It retains the host URI and issued client ID for returning login.
Other saved registrations remain intact.

Secrets live in the machine-local credential store, never in canonical arenas
or model tool arguments. The existing platform backends are macOS Keychain,
optional Linux Secret Service, and an atomic mode-0600 file at
`$XDG_STATE_HOME/fyai/auth.json` or `~/.local/state/fyai/auth.json`. Each issued
client ID has a separate registration record. The host URI is shared on this
host. This storage is an explicit exception to arena-only persistence.

Set `FYAI_AUTH_STORAGE=file` to use only the private file store and bypass
the system keyring. The functional test harness selects this mode so tests
cannot read or change the machine's saved registrations.

All authorization, lock waits, refresh, and cancellation run within the current
invocation. There is no daemon. Isolated supervised bootstrap does not support
ChatGPT login; see the [transport limitations](agent-transport-isolation-sdd.md).
[MCP OAuth](mcp-oauth.md) shares browser-flow helpers but has different client
registration and logout rules.
