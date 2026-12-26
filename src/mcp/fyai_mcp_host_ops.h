/*
 * fyai_mcp_host_ops.h - what the MCP client asks of its host
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_MCP_HOST_OPS_H
#define FYAI_MCP_HOST_OPS_H

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

#include "fyai_mcp_oauth.h"

struct fyai_mcp;

/*
 * The operations of section 5.6 of doc/library-split-sdd.md, for
 * authorization. The client keeps the protocol; the host keeps the
 * credentials and reaches the user. @data is that of fyai_mcp_set_host().
 */
struct fyai_mcp_host {
	/* The record @name of the token store, or NULL. The caller frees it. */
	char *(*record_load)(void *data, const char *name);
	/*
	 * Save the record @name under the lock of the store. Returns 0, -1, or
	 * -2 when another process holds the lock and the caller tries again.
	 */
	int (*record_save)(void *data, const char *name, const char *json);
	/*
	 * The secret that the indirection @ref names, or NULL with a
	 * diagnostic. The caller clears and frees it.
	 */
	char *(*secret)(void *data, fy_generic ref);
	/* Show the authorization page of @server to the user and open it. */
	void (*open_url)(void *data, const char *server, const char *url);
	/* The token refresh, with the contracts of fyai_mcp_oauth.h. */
	struct fyai_mcp_oauth_refresh *(*refresh_submit)(void *data,
			const struct fyai_mcp_oauth_spec *spec,
			fyai_mcp_oauth_done_fn done, void *userdata);
	void (*refresh_cancel)(struct fyai_mcp_oauth_refresh *request);
	void (*refresh_destroy)(struct fyai_mcp_oauth_refresh *request);
	void (*refresh_abort)(struct fyai_mcp_oauth_refresh *request);
};

/* The host of fyai; its data is the context. */
extern const struct fyai_mcp_host fyai_mcp_host_fyai;

/* @host and @data must outlive the client. */
void fyai_mcp_set_host(struct fyai_mcp *mcp, const struct fyai_mcp_host *host,
		       void *data);

#endif
