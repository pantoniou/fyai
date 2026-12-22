# MCP OAuth

## Overview

`fyai` supports OAuth 2.0 authorization-code login for remote MCP servers. The
implementation uses PKCE and a loopback redirect receiver. OAuth operations use
the application event loop.

MCP resource authorization and [ChatGPT plan authorization](chatgpt-auth.md)
share the provider-independent browser receiver and PKCE helpers. Their client
registration and logout rules differ; the MCP rules below do not apply to
ChatGPT registrations.

Browser login is disabled unless the server configuration contains:

```yaml
auth:
  type: oauth
  allow_browser: true
```

## Discovery

For a protected MCP resource, `fyai` performs these operations:

1. Read the HTTP authentication challenge.
2. Get the protected-resource metadata.
3. Get the authorization-server metadata.
4. Select a configured client or register a dynamic client.
5. Start the loopback receiver.
6. Open the authorization URL.
7. Exchange the authorization code.
8. Retry the parked MCP request.

Each operation has explicit completion, cancellation, and cleanup state.

## Clients

A configured client has a stable redirect URI. It remains configured after
logout.

A dynamic client is bound to the loopback URI that was used for registration.
Logout removes it from memory. A later login registers a new client for the new
receiver URI.

Use `fyai mcp oauth import-client` to import a downloaded client document. The
command stores non-secret fields in the configuration. It stores the client
secret in the local credential store or records an environment-variable
reference.

## Credentials

Credentials are stored per MCP server in the private fyai state directory.
Updates use the shared authorization lock and atomic file replacement. Raw
client secrets and tokens are not stored in the arena configuration.

Before use, `fyai` refreshes a token that is near expiry. It retries one
authenticated request after an HTTP 401 response. A timer starts refresh five
minutes before expiry.

The refresh (`src/auth/fyai_mcp_oauth.c`) takes the store lock and reads the record
again. If another process renewed the token in the last 30 seconds, `fyai`
uses that token and sends no request. Otherwise it sends the stored refresh
token, and saves the answer under the lock. A cancel lets a token request that
is out end, so that a rotated refresh token is not lost; logout aborts it, so
that the deleted record stays deleted. MCP OAuth does not use the credential
component of the ChatGPT login.

A save of the client registration or of the tokens waits for the store lock
with a timer when a sibling holds it.

Explicit login or logout cancels an active discovery, refresh, or browser wait.
Each terminal path releases the discovery state.

## Loopback receiver

The receiver binds to `127.0.0.1`. It accepts multiple connections because a
browser can request icons or open speculative connections. A request for an
unrelated path gets HTTP 404 and does not stop the login.

The receiver checks the OAuth state value. It reports a bad state, timeout, or
transport failure as a terminal error.

## Tests

The test suite covers:

- configured and dynamic clients;
- client import and secret references;
- login, refresh, logout, and cancellation;
- token rotation and HTTP 401 recovery; and
- loopback receiver success and error paths.

## Spec level

The client follows the 2026-07-28 authorization rules
(`doc/mcp-modern-plan.md`, section 11):

1. Discovery tries the challenge, then
   `/.well-known/oauth-protected-resource/PATH`, then
   `/.well-known/oauth-protected-resource`, at startup and at login. The
   `resource` of the metadata must be the endpoint. The root document can
   also name the bare origin of the endpoint.
2. Authorization-server metadata tries the RFC 8414 and OpenID Connect
   well-known URLs. The metadata must support S256, and its `issuer` must
   match.
3. Registration order: a configured client, then a client ID metadata
   document (`auth.client_metadata_url`, with a server that reads one),
   then dynamic registration with `application_type: native`.
4. A client with a secret uses a token endpoint method that the metadata
   lists. A registration asks to be public, and takes a secret from a server
   that admits no other way.
5. Scopes: the configuration, then the challenge, then `scopes_supported`.
   A 403 with `insufficient_scope` authorizes again with the union of the
   scopes, at most twice for each call.
6. The `iss` of the authorization response is checked (RFC 9207). A change
   of issuer drops the client and the tokens of the old one.

fyai has no document of its own to give as `client_metadata_url`, so the
setting has no default. The optional extensions (client credentials, DPoP,
workload identity, enterprise-managed authorization) are not built.
