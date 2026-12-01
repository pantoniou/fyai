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
 * Durable branch inbox organized into per-writer lanes with monotonic
 * sequence numbers (1, 2, ...). Each branch stores `inbox` (lane -> seq ->
 * entry) and `fence` (lane -> seq). A delivery with seq <= fence has been
 * committed in a turn (which records its fence in turn metadata). Because
 * fence advancement commits atomically with the turn root, every accepted
 * delivery is present in either the inbox or a committed turn for any root
 * snapshot. See doc/event-durability-sdd.md.
 */

/* Return true if durable inbox persistence is active for @ctx. */
bool fyai_inbox_enabled(struct fyai_ctx *ctx);

/* Allocate the next sequence number for @lane, or return 0 if disabled. */
unsigned long long fyai_inbox_seq(struct fyai_ctx *ctx, const char *lane);

/*
 * Build an arena-interned inbox entry for an event. @age specifies kind-level
 * stale/max_age limits in seconds (-1 defers to session config). Returns
 * fy_invalid on allocation failure.
 */
fy_generic fyai_inbox_entry(struct fyai_ctx *ctx, const char *id,
			    const char *kind, const char *principal,
			    const char *trust, fy_generic data,
			    const char *text, const struct fyai_event_age *age);

/* Stage pending inbox additions, fence updates, and cursors for publish. */
void fyai_inbox_stage(struct fyai_ctx *ctx);
/* Complete a publish attempt; @stored indicates whether the root committed. */
void fyai_inbox_done(struct fyai_ctx *ctx, bool stored);
/* Merge staged inbox additions, fence advances, and cursors into @nb. */
void fyai_inbox_apply(struct fyai_ctx *ctx, struct fyai_branch *nb);

/* Publish all dirty inbox entries and cursor notes in a single commit. */
int fyai_inbox_flush(struct fyai_ctx *ctx);
/* Schedule a deferred flush on the next idle loop pass to batch bursts. */
void fyai_inbox_defer(struct fyai_ctx *ctx);

/*
 * Enqueue unfenced inbox entries from @cur not already held by this session.
 * Returns true if at least one entry was queued.
 */
bool fyai_inbox_replay(struct fyai_ctx *ctx, const struct fyai_branch *cur);

/* Replay unfenced entries from the session's last-read branch snapshot. */
bool fyai_inbox_restore(struct fyai_ctx *ctx);

/*
 * Return true if a stored turn in the current branch head already records
 * event @id from resending @source.
 */
bool fyai_inbox_seen(struct fyai_ctx *ctx, const char *source, const char *id);

/*
 * Return a malloc'd copy of the latest persisted or pending cursor for
 * @source on this branch, or NULL if none exists.
 */
char *fyai_inbox_cursor(struct fyai_ctx *ctx, const char *source);

/*
 * Record @cursor for @source after another session published its event, and
 * schedule a deferred flush to persist it on this branch.
 */
void fyai_inbox_note_cursor(struct fyai_ctx *ctx, const char *source,
			    const char *cursor);

/* Return true if the committed fence for @lane is >= @seq. */
bool fyai_inbox_lane_fenced(struct fyai_ctx *ctx, const char *lane,
			    unsigned long long seq);

/*
 * Accept a conversation-routed delivery (@lane, @seq) whose owner committed
 * it to the inbox. Takes ownership of @text. Attaches @ack/@expire/@data to
 * an already-replayed entry if present, replays any earlier unfenced entries
 * in @lane to preserve order, or immediately calls @ack(@data, true) if
 * @seq is already fenced. Returns 0 on success, or -1 on queue failure
 * (with @ack invoked).
 */
int fyai_inbox_conversation(struct fyai_ctx *ctx, char *text, const char *lane,
			    unsigned long long seq, const char *source,
			    const char *id, fyai_event_ack_fn ack,
			    void (*expire)(void *), void *data);

/*
 * Dequeue the oldest live event via fyai_event_take_live_input() and
 * schedule a deferred publish if any expired events need fence advancement.
 */
bool fyai_inbox_take(struct fyai_ctx *ctx, struct fyai_event_input *input);

#endif
