/*
 * fyai_mcp_host_ops.h - what the MCP client asks of its host
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_MCP_HOST_OPS_H
#define FYAI_MCP_HOST_OPS_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

#include "fyai_ask_types.h"
#include "fyai_jsonrpc.h"
#include "fyai_mcp_feed.h"
#include "fyai_mcp_oauth_spec.h"
#include <libfyaml/libfyaml-util.h>

struct fyai_curl_pump;
struct fyai_mcp;

/*
 * The settings of the client, as they are now. The client asks each time, so
 * a change of the configuration takes effect. The strings and the generics
 * stay valid while the builder @gb does. They start empty: NULL, zero and
 * fy_invalid. The host sets what it has.
 */
struct fyai_mcp_options {
	struct fy_generic_builder *gb;	/* holds what stays for the session */
	struct fy_generic_builder *arena; /* holds the tools and kinds */
	struct fyai_curl_pump *pump;	/* of the HTTP transfers */
	const char *user_agent;
	fy_generic servers;		/* name -> server entry */
	fy_generic controller;		/* names that a controller gave */
	const char *auth_token;
	const char *endpoint;		/* without @servers: the one server */
	const char *protocol;		/* auto, modern or legacy */
	const char *protocol_version;
	fy_generic sources;		/* policy of the attached sources */
	fy_generic sources_attach;	/* "listed" or "any" */
	int timeout;
	int probe_timeout;
	int mrtr_rounds;
	bool enabled;
	bool logging;
};

/*
 * The operations of section 5.6 of doc/library-split-sdd.md, for
 * authorization, elicitation, events and the start of a stdio server. The client keeps
 * the protocol; the host keeps the credentials, reaches the user and confines
 * what it starts. @data is that of fyai_mcp_set_host().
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

	/* Whether a form can reach a user, so that the client declares it. */
	bool (*can_elicit)(void *data);
	/* Whether a server may ask at all; a delegated agent declines. */
	bool (*may_ask)(void *data);
	/* Whether an answer that the invocation gave is left. */
	bool (*batch)(void *data);
	/*
	 * Take the next answer for @question, report @notice with it and parse
	 * it into @reply. Returns 0, or -1 when the text cannot be kept. Call it
	 * only when batch() is true.
	 */
	int (*batch_answer)(void *data, const char *notice, fy_generic question,
			    struct fyai_ask_reply *reply);
	void (*replies_free)(struct fyai_ask_reply *replies, size_t n);
	/*
	 * Put @questions to the user, as @from asks them. @done runs one time,
	 * unless ask_close() takes the questions of @user back first. Returns 0,
	 * or -1 when nobody can be asked.
	 */
	int (*ask)(void *data, fy_generic questions, const char *from,
		   fyai_ask_done_fn done, void *user);
	void (*ask_close)(void *data, void *user);
	/* Open a page that the user consented to. */
	void (*open_browser)(void *data, const char *url);

	/*
	 * In the forked child of a stdio server, before its command runs: give
	 * it @in_fd and @out_fd, the directory @cwd and the environment of a
	 * child, and confine it when @confine. Returns 0, or the exit status.
	 */
	int (*child_prepare)(void *data, int in_fd, int out_fd, const char *cwd,
			     bool confine);

	void (*options)(void *data, struct fyai_mcp_options *options);
	/* The settings of a connection: the diagnostics, loop and builders. */
	struct fyrpc_cfg (*rpc_cfg)(void *data);
	/* Keep @record in the log of the session. */
	void (*log)(void *data, fy_generic record);
	/* The tools of the servers changed; apply() sends them to the model. */
	void (*tools_published)(void *data);
	int (*tools_apply)(void *data);
	/* Remove the record @name. Returns 0, -1, or -2 without the lock. */
	int (*record_delete)(void *data, const char *name);
	/* The live lines of the servers: the builder, then the rows. */
	struct fy_generic_builder *(*rows_begin)(void *data);
	void (*rows_show)(void *data, fy_generic rows);
	/* A source holds the scope of the exchange while it lives. */
	void (*hold)(void *data, bool hold);
	/* The parts of an image item of a result, or fy_invalid. */
	fy_generic (*image)(void *data, struct fy_generic_builder *gb,
			    fy_generic item);
	/* Add the entries of @skills that can be offered to @list. */
	fy_generic (*skills_collect)(void *data, struct fy_generic_builder *gb,
				     const char *server, fy_generic list,
				     fy_generic skills);

	/* The value of the variable @name, or NULL; it stays with the host. */
	const char *(*env)(void *data, const char *name);
	/* The path of the program that runs a line source, as readlink(2). */
	ssize_t (*executable)(void *data, char *buf, size_t size);

	/* The events of the servers. */
	const struct fyai_mcp_feed_ops *feed;
};

/* The host of fyai; its data is the context. */
extern const struct fyai_mcp_feed_ops fyai_mcp_feed_fyai
	FY_EXPORT;
extern const struct fyai_mcp_host fyai_mcp_host_fyai
	FY_EXPORT;

/* @host and @data must outlive the client. */
void fyai_mcp_set_host(struct fyai_mcp *mcp, const struct fyai_mcp_host *host,
		       void *data)
	FY_EXPORT;

#endif
