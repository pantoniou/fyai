/*
 * fyai_mcp_oauth.h - the token refresh of an MCP server that uses OAuth
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * One refresh takes the store lock, reads the record of the server again, and
 * decides: another process that refreshed meanwhile has replaced the token, so
 * the request adopts that token and sends nothing; else it sends the refresh
 * token that the store holds. The answer is saved under the lock before the
 * lock is released. The request owns copies of everything it needs, so it can
 * finish after its owner has gone. The discovery, the registration and the
 * browser authorization stay in fyai_mcp.c.
 */

#ifndef FYAI_MCP_OAUTH_H
#define FYAI_MCP_OAUTH_H

#include "fyai_mcp_oauth_spec.h"

struct fyai_ctx;
/*
 * Start a refresh. @done runs once, from the event loop, never from this
 * call. Returns NULL, with a diagnostic, when it cannot start.
 */
struct fyai_mcp_oauth_refresh *
fyai_mcp_oauth_refresh_submit(struct fyai_ctx *ctx,
			      const struct fyai_mcp_oauth_spec *spec,
			      fyai_mcp_oauth_done_fn done, void *userdata);

/*
 * Stop waiting. A refresh that waits for the lock ends. A refresh whose token
 * request is out goes on and saves its answer, because the endpoint can have
 * rotated the refresh token; the owner gets CANCELLED at once.
 */
void fyai_mcp_oauth_refresh_cancel(struct fyai_mcp_oauth_refresh *request);

/*
 * Free the request. A request with a token request out and no owner left ends
 * by itself. Use fyai_mcp_oauth_refresh_abort() when the record must stay as
 * it is, as a logout does.
 */
void fyai_mcp_oauth_refresh_destroy(struct fyai_mcp_oauth_refresh *request);

/* Free the request and drop the token request, whatever it holds. */
void fyai_mcp_oauth_refresh_abort(struct fyai_mcp_oauth_refresh *request);

#endif
