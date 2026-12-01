/*
 * fyai_inbox.h - durable per-branch event inbox
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_INBOX_H
#define FYAI_INBOX_H

#include <stdbool.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

#include "fyai_waitq.h"

struct fyai_ctx;
struct fyai_branch;

/*
 * The deliveries that a session accepts for its branch are written as lanes:
 * a lane is one writer, and numbers its deliveries 1, 2, 3, ... The branch
 * holds `inbox` (lane -> seq -> entry) and `fence` (lane -> seq) in its
 * store. A delivery whose seq is at most the fence of its lane is in a turn;
 * a turn records the fence that it passes in its metadata. The fence moves
 * in the root that publishes the turn, so a delivery is in the inbox or in a
 * turn, whichever root is read (doc/event-durability-sdd.md).
 */

/* Whether this session stores deliveries: a durable session with an arena. */
bool fyai_inbox_enabled(struct fyai_ctx *ctx);

/* The seq of the next delivery of @lane, or 0 when the session stores none. */
unsigned long long fyai_inbox_seq(struct fyai_ctx *ctx, const char *lane);

/* The entry that the inbox stores for an event, an arena value. */
fy_generic fyai_inbox_entry(struct fyai_ctx *ctx, const char *id,
			    const char *kind, const char *principal,
			    const char *trust, fy_generic data,
			    const char *text);

/* The publish of the branch carries the deliveries that wait. */
void fyai_inbox_stage(struct fyai_ctx *ctx);
/* The publish ended: @stored says whether a root holds what it carried. */
void fyai_inbox_done(struct fyai_ctx *ctx, bool stored);
/* Apply the staged deliveries to the inbox and the fence of @nb. */
void fyai_inbox_apply(struct fyai_ctx *ctx, struct fyai_branch *nb);

/* Commit the deliveries that wait: one publish for all of them. */
int fyai_inbox_flush(struct fyai_ctx *ctx);
/* Commit them when the loop is next idle, so a burst is one commit. */
void fyai_inbox_defer(struct fyai_ctx *ctx);

/*
 * Queue the deliveries of the entry @cur that no turn holds and that this
 * session does not hold yet. True when it queued any.
 */
bool fyai_inbox_replay(struct fyai_ctx *ctx, const struct fyai_branch *cur);

/* The same for the entry that this session last read: at the start. */
bool fyai_inbox_restore(struct fyai_ctx *ctx);

/*
 * Whether a stored turn of the head holds the event @id of @source, which
 * the source may send again.
 */
bool fyai_inbox_seen(struct fyai_ctx *ctx, const char *source, const char *id);

/*
 * The cursor that this branch holds for @source, in malloc'd memory, or
 * NULL. It is stored by the root that stores the turn that holds the newest
 * event of the source, so a published turn never lacks its cursor.
 */
char *fyai_inbox_cursor(struct fyai_ctx *ctx, const char *source);

/*
 * The event of @source with @cursor went to another session, which published
 * it: the next publish of this branch stores the cursor (a flush is queued).
 */
void fyai_inbox_note_cursor(struct fyai_ctx *ctx, const char *source,
			    const char *cursor);

/* Whether the fence of @lane in the entry of this session is past @seq. */
bool fyai_inbox_lane_fenced(struct fyai_ctx *ctx, const char *lane,
			    unsigned long long seq);

/*
 * The event @id of @source reached this session as a message while its
 * owner committed it to the inbox in @lane with @seq: queue @text (which
 * this takes), or join the copy that the inbox replay queued, so that one
 * turn holds it and @ack(@data, published) follows the publish that passes
 * its fence. A delivery that the fence passed already is published at once.
 * Returns 0, or -1 when @text could not be queued (@ack was called).
 */
int fyai_inbox_conversation(struct fyai_ctx *ctx, char *text, const char *lane,
			    unsigned long long seq, const char *source,
			    const char *id, fyai_event_ack_fn ack, void *data);

#endif
