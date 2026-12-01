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

/* Events a source may send that fyai has not acknowledged yet. */
#define FYAI_EVCORE_CREDITS	16
/* Ids of the last events, to drop a resend of one fyai already has. */
#define FYAI_EVCORE_SEEN	256
/* How many events that a user made may wait at once. */
#define FYAI_EVCORE_MANUAL	8
#define FYAI_EVCORE_ID_MAX	128
#define FYAI_EVCORE_KIND_MAX	64
/* The last events of a source that a bound action can answer. */
#define FYAI_EVCORE_RECORDS	64

struct fyai_evcore;

/* The first rule that matches the record decides; none wakes. */
enum fyai_evcore_verdict {
	FYAI_EVCORE_WAKE,
	FYAI_EVCORE_DROP,
	FYAI_EVCORE_DECIDE,	/* the rule in @rulep names a decider */
	FYAI_EVCORE_CONVERSATION, /* wake into the branch of the conversation */
};

/*
 * What a source supplies to the core: how it talks to its source, and how
 * it reaches the session. An MCP server sends JSON-RPC notifications; a
 * source of fyai itself acknowledges in the process; a source of lines
 * sends nothing back.
 */
struct fyai_evcore_ops {
	/* What the source is called in a warning: "MCP server", for one. */
	const char *noun;
	/*
	 * Whether the events of the source are durable unless their kind says
	 * otherwise: committed to the inbox of the branch when they are
	 * accepted, because nobody can send them again. And whether the source
	 * sends an event again after a loss, so that a stored turn must keep
	 * its id (doc/event-durability-sdd.md).
	 */
	bool durable;
	bool resends;
	/* The text of an event for the model in place of the card of the
	 * core (malloc'd), or NULL for the card. The note that the sender is
	 * not the owner stays with the core. */
	char *(*text)(struct fyai_evcore *core, struct fy_generic_builder *gb,
		      const char *kind, const char *id, fy_generic data);
	/* The name of the source, for the header of an event and the log. */
	const char *(*name)(const struct fyai_evcore *core);
	/* The session, a builder for the values of one event, the one that
	 * outlives them, and where the problems go. */
	struct fyai_ctx *(*session)(struct fyai_evcore *core);
	struct fy_generic_builder *(*transient)(struct fyai_evcore *core);
	struct fy_generic_builder *(*arena)(struct fyai_evcore *core);
	struct fyai_diag *(*diag)(struct fyai_evcore *core);
	/* The core of @name in @owner, or NULL when it is gone or cannot be
	 * told anything: an acknowledgement finds its source this way. */
	struct fyai_evcore *(*find)(void *owner, const char *name);
	/* The source acknowledges @id: the credit returns, and with
	 * @published the event is done, @cursor is where the source goes on
	 * and @branch the conversation that took it (either may be NULL). */
	void (*ack)(struct fyai_evcore *core, struct fy_generic_builder *gb,
		    const char *id, const char *cursor, const char *branch,
		    bool published);
	/* The source is told that the event of @params is not taken. */
	void (*reject)(struct fyai_evcore *core, struct fy_generic_builder *gb,
		       fy_generic params, fy_generic problems);
	/* @id was handled without the model, @how is "dropped" or "answered":
	 * acknowledged with @credits and no cursor, which must not pass an
	 * event that is still on its way to a publish. */
	void (*handled)(struct fyai_evcore *core, struct fy_generic_builder *gb,
			const char *id, long long credits, const char *how);
	/* The live view shows new counts. */
	void (*publish)(struct fyai_evcore *core);
	/* The settings, to check the deciders of a route. */
	struct fyai_cfg *(*cfg)(struct fyai_evcore *core);
	/* Whether this process hands conversations to a sink. */
	bool (*has_conv)(struct fyai_evcore *core);
	/* A session hands the event to a conversation: 0 taken, -1 taken and
	 * lost (the source is told), 1 declined: then the text and the ack
	 * stay with the core. */
	int (*conv_sink)(struct fyai_evcore *core, const char *id,
			 const char *branch, const char *from, char *text,
			 void (*ack)(void *, bool), void *ackdata);
	/* The route of @rule names a decider for @record. */
	void (*decide)(struct fyai_evcore *core, struct fy_generic_builder *gb,
		       fy_generic rule, fy_generic record, const char *cursor);
	/* How to answer the event, in the text for the model. */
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
 * The state of an event source, whatever carries its events. The kinds
 * (name -> kind, in the arena builder), the cursor that fyai acknowledged
 * last and the credits that the source may still use; the ring of ids
 * that were seen; the trust and the route of the configuration; counters
 * for the live view; the last events that a bound action can answer.
 */
struct fyai_evcore {
	const struct fyai_evcore_ops *ops;
	void *owner;		/* what ops->find searches */
	bool listed;		/* the kinds are known */
	fy_generic kinds;
	char *cursor;
	unsigned int credits;
	char *seen[FYAI_EVCORE_SEEN];
	unsigned int seen_next;
	/*
	 * Events that a user made: the source never sent them, so it hears
	 * of neither their acknowledgement nor their rejection.
	 */
	char *manual[FYAI_EVCORE_MANUAL];
	unsigned long received;	/* checked and queued */
	unsigned long delivered;	/* published and acknowledged */
	unsigned long rejected;
	unsigned long resent;	/* dropped as a resend */
	unsigned long dropped;
	unsigned long decided;
	char *last;		/* the last event, one line */
	/* principal -> owner|known|anyone, the trust of an event whose kind
	 * names no principal, and the rules, [{when: schema, do: ...}]. */
	fy_generic principals;
	const char *trust;
	/* The trust of a principal that principals does not list; NULL is
	 * anyone. */
	const char *unlisted;
	fy_generic route;
	struct fyai_evrecord records[FYAI_EVCORE_RECORDS];
	unsigned int record_next;
	/* The first problem of the last rejection, and the events made by hand
	 * so far (fyai_evcore_inject), for the id of the next. */
	char problem[192];
	unsigned long injected;
};

void fyai_evcore_init(struct fyai_evcore *core,
		      const struct fyai_evcore_ops *ops, void *owner);
/* Release what the core holds, before its source goes. */
void fyai_evcore_release(struct fyai_evcore *core);

/* A name of a kind or the id of an event: short, and safe to quote. */
bool fyai_evcore_word_valid(const char *s, size_t max, const char *extra);
/* The value at the JSON Pointer @ptr in @doc, or fy_invalid (RFC 6901). */
fy_generic fyai_evcore_pointer(fy_generic doc, const char *ptr);

bool fyai_evcore_seen(const struct fyai_evcore *core, const char *id);
void fyai_evcore_remember(struct fyai_evcore *core, const char *id);
/* Whether @id is of an event that a user made; with @forget it is done. */
bool fyai_evcore_manual(struct fyai_evcore *core, const char *id,
			bool forget);
/* Take @id as an event that a user made; -1 when no slot is free, -2 for
 * no memory. */
int fyai_evcore_manual_add(struct fyai_evcore *core, const char *id);

/* Keep the trust and the route of @config; check each rule now. */
int fyai_evcore_policy(struct fyai_evcore *core, fy_generic config);

/* The event of @params: check it, then queue it for the model. */
void fyai_evcore_receive(struct fyai_evcore *core,
			 struct fy_generic_builder *gb, fy_generic params);
/*
 * Make an event of @kind with @data by hand, as if the source had sent it
 * (`/event`): it passes the schema, the principals and the route like any
 * event, and the source hears neither its acknowledgement nor its rejection.
 * @id is `manual-N-TIME` when NULL. The credit is local. Return 0 with the id
 * in @idp, or -1 with the reason in @why of @size bytes.
 */
int fyai_evcore_inject(struct fyai_evcore *core, struct fy_generic_builder *gb,
		       const char *kind, const char *id, fy_generic data,
		       const char **idp, char *why, size_t size);
/* The event @id of @core was answered by a bound action. */
void fyai_evcore_answered(struct fyai_evcore *core, const char *id);
/* The decision of a route came: its text for the model. */
void fyai_evcore_deliver(struct fyai_evcore *core,
			 struct fy_generic_builder *gb, fy_generic record,
			 const char *cursor, const char *decision);
/* A credit returns, as far as the source may send. */
void fyai_evcore_credit(struct fyai_evcore *core);
/*
 * The event @id was handled without the model, @how is "dropped" or
 * "answered": the source is told, and it gets the credit back, unless a
 * user made the event.
 */
void fyai_evcore_tell_handled(struct fyai_evcore *core,
			      struct fy_generic_builder *gb, const char *id,
			      const char *how);

#endif /* FYAI_EVCORE_H */
