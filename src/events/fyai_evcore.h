/*
 * fyai_evcore.h - event source core interface
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_EVCORE_H
#define FYAI_EVCORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

struct fyai_ctx;
struct fyai_diag;
struct fyai_cfg;
struct fyai_event_age;

/* Maximum unacknowledged in-flight events per source. */
#define FYAI_EVCORE_CREDITS	16
/* Ring buffer size for deduplicating recently seen event IDs. */
#define FYAI_EVCORE_SEEN	256
/* Maximum concurrent user-injected events per source. */
#define FYAI_EVCORE_MANUAL	8
#define FYAI_EVCORE_ID_MAX	128
#define FYAI_EVCORE_KIND_MAX	64
/* Ring buffer size of recent events eligible for bound actions. */
#define FYAI_EVCORE_RECORDS	64

struct fyai_evcore;

/* Routing verdict for an event; first matching rule wins, default is WAKE. */
enum fyai_evcore_verdict {
	FYAI_EVCORE_WAKE,
	FYAI_EVCORE_DROP,
	FYAI_EVCORE_DECIDE,	/* delegate to decider named in @rulep */
	FYAI_EVCORE_CONVERSATION, /* route to a conversation branch */
};

/*
 * Transport and session callbacks for an event source (e.g. MCP JSON-RPC
 * notifications, in-process built-in sources, or one-way line sources).
 */
struct fyai_evcore_ops {
	/* Source type label for diagnostics (e.g. "MCP server"). */
	const char *noun;
	/*
	 * Default durability for kinds without an explicit "durable" flag
	 * (commits accepted events to the branch inbox), and whether the
	 * source may resend events after a crash so turns record their IDs.
	 * See doc/event-durability-sdd.md.
	 */
	bool durable;
	bool resends;
	/*
	 * Optional custom event formatter returning a malloc'd string for the
	 * model, or NULL to use the default card format. The core still
	 * appends the non-owner trust warning.
	 */
	char *(*text)(struct fyai_evcore *core, struct fy_generic_builder *gb,
		      const char *kind, const char *id, fy_generic data);
	/* Return the source name for event headers and diagnostics. */
	const char *(*name)(const struct fyai_evcore *core);
	/*
	 * Session, per-event transient builder, persistent arena builder, and
	 * diagnostics handle.
	 */
	struct fyai_ctx *(*session)(struct fyai_evcore *core);
	struct fy_generic_builder *(*transient)(struct fyai_evcore *core);
	struct fy_generic_builder *(*arena)(struct fyai_evcore *core);
	struct fyai_diag *(*diag)(struct fyai_evcore *core);
	/*
	 * Look up the active core for @name within @owner, or return NULL if
	 * gone. Used when delivering deferred acknowledgements.
	 */
	struct fyai_evcore *(*find)(void *owner, const char *name);
	/*
	 * Acknowledge @id and return one credit. @published is true when the
	 * turn holding the event committed; @cursor is the source resume
	 * token and @branch is the target conversation branch (both optional).
	 */
	void (*ack)(struct fyai_evcore *core, struct fy_generic_builder *gb,
		    const char *id, const char *cursor, const char *branch,
		    bool published);
	/* Notify the source that the event in @params failed validation. */
	void (*reject)(struct fyai_evcore *core, struct fy_generic_builder *gb,
		       fy_generic params, fy_generic problems);
	/*
	 * Notify the source that @id was handled without a model turn
	 * (@how is "dropped" or "answered") and return @credits. Omits the
	 * cursor so it cannot advance past in-flight unpublished events.
	 */
	void (*handled)(struct fyai_evcore *core, struct fy_generic_builder *gb,
			const char *id, long long credits, const char *how);
	/* Optional: tell the source that @id is a resend that was dropped. */
	void (*duplicate)(struct fyai_evcore *core,
			  struct fy_generic_builder *gb, const char *id);
	/*
	 * Optional: the source sent an event with no credit left. Return true
	 * when the source will send it again (the event is ignored, not
	 * rejected); false to reject it.
	 */
	bool (*overflow)(struct fyai_evcore *core);
	/* Push updated counters to the live view. */
	void (*publish)(struct fyai_evcore *core);
	/*
	 * Optional callback for events dropped due to max_age expiry. When
	 * NULL, @handled is called with @how="expired" and 1 credit.
	 */
	void (*expired)(struct fyai_evcore *core, struct fy_generic_builder *gb,
			const char *id);
	/* Return configuration for resolving route deciders. */
	struct fyai_cfg *(*cfg)(struct fyai_evcore *core);
	/* Return true if this process can route events to conversations. */
	bool (*has_conv)(struct fyai_evcore *core);
	/*
	 * Route an event to conversation @branch. Returns 0 if accepted, -1
	 * if accepted and lost (source notified), or 1 if declined (core
	 * retains ownership of @text and @ackdata).
	 */
	int (*conv_sink)(struct fyai_evcore *core, const char *id,
			 const char *branch, const char *from, char *text,
			 void (*ack)(void *, bool), void *ackdata,
			 const struct fyai_event_age *age);
	/* Invoke the decider specified by @rule for @record. */
	void (*decide)(struct fyai_evcore *core, struct fy_generic_builder *gb,
		       fy_generic rule, fy_generic record, const char *cursor);
	/* Append action-response instructions for the model to @mf. */
	void (*answer_line)(struct fyai_evcore *core, FILE *mf,
			    const char *kind, const char *id);
};

struct fyai_evrecord {
	char *id;
	char *kind;
	char *data;		/* JSON */
	bool answered;
};

/*
 * Transport-independent state for an event source: registered kinds
 * (name -> definition in the arena builder), last acknowledged cursor,
 * remaining credits, deduplication ring, trust/routing policy, live-view
 * counters, and recent events eligible for bound actions.
 */
/* The cursor of one subscription (one event kind) of a source. */
struct fyai_evcore_cursor {
	struct fyai_evcore_cursor *next;
	char *kind;
	char *cursor;
};

struct fyai_evcore {
	const struct fyai_evcore_ops *ops;
	void *owner;		/* lookup context passed to ops->find */
	bool listed;		/* true once kind definitions are loaded */
	fy_generic kinds;
	bool per_kind;		/* each kind resumes with a cursor of its own */
	char *cursor;		/* of the latest event, any kind */
	struct fyai_evcore_cursor *kcursors;	/* one per kind */
	unsigned int credits;
	unsigned int window;	/* most credits; 0 is FYAI_EVCORE_CREDITS */
	char *seen[FYAI_EVCORE_SEEN];
	unsigned int seen_next;
	/*
	 * IDs of user-injected events; suppresses ack and reject callbacks to
	 * the underlying source.
	 */
	char *manual[FYAI_EVCORE_MANUAL];
	unsigned long received;	/* validated and queued */
	unsigned long delivered;	/* published and acknowledged */
	unsigned long rejected;
	unsigned long resent;	/* dropped as duplicate */
	unsigned long dropped;	/* by a route, not counting superseded */
	unsigned long superseded; /* replaced by a newer event of the kind */
	unsigned long paused;	/* times the window filled and paused the source */
	unsigned long expired;	/* dropped after exceeding max_age */
	unsigned long decided;
	char *last;		/* single-line summary of the latest event */
	/*
	 * Trust and routing policy: principal -> "owner"|"known"|"anyone",
	 * default trust when a kind defines no principal, and ordered route
	 * rules [{when: schema, do: ...}].
	 */
	fy_generic principals;
	const char *trust;
	/*
	 * Default trust for principals absent from @principals; NULL maps to
	 * "anyone".
	 */
	const char *unlisted;
	fy_generic route;
	struct fyai_evrecord records[FYAI_EVCORE_RECORDS];
	unsigned int record_next;
	/*
	 * First error from the latest rejection, and sequence counter for
	 * generated user-injected event IDs.
	 */
	char problem[192];
	unsigned long injected;
};

void fyai_evcore_init(struct fyai_evcore *core,
		      const struct fyai_evcore_ops *ops, void *owner);
/* Free resources owned by @core before tearing down the source. */
void fyai_evcore_release(struct fyai_evcore *core);

/* Validate a kind name or event ID: non-empty, <= @max, alnum or in @extra. */
bool fyai_evcore_word_valid(const char *s, size_t max, const char *extra);
/* Resolve RFC 6901 JSON Pointer @ptr in @doc; return fy_invalid if absent. */
fy_generic fyai_evcore_pointer(fy_generic doc, const char *ptr);

bool fyai_evcore_seen(const struct fyai_evcore *core, const char *id);
void fyai_evcore_remember(struct fyai_evcore *core, const char *id);
/*
 * Return true if @id is a user-injected event; remove it from the manual
 * table when @forget is true.
 */
bool fyai_evcore_manual(struct fyai_evcore *core, const char *id,
			bool forget);
/*
 * Track @id as user-injected. Returns 0 on success, -1 if no slot is
 * available, or -2 on allocation failure.
 */
int fyai_evcore_manual_add(struct fyai_evcore *core, const char *id);

/* Validate and load trust and routing rules from @config. Returns 0 or -1. */
int fyai_evcore_policy(struct fyai_evcore *core, fy_generic config);

/* Validate, route, and enqueue an incoming event from @params. */
void fyai_evcore_receive(struct fyai_evcore *core,
			 struct fy_generic_builder *gb, fy_generic params);
/*
 * Inject a synthetic event of @kind with @data through the normal schema,
 * principal, and routing pipeline without notifying the source on ack or
 * reject. Uses a generated "manual-N-TIME" ID when @id is NULL and resets
 * local credits. Returns 0 with the interned ID in *@idp, or -1 with an
 * error message in @why (up to @size bytes).
 */
int fyai_evcore_inject(struct fyai_evcore *core, struct fy_generic_builder *gb,
		       const char *kind, const char *id, fy_generic data,
		       const char **idp, char *why, size_t size);
/* Mark recorded event @id in @core as answered by a bound action. */
void fyai_evcore_answered(struct fyai_evcore *core, const char *id);
/* Format and enqueue routed @record for the model with optional @decision. */
void fyai_evcore_deliver(struct fyai_evcore *core,
			 struct fy_generic_builder *gb, fy_generic record,
			 const char *cursor, const char *decision);
/*
 * The key under which the branch stores the cursor of @kind: "SOURCE\x1fKIND"
 * when each kind has a subscription of its own (per_kind), "SOURCE" otherwise.
 * It does not depend on the number of kinds, which can change.
 */
const char *fyai_evcore_cursor_key(const struct fyai_evcore *core,
				   const char *kind, char *buf, size_t size);
/* The cursor to subscribe to @kind with: the acknowledged one, or stored. */
const char *fyai_evcore_cursor_get(struct fyai_evcore *core, const char *kind);
/* Remember @cursor as the acknowledged cursor of @kind. */
int fyai_evcore_cursor_set(struct fyai_evcore *core, const char *kind,
			   const char *cursor);

/* The most credits that @core holds: its window, or FYAI_EVCORE_CREDITS. */
unsigned int fyai_evcore_window(const struct fyai_evcore *core);

/* Return one credit to @core, capped at its window. */
void fyai_evcore_credit(struct fyai_evcore *core);
/*
 * Notify the source that @id completed without a model turn (@how is
 * "dropped" or "answered") and return one credit. No-op for manual events.
 */
void fyai_evcore_tell_handled(struct fyai_evcore *core,
			      struct fy_generic_builder *gb, const char *id,
			      const char *how);
/*
 * Expiry callback for a queued or conversation event that exceeded
 * max_age. Notifies the source, returns its credit, and frees @data.
 */
void fyai_evcore_ack_expired(void *data);
/* Likewise for an event that a newer event of its kind replaced. */
void fyai_evcore_ack_superseded(void *data);

#endif /* FYAI_EVCORE_H */
