/*
 * fyai_inbox.c - durable per-branch event inbox
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_TOOLS

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fyai_app.h"
#include "fyai_branch.h"
#include "fyai_event.h"
#include "fyai_inbox.h"
#include "fyai_storage.h"
#include "fyai_waitq.h"

/* Maximum history nodes walked when scanning turn metadata. */
#define INBOX_WALK_MAX	4096

bool fyai_inbox_enabled(struct fyai_ctx *ctx)
{
	return ctx && ctx->cfg->durable && ctx->arena->durable_gb &&
	       ctx->arena->durable_allocator && !ctx->cfg->transient &&
	       !ctx->cfg->root_pinned;
}

/* Decode the branch snapshot last read or written by @ctx into @cur. */
static bool inbox_current(struct fyai_ctx *ctx, struct fyai_branch *cur)
{
	return fyai_branch_decode(ctx->bstate->prev, cur);
}

/* Default staleness threshold in seconds before annotating event age. */
#define INBOX_STALE_DEFAULT	60

/*
 * Resolve effective stale/max_age limits (seconds; 0 disables) from @entry,
 * falling back to config keys events.stale and events.max_age.
 */
static void inbox_limits(struct fyai_ctx *ctx, fy_generic entry,
			 long long *stalep, long long *maxp)
{
	fy_generic events = fy_get(ctx->cfg->config_doc, "events", fy_invalid);
	fy_generic v;
	long long stale = fy_get(events, "stale", (long long)INBOX_STALE_DEFAULT);
	long long max = fy_get(events, "max_age", 0LL);

	v = fy_get(entry, "stale", fy_invalid);
	if (fy_is_int(v))
		stale = fy_cast(v, 0LL);
	v = fy_get(entry, "max_age", fy_invalid);
	if (fy_is_int(v))
		max = fy_cast(v, 0LL);
	*stalep = stale;
	*maxp = max;
}

/* Populate receipt timestamp and age limits on @d from inbox @entry. */
static void inbox_aged(struct fyai_ctx *ctx, struct fyai_event_delivery *d,
		       fy_generic entry)
{
	fy_generic r = fy_get(entry, "received", fy_invalid);

	d->received = fy_is_int(r) ? fy_cast(r, 0LL) : 0;
	inbox_limits(ctx, entry, &d->stale, &d->max_age);
}

struct inbox_pair {
	unsigned long long seq;
	fy_generic entry;
};

static int inbox_pair_cmp(const void *a, const void *b)
{
	const struct inbox_pair *x = a, *y = b;

	return x->seq < y->seq ? -1 : x->seq > y->seq;
}

/*
 * Enqueue entries in @lane (seq -> entry) with seq > @fence (and seq < @below
 * when @below is non-zero) in ascending sequence order, skipping entries
 * already held in ctx->waitq. Returns true if any entry was queued.
 */
static bool inbox_replay_lane(struct fyai_ctx *ctx, const char *name,
			      fy_generic lane, long long fence,
			      unsigned long long below)
{
	struct fyai_event_delivery d = { .lane = name, .committed = true };
	struct inbox_pair *pairs;
	fy_generic key, entry, text, gsrc, gid;
	size_t n = 0, i, count;
	bool any = false;
	char *copy;

	if (!fy_is_mapping(lane) || fy_empty(lane))
		return false;
	count = fy_len(lane);
	pairs = calloc(count, sizeof(*pairs));
	if (!pairs)
		return false;
	fy_foreach_key_value(key, entry, lane) {
		if (!fy_is_string(key) || n >= count)
			continue;
		pairs[n].seq = strtoull(fy_castp(&key, ""), NULL, 10);
		pairs[n].entry = entry;
		n++;
	}
	qsort(pairs, n, sizeof(*pairs), inbox_pair_cmp);
	for (i = 0; i < n; i++) {
		if ((long long)pairs[i].seq <= fence ||
		    (below && pairs[i].seq >= below) ||
		    fyai_waitq_lane_holds(ctx->waitq, name, pairs[i].seq))
			continue;
		text = fy_get(pairs[i].entry, "text", fy_invalid);
		if (!fy_is_string(text))
			continue;
		copy = strdup(fy_castp(&text, ""));
		if (!copy)
			break;
		d.seq = pairs[i].seq;
		d.entry = pairs[i].entry;
		/* Preserve source/id for conversation turn metadata. */
		gsrc = fy_get(pairs[i].entry, "source", fy_invalid);
		gid = fy_get(pairs[i].entry, "id", fy_invalid);
		d.seen_source = fy_is_string(gsrc) ? fy_castp(&gsrc, "") : NULL;
		d.seen_id = fy_is_string(gid) ? fy_castp(&gid, "") : NULL;
		inbox_aged(ctx, &d, pairs[i].entry);
		if (!fyai_event_inject_delivered(ctx->waitq, copy, NULL, NULL, &d))
			any = true;
	}
	free(pairs);
	return any;
}

bool fyai_inbox_replay(struct fyai_ctx *ctx, const struct fyai_branch *cur)
{
	fy_generic name, lane;
	bool any = false;

	if (!fyai_inbox_enabled(ctx) || !fy_is_mapping(cur->inbox))
		return false;
	fy_foreach_key_value(name, lane, cur->inbox) {
		if (!fy_is_string(name))
			continue;
		if (inbox_replay_lane(ctx, fy_castp(&name, ""), lane,
				      fy_get(cur->fence, name, 0LL), 0))
			any = true;
	}
	return any;
}

bool fyai_inbox_restore(struct fyai_ctx *ctx)
{
	struct fyai_branch cur;

	return inbox_current(ctx, &cur) && fyai_inbox_replay(ctx, &cur);
}

/*
 * Initialize @lane on first use: replay pending stored entries ahead of new
 * deliveries and set next_seq past the highest stored or fenced sequence to
 * prevent sequence collisions.
 */
static void inbox_lane_boot(struct fyai_ctx *ctx, struct fyai_lane *lane)
{
	struct fyai_branch cur;
	fy_generic stored, key, entry;
	long long fence = 0, top;

	lane->booted = true;
	if (!inbox_current(ctx, &cur))
		return;
	fence = fy_get(cur.fence, lane->name, 0LL);
	top = fence;
	stored = fy_is_mapping(cur.inbox) ?
		 fy_get(cur.inbox, lane->name, fy_invalid) : fy_invalid;
	if (fy_is_mapping(stored)) {
		fy_foreach_key_value(key, entry, stored) {
			long long seq;

			(void)entry;
			if (!fy_is_string(key))
				continue;
			seq = (long long)strtoull(fy_castp(&key, ""), NULL, 10);
			if (seq > top)
				top = seq;
		}
		(void)inbox_replay_lane(ctx, lane->name, stored, fence, 0);
	}
	lane->next_seq = (unsigned long long)top + 1;
}

unsigned long long fyai_inbox_seq(struct fyai_ctx *ctx, const char *name)
{
	struct fyai_lane *lane;

	if (!fyai_inbox_enabled(ctx))
		return 0;
	lane = fyai_waitq_lane(ctx->waitq, name);
	if (!lane)
		return 0;
	if (!lane->booted)
		inbox_lane_boot(ctx, lane);
	return lane->next_seq++;
}

fy_generic fyai_inbox_entry(struct fyai_ctx *ctx, const char *id,
			    const char *kind, const char *principal,
			    const char *trust, fy_generic data,
			    const char *text, const struct fyai_event_age *age)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic e;

	if (!gb)
		return fy_invalid;
	e = fy_mapping(gb, "id", id);
	e = fy_assoc(gb, e, "kind", kind);
	e = fy_assoc(gb, e, "principal", principal ? fy_value(gb, principal) :
					fy_null);
	e = fy_assoc(gb, e, "trust", trust ? trust : "anyone");
	e = fy_assoc(gb, e, "received", (long long)time(NULL));
	/* Persist explicit kind-level age overrides; omit defaults (-1). */
	if (age && age->stale >= 0)
		e = fy_assoc(gb, e, "stale", age->stale);
	if (age && age->max_age >= 0)
		e = fy_assoc(gb, e, "max_age", age->max_age);
	e = fy_assoc(gb, e, "data", data);
	e = fy_assoc(gb, e, "text", text);
	if (fy_is_invalid(e))
		return fy_invalid;
	return fy_gb_internalize(ctx->arena->gb, e);
}

/*
 * Walk new turn nodes from ctx->turn->last_message back to prev.head and
 * return a mapping (lane -> max seq) of fence values recorded in turn
 * metadata.
 */
static fy_generic inbox_held(struct fyai_ctx *ctx, struct fy_generic_builder *gb)
{
	fy_generic held = fy_map_empty, node = ctx->turn->last_message;
	fy_generic fence, k, v;
	struct fyai_branch prev;
	unsigned int n;

	(void)fyai_branch_decode(ctx->bstate->prev, &prev);
	for (n = 0; n < INBOX_WALK_MAX && fy_is_mapping(node) &&
	     node.v != prev.head.v; n++) {
		fence = fy_get(fy_get(node, "metadata", fy_invalid), "fence",
			       fy_invalid);
		if (fy_is_mapping(fence))
			fy_foreach_key_value(k, v, fence) {
				if (!fy_is_string(k) ||
				    fy_get(held, k, 0LL) >= fy_cast(v, 0LL))
					continue;
				held = fy_assoc(gb, held, k, fy_cast(v, 0LL));
			}
		node = fy_get(node, "previous", fy_invalid);
	}
	return held;
}

void fyai_inbox_stage(struct fyai_ctx *ctx)
{
	struct fy_generic_builder *gb;
	struct fyai_cursor_note *note;
	fy_generic adds = fy_seq_empty, fence = fy_map_empty;
	fy_generic cursors = fy_map_empty, held;

	ctx->bstate->inbox_add = fy_invalid;
	ctx->bstate->fence_adv = fy_invalid;
	ctx->bstate->cursor_adv = fy_invalid;
	if (!fyai_inbox_enabled(ctx) ||
	    (!fyai_waitq_inbox_dirty(ctx->waitq) &&
	     !fyai_waitq_inbox_taken(ctx->waitq)))
		return;
	gb = fyai_ctx_transient_gb(ctx);
	if (!gb)
		return;
	held = inbox_held(ctx, gb);
	(void)fyai_waitq_inbox_collect(ctx->waitq, gb, held, &adds, &fence,
				       &cursors);
	/* Include cursors noted from events published on other branches. */
	for (note = ctx->waitq->cursor_notes; note; note = note->next)
		cursors = fy_assoc(gb, cursors, note->source,
				   (const char *)note->cursor);
	if (!fy_empty(adds))
		ctx->bstate->inbox_add = fy_gb_internalize(ctx->arena->gb, adds);
	if (!fy_empty(fence))
		ctx->bstate->fence_adv = fy_gb_internalize(ctx->arena->gb, fence);
	if (!fy_empty(cursors))
		ctx->bstate->cursor_adv = fy_gb_internalize(ctx->arena->gb,
							    cursors);
}

void fyai_inbox_done(struct fyai_ctx *ctx, bool stored)
{
	fyai_waitq_inbox_done(ctx->waitq, stored);
	ctx->bstate->inbox_add = fy_invalid;
	ctx->bstate->fence_adv = fy_invalid;
	ctx->bstate->cursor_adv = fy_invalid;
}

void fyai_inbox_apply(struct fyai_ctx *ctx, struct fyai_branch *nb)
{
	struct fy_generic_builder *gb = ctx->arena->gb;
	fy_generic adds = ctx->bstate->inbox_add, adv = ctx->bstate->fence_adv;
	fy_generic inbox, fence, add, lane, lkey, seqv, key, entry, name;
	fy_generic old, cursors, orig;
	long long seq, top;
	char skey[32];

	inbox = fy_is_mapping(nb->store) ?
		fy_get(nb->store, "inbox", fy_invalid) : fy_invalid;
	fence = fy_is_mapping(nb->store) ?
		fy_get(nb->store, "fence", fy_invalid) : fy_invalid;
	if (!fy_is_mapping(inbox))
		inbox = fy_map_empty;
	if (!fy_is_mapping(fence))
		fence = fy_map_empty;

	if (fy_is_sequence(adds))
		fy_foreach(add, adds) {
			name = fy_get(add, "lane", fy_invalid);
			seq = fy_get(add, "seq", 0LL);
			entry = fy_get(add, "entry", fy_invalid);
			if (!fy_is_string(name) || seq <= 0 || fy_is_invalid(entry))
				continue;
			snprintf(skey, sizeof(skey), "%lld", seq);
			lane = fy_get(inbox, name, fy_map_empty);
			if (!fy_is_mapping(lane))
				lane = fy_map_empty;
			lane = fy_assoc(gb, lane, skey, entry);
			inbox = fy_assoc(gb, inbox, name, lane);
		}
	if (fy_is_mapping(adv))
		fy_foreach_key_value(lkey, seqv, adv) {
			if (!fy_is_string(lkey))
				continue;
			top = fy_get(fence, lkey, 0LL);
			seq = fy_cast(seqv, 0LL);
			if (seq > top)
				fence = fy_assoc(gb, fence, lkey, seq);
			else
				seq = top;
			/* Prune entries with seq <= fence (committed in turns). */
			lane = fy_get(inbox, lkey, fy_invalid);
			if (!fy_is_mapping(lane))
				continue;
			old = lane;
			fy_foreach(key, old) {
				if (!fy_is_string(key) ||
				    (long long)strtoull(fy_castp(&key, ""), NULL,
							10) > seq)
					continue;
				lane = fy_disassoc(gb, lane, key);
			}
			inbox = fy_empty(lane) ? fy_disassoc(gb, inbox, lkey) :
				fy_assoc(gb, inbox, lkey, lane);
		}
	/*
	 * Sweep all lanes for entries at or below their fence, pruning copies
	 * concurrently written by another session while this session committed
	 * the delivery via direct message.
	 */
	orig = inbox;
	fy_foreach_key_value(lkey, lane, orig) {
		if (!fy_is_string(lkey) || !fy_is_mapping(lane))
			continue;
		seq = fy_get(fence, lkey, 0LL);
		old = lane;
		fy_foreach(key, old) {
			if (!fy_is_string(key) ||
			    (long long)strtoull(fy_castp(&key, ""), NULL,
						10) > seq)
				continue;
			lane = fy_disassoc(gb, lane, key);
		}
		if (lane.v != old.v)
			inbox = fy_empty(lane) ? fy_disassoc(gb, inbox, lkey) :
				fy_assoc(gb, inbox, lkey, lane);
	}
	nb->inbox = fy_empty(inbox) ? fy_invalid : inbox;
	nb->fence = fy_empty(fence) ? fy_invalid : fence;
	/* Merge updated source cursors atomically with the published branch. */
	if (fy_is_mapping(ctx->bstate->cursor_adv)) {
		cursors = fy_is_mapping(nb->cursor) ? nb->cursor : fy_map_empty;
		fy_foreach_key_value(lkey, seqv, ctx->bstate->cursor_adv)
			if (fy_is_string(lkey) && fy_is_string(seqv))
				cursors = fy_assoc(gb, cursors, lkey, seqv);
		nb->cursor = cursors;
	}
}

int fyai_inbox_flush(struct fyai_ctx *ctx)
{
	ctx->waitq->inbox_flush = false;
	if (!fyai_inbox_enabled(ctx) || !fyai_waitq_inbox_dirty(ctx->waitq))
		return 0;
	fyai_branch_op_set(ctx, FYAI_BRANCH_OP_AMEND, NULL);
	return fyai_publish_state(ctx);
}

static void inbox_flush_cb(void *data)
{
	struct fyai_ctx *ctx = data;

	(void)fyai_inbox_flush(ctx);
}

void fyai_inbox_defer(struct fyai_ctx *ctx)
{
	if (!fyai_inbox_enabled(ctx) || ctx->waitq->inbox_flush)
		return;
	ctx->waitq->inbox_flush = !fyai_event_defer(fyai_ctx_loop(ctx),
						    inbox_flush_cb, ctx);
}

/* Format composite deduplication key "source\x1fid" into @buf. */
static void inbox_seen_key(char *buf, size_t size, const char *source,
			   const char *id)
{
	snprintf(buf, size, "%s\x1f%s", source, id);
}

/* Populate waitq->stored_seen once from turn metadata along the head chain. */
static void inbox_seen_boot(struct fyai_ctx *ctx)
{
	struct fyai_waitq *q = ctx->waitq;
	fy_generic node = ctx->turn->last_message, seen, source, ids, id;
	unsigned int n;
	char key[512];

	q->stored_seen_booted = true;
	for (n = 0; n < INBOX_WALK_MAX && fy_is_mapping(node) &&
	     q->stored_seen_count < FYAI_WAITQ_SEEN; n++) {
		seen = fy_get(fy_get(node, "metadata", fy_invalid), "seen",
			      fy_invalid);
		if (fy_is_mapping(seen))
			fy_foreach_key_value(source, ids, seen) {
				if (!fy_is_string(source) || !fy_is_sequence(ids))
					continue;
				fy_foreach(id, ids) {
					if (!fy_is_string(id) ||
					    q->stored_seen_count >=
					    FYAI_WAITQ_SEEN)
						continue;
					inbox_seen_key(key, sizeof(key),
						       fy_castp(&source, ""),
						       fy_castp(&id, ""));
					q->stored_seen[q->stored_seen_count] =
						strdup(key);
					if (q->stored_seen[q->stored_seen_count])
						q->stored_seen_count++;
				}
			}
		node = fy_get(node, "previous", fy_invalid);
	}
}

bool fyai_inbox_seen(struct fyai_ctx *ctx, const char *source, const char *id)
{
	struct fyai_waitq *q = ctx->waitq;
	unsigned int i;
	char key[512];

	if (!fyai_inbox_enabled(ctx))
		return false;
	if (!q->stored_seen_booted)
		inbox_seen_boot(ctx);
	inbox_seen_key(key, sizeof(key), source, id);
	for (i = 0; i < q->stored_seen_count; i++)
		if (!strcmp(q->stored_seen[i], key))
			return true;
	return false;
}

char *fyai_inbox_cursor(struct fyai_ctx *ctx, const char *source)
{
	struct fyai_branch cur;
	struct fyai_cursor_note *note;
	fy_generic c;

	if (!ctx || !fyai_inbox_enabled(ctx))
		return NULL;
	/* Pending cursor notes supersede persisted branch cursors. */
	for (note = ctx->waitq->cursor_notes; note; note = note->next)
		if (!strcmp(note->source, source))
			return strdup(note->cursor);
	if (!inbox_current(ctx, &cur) || !fy_is_mapping(cur.cursor))
		return NULL;
	c = fy_get(cur.cursor, source, fy_invalid);
	return fy_is_string(c) ? strdup(fy_castp(&c, "")) : NULL;
}

void fyai_inbox_note_cursor(struct fyai_ctx *ctx, const char *source,
			    const char *cursor)
{
	struct fyai_cursor_note *note;

	if (!fyai_inbox_enabled(ctx) || !source || !cursor || !*cursor ||
	    strlen(cursor) > 1024)
		return;
	for (note = ctx->waitq->cursor_notes; note; note = note->next)
		if (!strcmp(note->source, source))
			break;
	if (!note) {
		note = calloc(1, sizeof(*note));
		if (!note)
			return;
		note->source = strdup(source);
		if (!note->source) {
			free(note);
			return;
		}
		note->next = ctx->waitq->cursor_notes;
		ctx->waitq->cursor_notes = note;
	}
	free(note->cursor);
	note->cursor = strdup(cursor);
	if (!note->cursor)
		note->cursor = strdup("");
	fyai_inbox_defer(ctx);
}

bool fyai_inbox_lane_fenced(struct fyai_ctx *ctx, const char *lane,
			    unsigned long long seq)
{
	struct fyai_branch cur;

	if (!fyai_inbox_enabled(ctx) || !inbox_current(ctx, &cur))
		return false;
	return (long long)seq <= fy_get(cur.fence, lane, 0LL);
}

int fyai_inbox_conversation(struct fyai_ctx *ctx, char *text, const char *lane,
			    unsigned long long seq, const char *source,
			    const char *id, fyai_event_ack_fn ack,
			    void (*expire)(void *), void *data)
{
	struct fyai_event_delivery d = { .lane = lane, .seq = seq,
					 .entry = fy_invalid,
					 .committed = true,
					 .seen_source = source, .seen_id = id,
					 .expire = expire };
	fy_generic stored;
	long long fence;
	char key[32];

	/* Attach to an already-replayed copy if queued or delivered. */
	if (fyai_waitq_lane_attach(ctx->waitq, lane, seq, ack, expire, data)) {
		free(text);
		return 0;
	}
	/*
	 * Replay any earlier unfenced entries in @lane before queuing @seq to
	 * preserve per-lane ordering after restarts or missed messages.
	 */
	if (fyai_inbox_peek(ctx, lane, &stored, &fence) > 0) {
		(void)inbox_replay_lane(ctx, lane, stored, fence, seq);
		/* Recover receipt time and age limits from the inbox entry. */
		snprintf(key, sizeof(key), "%llu", seq);
		inbox_aged(ctx, &d, fy_get(stored, key, fy_invalid));
	}
	/* Already committed past fence; acknowledge immediately. */
	if (fyai_inbox_lane_fenced(ctx, lane, seq)) {
		free(text);
		ack(data, true);
		return 0;
	}
	return fyai_event_inject_delivered(ctx->waitq, text, ack, data, &d);
}

bool fyai_inbox_take(struct fyai_ctx *ctx, struct fyai_event_input *input)
{
	bool have = fyai_event_take_live_input(ctx->waitq, input);

	/* Schedule a publish to advance the fence past any expired events. */
	if (fyai_waitq_inbox_dirty(ctx->waitq))
		fyai_inbox_defer(ctx);
	return have;
}
