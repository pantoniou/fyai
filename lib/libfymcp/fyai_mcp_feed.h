/*
 * fyai_mcp_feed.h - the events of one MCP server, as the host keeps them
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_MCP_FEED_H
#define FYAI_MCP_FEED_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>
#include <libfyaml/libfyaml-util.h>

struct fyai_mcp;
struct fyai_mcp_ctx;

/*
 * The client speaks the protocol of the events: streams, polls, channels and
 * outcomes. The host takes each event, keeps what was seen and the cursors,
 * routes it and gives it to the model. A feed holds that for one server.
 */
struct fyai_mcp_feed;

/* The counters of a feed, for the lists and the live view. */
struct fyai_mcp_feed_stats {
	unsigned int credits;
	unsigned long received;
	unsigned long delivered;
	unsigned long rejected;
	unsigned long resent;
	unsigned long dropped;
	unsigned long superseded;
	unsigned long paused;
	unsigned long expired;
	unsigned long decided;
	unsigned int deciding;	/* events that wait for a decision */
	const char *last;	/* the latest event in one line, or NULL */
};

/* One event that a bound action can answer. */
struct fyai_mcp_record {
	const char *id;
	const char *kind;
	const char *data;	/* JSON */
	bool answered;
};

struct fyai_mcp_feed_ops {
	/* The feed of @server, a server of @mc; NULL without memory. */
	struct fyai_mcp_feed *(*create)(void *data, struct fyai_mcp *mc,
					struct fyai_mcp_ctx *server);
	void (*destroy)(struct fyai_mcp_feed *feed);
	/*
	 * Forget the events that wait for a decision; the server sends them
	 * again. release() forgets also the cursors and what was seen.
	 */
	void (*drop_waiting)(struct fyai_mcp_feed *feed);
	void (*release)(struct fyai_mcp_feed *feed);

	/* The trust and the routes of the server entry. Returns 0 or -1. */
	int (*policy)(struct fyai_mcp_feed *feed, fy_generic config);
	void (*distrust)(struct fyai_mcp_feed *feed);
	/* The most events in flight; less than 2 gives the default. */
	void (*set_window)(struct fyai_mcp_feed *feed, long long window);
	unsigned int (*window)(struct fyai_mcp_feed *feed);
	unsigned int (*credits)(struct fyai_mcp_feed *feed);
	void (*refill)(struct fyai_mcp_feed *feed);
	/* The window filled and the streams stopped. */
	void (*paused)(struct fyai_mcp_feed *feed);

	/* Each kind resumes with a cursor of its own. */
	void (*set_per_kind)(struct fyai_mcp_feed *feed, bool per_kind);
	/* The kinds (name -> kind); @listed when the list is complete. */
	void (*set_kinds)(struct fyai_mcp_feed *feed, fy_generic kinds,
			  bool listed);
	fy_generic (*kinds)(struct fyai_mcp_feed *feed);
	bool (*listed)(struct fyai_mcp_feed *feed);

	void (*receive)(struct fyai_mcp_feed *feed,
			struct fy_generic_builder *gb, fy_generic params);
	/*
	 * Put an event that the user made through the same way. Without @id
	 * one is made. Returns 0 with the id in *@idp, or -1 with a
	 * diagnostic.
	 */
	int (*inject)(struct fyai_mcp_feed *feed, struct fy_generic_builder *gb,
		      const char *kind, const char *id, fy_generic data,
		      const char **idp);

	/* The stored cursor of the server @name, of an earlier session. */
	void (*load_cursor)(struct fyai_mcp_feed *feed, const char *name);
	const char *(*cursor)(struct fyai_mcp_feed *feed);
	const char *(*kind_cursor)(struct fyai_mcp_feed *feed,
				   const char *kind);
	/* Take the cursors, what was seen and the counters of @old. */
	void (*inherit)(struct fyai_mcp_feed *feed, struct fyai_mcp_feed *old);

	void (*stats)(struct fyai_mcp_feed *feed,
		      struct fyai_mcp_feed_stats *stats);
	/* The events that are kept for actions, from 0; false past the end. */
	bool (*record)(struct fyai_mcp_feed *feed, unsigned int i,
		       struct fyai_mcp_record *record);
	void (*answered)(struct fyai_mcp_feed *feed, const char *id);
};

/* What the host asks of the client, in fyai_mcp_events.c. */
const char *fyai_mcp_server_name(const struct fyai_mcp_ctx *server)
	FY_EXPORT;
/* The feed of the server @name that can take an acknowledgement, or NULL. */
struct fyai_mcp_feed *fyai_mcp_server_feed(struct fyai_mcp *mc,
					   const char *name)
	FY_EXPORT;
bool fyai_mcp_server_connected(const struct fyai_mcp_ctx *server)
	FY_EXPORT;
/* Tell what became of the event @id, when the server takes outcomes. */
void fyai_mcp_server_outcome(struct fyai_mcp_ctx *server,
			     struct fy_generic_builder *gb, const char *id,
			     const char *outcome, const char *cursor,
			     const char *branch, const char *reason)
	FY_EXPORT;
void fyai_mcp_server_rejected(struct fyai_mcp_ctx *server,
			      struct fy_generic_builder *gb, const char *id,
			      fy_generic problems)
	FY_EXPORT;
/* A place in the window is free again. */
void fyai_mcp_server_room(struct fyai_mcp_ctx *server)
	FY_EXPORT;
/* No place is left. Returns true when the server sends the event again. */
bool fyai_mcp_server_full(struct fyai_mcp_ctx *server)
	FY_EXPORT;
/* The counters changed. */
void fyai_mcp_server_changed(struct fyai_mcp *mc)
	FY_EXPORT;
/* How to answer the event @id of @kind, for the model. */
void fyai_mcp_server_answer_line(struct fyai_mcp_ctx *server, FILE *mf,
				 const char *kind, const char *id)
	FY_EXPORT;
/* The tool that answers for @kind with @action, allocated, or NULL. */
char *fyai_mcp_server_action_tool(struct fyai_mcp_ctx *server,
				  const char *kind, const char *action)
	FY_EXPORT;

#endif
