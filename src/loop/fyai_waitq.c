/*
 * fyai_waitq.c - the queue of events for the model
 *
 * SPDX-License-Identifier: MIT
 */
#define FYAI_MODULE FYAIEM_UNKNOWN

#include "config.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fyai.h"
#include "fyai_diag.h"
#include "fyai_trace.h"
#include "fyai_event_fmt.h"
#include "fyai_waitq.h"

void fyai_waitq_init(struct fyai_waitq *q, struct fyai_loop *loop,
		     struct fyai_diag *diag)
{
	memset(q, 0, sizeof(*q));
	q->loop = loop;
	q->diag = diag;
	q->events_tail = &q->events;
}

void fyai_waitq_kick(struct fyai_waitq *q)
{
	if (q->kick)
		q->kick(q->hook_data);
}

/*
 * Events queued for the model in arrival order. A wait event names its
 * owner: the event reaches the model turns after the poll that queued it,
 * and the condition that produced it may be gone by then. The owner pairs
 * the event with the liveness of the job or session it came from: a stale
 * wait is dropped instead of starting a turn for a program that has ended.
 */
struct fyai_pending_event {
	struct fyai_pending_event *next;
	char *text;
	char *from, *message_id, *reply_to;
	long long execution;
	char *owner;
	enum fyai_event_owner_kind owner_kind;
	bool seen;		/* a waiter has it: the turn loop leaves it */
	fyai_event_ack_fn ack;	/* the source that waits for its delivery */
	void *ack_data;
	/*
	 * Durable lane delivery state: arena-interned inbox entry, commit and
	 * publish staging flags, waiter/expiry fence bypass flag, and
	 * resending-source deduplication metadata.
	 */
	char *lane;
	unsigned long long seq;
	fy_generic entry;
	bool committed, staged, waiter, fenced;
	/*
	 * Receipt timestamp (epoch seconds) and age limits (0 disables):
	 * annotate model text after `stale` seconds; drop after `max_age`.
	 * Expired entries remain in @delivered as textless tombstones until
	 * a publish advances their lane fence so they are not replayed.
	 */
	long long received, stale, max_age;
	long long event_time;	/* the time the source gave it; 0 unknown */
	void (*expire)(void *data);
	void (*supersede)(void *data);
	char *kind;
	char *cursor_key;
	bool expired;
	char *seen_source, *seen_id, *seen_cursor;
};

/* An event that a turn or a waiter has taken is not moved across. */
static bool waitq_event_fixed(const struct fyai_pending_event *e)
{
	return e->seen || e->staged || e->committed || e->waiter || e->expired;
}

/*
 * Where @ev goes so that the events of its source are in the order of their
 * times (section 9.9 of doc/mcp-modern-plan.md): before the first later
 * event of the source that follows the last one that is not later. An event
 * without a time, or one that is fixed, is not crossed. NULL: at the end.
 */
static struct fyai_pending_event **waitq_order_slot(struct fyai_waitq *q,
						    const struct fyai_pending_event *ev)
{
	struct fyai_pending_event **link, **cand = NULL;
	const struct fyai_pending_event *e;

	for (link = &q->events; *link; link = &(*link)->next) {
		e = *link;
		if (!e->seen_source || strcmp(e->seen_source, ev->seen_source))
			continue;
		if (e->event_time > ev->event_time && !waitq_event_fixed(e)) {
			if (!cand)
				cand = link;
		} else {
			cand = NULL;
		}
	}
	return cand;
}

/*
 * The context takes @text and @owner; both are freed on every path. A
 * failure calls @ack with false, so its data is freed too.
 */
static int fyai_event_inject_queue(struct fyai_waitq *q, char *text,
				   enum fyai_event_owner_kind owner_kind,
				   char *owner, const char *from,
				   long long execution,
				   const char *message_id,
				   const char *reply_to,
				   fyai_event_ack_fn ack, void *ack_data,
				   const struct fyai_event_delivery *d)
{
	struct fyai_pending_event *ev, **at = NULL;

	if (!q || !text) {
		ev = NULL;
		goto err;
	}
	ev = calloc(1, sizeof(*ev));
	fyai_waitq_error_check(q, ev, err, "could not queue event");
	ev->text = text;
	if (from) {
		ev->from = strdup(from);
		ev->message_id = strdup(message_id ? message_id : "");
		ev->reply_to = strdup(reply_to ? reply_to : "");
		fyai_waitq_error_check(q,
				ev->from && ev->message_id && ev->reply_to,
				err_event,
				"could not copy event sender metadata");
		ev->execution = execution;
	}
	ev->owner_kind = owner_kind;
	ev->owner = owner;
	ev->ack = ack;
	ev->ack_data = ack_data;
	ev->entry = fy_invalid;
	ev->event_time = d ? d->event_time : 0;
	if (d && d->lane) {
		ev->lane = strdup(d->lane);
		ev->seq = d->seq;
		ev->entry = d->entry;
		ev->committed = d->committed;
		ev->received = d->received;
		ev->stale = d->stale;
		ev->max_age = d->max_age;
		ev->expire = d->expire;
		fyai_waitq_error_check(q, ev->lane, err_event,
				       "could not copy the lane of an event");
	}
	if (d && d->kind) {
		ev->kind = strdup(d->kind);
		ev->supersede = d->supersede;
		fyai_waitq_error_check(q, ev->kind, err_event,
				       "could not copy the kind of an event");
	}
	if (d && d->seen_source && d->seen_id) {
		ev->seen_source = strdup(d->seen_source);
		ev->seen_id = strdup(d->seen_id);
		fyai_waitq_error_check(q, ev->seen_source && ev->seen_id,
				       err_event,
				       "could not copy the id of an event");
		if (d->cursor_key) {
			ev->cursor_key = strdup(d->cursor_key);
			fyai_waitq_error_check(
				q, ev->cursor_key, err_event,
				"could not copy the cursor key of an event");
		}
		if (d->seen_cursor) {
			ev->seen_cursor = strdup(d->seen_cursor);
			fyai_waitq_error_check(q, ev->seen_cursor, err_event,
					"could not copy the cursor of an event");
		}
	}
	if (!q->events_tail)
		q->events_tail = &q->events;
	if (d && d->event_time > 0 && ev->seen_source)
		at = waitq_order_slot(q, ev);
	if (at) {
		ev->next = *at;
		*at = ev;
	} else {
		*q->events_tail = ev;
		q->events_tail = &ev->next;
	}
	fyai_waitq_kick(q);
	return 0;

err_event:
	free(ev->kind);
	free(ev->cursor_key);
	free(ev->from);
	free(ev->message_id);
	free(ev->reply_to);
	free(ev->lane);
	free(ev->seen_source);
	free(ev->seen_id);
	free(ev->seen_cursor);
	free(ev);
err:
	free(text);
	free(owner);
	if (ack)
		ack(ack_data, false);
	return -1;
}

int fyai_event_inject(struct fyai_waitq *q, char *text)
{
	return fyai_event_inject_queue(q, text, FYAI_EVENT_OWNER_NONE,
				       NULL, NULL, 0, NULL, NULL, NULL, NULL,
				       NULL);
}

int fyai_event_inject_agent(struct fyai_waitq *q, const char *text,
			    const char *from, long long execution,
			    const char *message_id, const char *reply_to)
{
	char *copy = text ? strdup(text) : NULL;

	return fyai_event_inject_queue(q, copy, FYAI_EVENT_OWNER_NONE,
		NULL, from, execution, message_id, reply_to, NULL, NULL, NULL);
}

int fyai_event_vinjectf(struct fyai_waitq *q, const char *fmt, va_list ap)
{
	char *text;
	int rc;

	rc = vasprintf(&text, fmt, ap);
	fyai_waitq_error_check(q, rc >= 0, err, "could not format an event");
	return fyai_event_inject(q, text);
err:
	return -1;
}

int fyai_event_injectf(struct fyai_waitq *q, const char *fmt, ...)
{
	va_list ap;
	int rc;

	va_start(ap, fmt);
	rc = fyai_event_vinjectf(q, fmt, ap);
	va_end(ap);
	return rc;
}

/* Queue owned @text for the loop owner; the caller gives away @owner. */
int fyai_event_inject_owned(struct fyai_waitq *q, char *text,
			    enum fyai_event_owner_kind owner_kind,
			    char *owner)
{
	return fyai_event_inject_queue(q, text, owner_kind, owner,
		NULL, 0, NULL, NULL, NULL, NULL, NULL);
}

int fyai_event_inject_acked(struct fyai_waitq *q, char *text,
			    fyai_event_ack_fn ack, void *data)
{
	return fyai_event_inject_queue(q, text, FYAI_EVENT_OWNER_NONE, NULL,
				       NULL, 0, NULL, NULL, ack, data, NULL);
}

int fyai_event_inject_delivered(struct fyai_waitq *q, char *text,
				fyai_event_ack_fn ack, void *data,
				const struct fyai_event_delivery *d)
{
	return fyai_event_inject_queue(q, text, FYAI_EVENT_OWNER_NONE, NULL,
				       NULL, 0, NULL, NULL, ack, data, d);
}

void fyai_event_input_clear(struct fyai_event_input *input)
{
	if (!input)
		return;
	free(input->text);
	free(input->from);
	free(input->message_id);
	free(input->reply_to);
	free(input->lane);
	free(input->seen_source);
	free(input->seen_id);
	memset(input, 0, sizeof(*input));
}

static void fyai_pending_event_free(struct fyai_pending_event *ev)
{
	if (!ev)
		return;
	/* An event dropped unpublished stays with its source. */
	if (ev->ack)
		ev->ack(ev->ack_data, false);
	free(ev->text);
	free(ev->from);
	free(ev->message_id);
	free(ev->reply_to);
	free(ev->owner);
	free(ev->lane);
	free(ev->kind);
	free(ev->cursor_key);
	free(ev->seen_source);
	free(ev->seen_id);
	free(ev->seen_cursor);
	free(ev);
}

/*
 * A turn took @ev: an event with an acknowledgement waits for the publish
 * of the turn, any other is freed.
 */
static void fyai_pending_event_delivered(struct fyai_waitq *q,
					 struct fyai_pending_event *ev)
{
	if (!ev->ack && !ev->lane) {
		fyai_pending_event_free(ev);
		return;
	}
	free(ev->text);
	ev->text = NULL;
	ev->next = q->delivered;
	q->delivered = ev;
}

/* Reverse singly-linked event list in place. */
static struct fyai_pending_event *fyai_events_reverse(struct fyai_pending_event *list)
{
	struct fyai_pending_event *ev, *prev = NULL;

	while (list) {
		ev = list;
		list = ev->next;
		ev->next = prev;
		prev = ev;
	}
	return prev;
}

void fyai_waitq_published(struct fyai_waitq *q)
{
	struct fyai_pending_event *ev, *list, *kept = NULL;

	if (!q || !q->delivered)
		return;
	/* The list is newest first; acknowledge in delivery order. */
	list = fyai_events_reverse(q->delivered);
	q->delivered = NULL;
	while ((ev = list)) {
		list = ev->next;
		/*
		 * Defer acknowledgement of lane deliveries until a publish
		 * actually advances their fence.
		 */
		if (ev->lane && !ev->fenced) {
			ev->next = kept;
			kept = ev;
			continue;
		}
		if (ev->ack) {
			ev->ack(ev->ack_data, true);
			ev->ack = NULL;
		}
		fyai_pending_event_free(ev);
	}
	/* Restores newest-first ordering for remaining entries. */
	q->delivered = kept;
}

bool fyai_waitq_lane_holds(const struct fyai_waitq *q, const char *lane,
			   unsigned long long seq)
{
	const struct fyai_pending_event *ev;

	for (ev = q ? q->events : NULL; ev; ev = ev->next)
		if (ev->lane && ev->seq == seq && !strcmp(ev->lane, lane))
			return true;
	for (ev = q ? q->delivered : NULL; ev; ev = ev->next)
		if (ev->lane && ev->seq == seq && !strcmp(ev->lane, lane))
			return true;
	return false;
}

bool fyai_waitq_lane_attach(struct fyai_waitq *q, const char *lane,
			    unsigned long long seq, fyai_event_ack_fn ack,
			    void (*expire)(void *), void *data)
{
	struct fyai_pending_event *ev;

	for (ev = q ? q->events : NULL; ev; ev = ev->next)
		if (ev->lane && ev->seq == seq && !strcmp(ev->lane, lane))
			goto found;
	for (ev = q ? q->delivered : NULL; ev; ev = ev->next)
		if (ev->lane && ev->seq == seq && !strcmp(ev->lane, lane))
			goto found;
	return false;
found:
	/* Already expired before direct delivery arrived; notify source. */
	if (ev->expired) {
		if (expire)
			expire(data);
		else
			ack(data, false);
		return true;
	}
	/* Only one ack callback per delivery; reject duplicate attachments. */
	if (ev->ack)
		ack(data, false);
	else {
		ev->ack = ack;
		ev->ack_data = data;
		ev->expire = expire;
	}
	return true;
}

struct fyai_lane *fyai_waitq_lane(struct fyai_waitq *q, const char *name)
{
	struct fyai_lane *lane;

	for (lane = q->lanes; lane; lane = lane->next)
		if (!strcmp(lane->name, name))
			return lane;
	lane = calloc(1, sizeof(*lane));
	if (lane)
		lane->name = strdup(name);
	if (!lane || !lane->name) {
		free(lane);
		return NULL;
	}
	lane->next_seq = 1;
	lane->next = q->lanes;
	q->lanes = lane;
	return lane;
}

bool fyai_waitq_events_queued(const struct fyai_waitq *q)
{
	return q && (q->events || q->delivered);
}

bool fyai_waitq_inbox_dirty(const struct fyai_waitq *q)
{
	const struct fyai_pending_event *ev;

	if (q && q->cursor_notes)
		return true;
	for (ev = q ? q->events : NULL; ev; ev = ev->next)
		if (ev->lane && !ev->committed && !ev->seen &&
		    fy_is_valid(ev->entry))
			return true;
	/* Expired tombstones require a publish to advance their lane fence. */
	for (ev = q ? q->delivered : NULL; ev; ev = ev->next)
		if (ev->expired && !ev->fenced)
			return true;
	return false;
}

bool fyai_waitq_inbox_taken(const struct fyai_waitq *q)
{
	const struct fyai_pending_event *ev;

	for (ev = q ? q->delivered : NULL; ev; ev = ev->next)
		if (ev->lane)
			return true;
	return false;
}

bool fyai_waitq_inbox_collect(struct fyai_waitq *q,
			      struct fy_generic_builder *gb, fy_generic held,
			      fy_generic *addsp, fy_generic *fencep,
			      fy_generic *cursorsp)
{
	struct fyai_pending_event *ev, *other;
	fy_generic adds = fy_seq_empty, fence = fy_map_empty, entry;
	fy_generic cursors = fy_map_empty, cseq = fy_map_empty;
	long long top;
	const char *ckey;
	bool any = false, blocked;

	/* Collect uncommitted queued entries to persist in the inbox. */
	for (ev = q ? q->events : NULL; ev; ev = ev->next) {
		if (!ev->lane || ev->committed || ev->seen ||
		    fy_is_invalid(ev->entry))
			continue;
		entry = fy_mapping(gb, "lane", (const char *)ev->lane);
		entry = fy_assoc(gb, entry, "seq", (long long)ev->seq);
		entry = fy_assoc(gb, entry, "entry", ev->entry);
		adds = fy_append(gb, adds, entry);
		ev->staged = true;
		any = true;
	}
	/*
	 * Advance lane fences for delivered entries present in @held (or
	 * waiter/expired entries); keep in-flight turn entries unfenced.
	 */
	for (ev = q ? q->delivered : NULL; ev; ev = ev->next) {
		if (!ev->lane)
			continue;
		if (!ev->waiter &&
		    (long long)ev->seq > fy_get(held, ev->lane, 0LL))
			continue;
		/* Preserve per-lane order: stop before any earlier unfenced seq. */
		blocked = false;
		for (other = q->delivered; other; other = other->next)
			if (other->lane && other->seq < ev->seq &&
			    !other->waiter &&
			    (long long)other->seq > fy_get(held, other->lane, 0LL) &&
			    !strcmp(other->lane, ev->lane))
				blocked = true;
		if (blocked)
			continue;
		ev->fenced = true;
		top = fy_get(fence, ev->lane, 0LL);
		if ((long long)ev->seq > top)
			fence = fy_assoc(gb, fence, ev->lane, (long long)ev->seq);
		/*
		 * Persist the resume cursor of the highest fenced event of
		 * each subscription atomically with the branch root.
		 */
		ckey = ev->cursor_key ? ev->cursor_key : ev->lane;
		if (ev->seen_cursor &&
		    (long long)ev->seq > fy_get(cseq, ckey, 0LL)) {
			cseq = fy_assoc(gb, cseq, ckey, (long long)ev->seq);
			cursors = fy_assoc(gb, cursors, ckey,
					   (const char *)ev->seen_cursor);
		}
		any = true;
	}
	*addsp = adds;
	*fencep = fence;
	*cursorsp = cursors;
	return any;
}

void fyai_waitq_inbox_done(struct fyai_waitq *q, bool stored)
{
	struct fyai_pending_event *ev;

	if (!q)
		return;
	/* Clear pending cursor notes once committed to a branch root. */
	while (stored && q->cursor_notes) {
		struct fyai_cursor_note *note = q->cursor_notes;

		q->cursor_notes = note->next;
		free(note->source);
		free(note->cursor);
		free(note);
	}
	for (ev = q->events; ev; ev = ev->next) {
		if (ev->staged && stored)
			ev->committed = true;
		ev->staged = false;
	}
	/* Roll back fenced marks if the publish failed to store. */
	if (!stored)
		for (ev = q->delivered; ev; ev = ev->next)
			ev->fenced = false;
}

char *fyai_event_take(struct fyai_waitq *q)
{
	struct fyai_pending_event *ev;
	char *text;

	if (!q || !q->events)
		return NULL;
	ev = q->events;
	q->events = ev->next;
	if (!q->events)
		q->events_tail = &q->events;
	text = ev->text;
	ev->text = NULL;
	fyai_pending_event_free(ev);
	return text;
}

bool fyai_event_queued(const struct fyai_waitq *q)
{
	const struct fyai_pending_event *ev;

	for (ev = q ? q->events : NULL; ev; ev = ev->next)
		if (!ev->seen)
			return true;
	return false;
}

/*
 * Whether a queued wait event still names a live owner. Unowned events
 * (waits, agent control input) are not wait reports and are always
 * delivered. A wait whose owner settled is dropped with a trace record.
 */
static bool fyai_event_owner_live(struct fyai_waitq *q,
				  const struct fyai_pending_event *ev)
{
	if (!ev || ev->owner_kind == FYAI_EVENT_OWNER_NONE)
		return true;
	/* Without a way to ask, the owner is taken as live. */
	if (!q->owner_live)
		return true;
	return q->owner_live(q->hook_data, ev->owner_kind, ev->owner);
}

bool fyai_event_pending_prefix(struct fyai_waitq *q, const char *prefix)
{
	const struct fyai_pending_event *ev;
	size_t len = strlen(prefix);

	for (ev = q ? q->events : NULL; ev; ev = ev->next)
		if (!strncmp(ev->text, prefix, len) &&
		    fyai_event_owner_live(q, ev))
			return true;
	return false;
}

char *fyai_event_peek_prefix(struct fyai_waitq *q, const char *prefix)
{
	struct fyai_pending_event *ev;
	size_t len = strlen(prefix);
	char *text;

	for (ev = q ? q->events : NULL; ev; ev = ev->next) {
		if (strncmp(ev->text, prefix, len) ||
		    !fyai_event_owner_live(q, ev))
			continue;
		text = strdup(ev->text);
		if (text)
			ev->seen = true;
		return text;
	}
	return NULL;
}

void fyai_events_purge_seen(struct fyai_waitq *q)
{
	struct fyai_pending_event **link, *ev;

	if (!q)
		return;
	link = &q->events;
	while ((ev = *link)) {
		if (!ev->seen) {
			link = &ev->next;
			continue;
		}
		*link = ev->next;
		if (!*link)
			q->events_tail = link;
		/* Consumed via wait tool result; eligible for fence advance. */
		ev->waiter = true;
		fyai_pending_event_delivered(q, ev);
	}
}

/* Drop every queued wait event owned by @name of @kind. */
static void fyai_events_drop_owner(struct fyai_waitq *q,
				   enum fyai_event_owner_kind kind,
				   const char *name)
{
	struct fyai_pending_event **link, *ev;

	if (!q || kind == FYAI_EVENT_OWNER_NONE || !name || !*name)
		return;
	link = &q->events;
	while ((ev = *link) != NULL) {
		if (ev->owner_kind != kind || !ev->owner ||
		    strcmp(ev->owner, name)) {
			link = &ev->next;
			continue;
		}
		*link = ev->next;
		if (!*link)
			q->events_tail = link;
		fyai_waitq_trace(q, "dropped stale %s wait from '%s'",
				 kind == FYAI_EVENT_OWNER_AGENT ?
				 "agent" : "session",
				 name);
		fyai_pending_event_free(ev);
	}
}

fy_generic fyai_events_pending(struct fyai_waitq *q, struct fy_generic_builder *gb)
{
	const struct fyai_pending_event *ev;
	fy_generic rows = fy_sequence(gb);
	int n = 0;

	for (ev = q ? q->events : NULL; ev && n < FYAI_EVENTS_PENDING_MAX;
	     ev = ev->next) {
		/* Skip seen, agent, and live-owner events. */
		if (ev->seen || ev->from || ev->ack || ev->lane ||
		    ev->owner_kind != FYAI_EVENT_OWNER_NONE)
			continue;
		rows = fy_append(gb, rows, fy_mapping(gb, "kind", "event",
						      "text", fy_value(gb, ev->text)));
		n++;
	}
	return rows;
}

void fyai_events_release(struct fyai_waitq *q)
{
	struct fyai_pending_event *ev;
	unsigned int i;
	char *text;

	while ((text = fyai_event_take(q)))
		free(text);
	/* Delivered but never published: the sources send them again. */
	while ((ev = q ? q->delivered : NULL)) {
		q->delivered = ev->next;
		fyai_pending_event_free(ev);
	}
	while (q && q->lanes) {
		struct fyai_lane *lane = q->lanes;

		q->lanes = lane->next;
		free(lane->name);
		free(lane);
	}
	for (i = 0; q && i < q->stored_seen_count; i++)
		free(q->stored_seen[i]);
	while (q && q->cursor_notes) {
		struct fyai_cursor_note *note = q->cursor_notes;

		q->cursor_notes = note->next;
		free(note->source);
		free(note->cursor);
		free(note);
	}
	if (q) {
		q->stored_seen_count = 0;
		q->stored_seen_booted = false;
	}
}

/* Drop the queued wait events of the sub-agent on @branch. */
void fyai_events_drop_agent(struct fyai_waitq *q, const char *branch)
{
	fyai_events_drop_owner(q, FYAI_EVENT_OWNER_AGENT, branch);
}

/* Drop the queued wait events of the shell session @name. */
void fyai_events_drop_session(struct fyai_waitq *q, const char *name)
{
	fyai_events_drop_owner(q, FYAI_EVENT_OWNER_SESSION, name);
}

/*
 * Take the oldest queued event whose owner is still live, dropping stale
 * wait events in front of it. A wait event names a job or session that may
 * have settled in the gap between the poll that queued it and this turn:
 * starting a turn for it would ask the model to answer a program that has
 * ended. Each drop is traced; delivery of an unowned event never changes.
 */
/*
 * Expire @ev after exceeding max_age: notify its source, mark it expired and
 * fence-eligible, and move it to @delivered so the next publish advances its
 * lane fence and prevents replay.
 */
static void fyai_pending_event_expire(struct fyai_waitq *q,
				      struct fyai_pending_event *ev,
				      long long age)
{
	fyai_waitq_trace(q,
			 "expired delivery %llu of '%s': %lld s old, "
			 "the most is %lld s",
			 ev->seq, ev->lane, age, ev->max_age);
	q->expired++;
	if (ev->ack) {
		if (ev->expire)
			ev->expire(ev->ack_data);
		else
			ev->ack(ev->ack_data, false);
		ev->ack = NULL;
	}
	ev->expired = true;
	ev->waiter = true;
	fyai_pending_event_delivered(q, ev);
}

int fyai_waitq_supersede(struct fyai_waitq *q, const char *source,
			 const char *kind, unsigned int keep)
{
	struct fyai_pending_event **link, *ev, **oldest;
	unsigned int n;
	int gone = 0;

	if (!q || !source || !kind)
		return 0;
	for (;;) {
		n = 0;
		oldest = NULL;
		for (link = &q->events; (ev = *link); link = &ev->next) {
			if (waitq_event_fixed(ev) || !ev->kind ||
			    !ev->seen_source || strcmp(ev->seen_source, source) ||
			    strcmp(ev->kind, kind))
				continue;
			if (!oldest)
				oldest = link;
			n++;
		}
		if (!oldest || n < keep || !keep)
			return gone;
		ev = *oldest;
		*oldest = ev->next;
		if (!ev->next)
			q->events_tail = oldest;
		fyai_waitq_trace(q, "superseded '%s' of '%s'",
				 ev->seen_id ? ev->seen_id : "?", source);
		if (ev->ack) {
			if (ev->supersede)
				ev->supersede(ev->ack_data);
			else
				ev->ack(ev->ack_data, false);
			ev->ack = NULL;
		}
		gone++;
		if (ev->lane) {
			/* Fence the lane so the event is not replayed. */
			ev->expired = true;
			ev->waiter = true;
			fyai_pending_event_delivered(q, ev);
		} else
			fyai_pending_event_free(ev);
	}
}

/*
 * Enforce age limits on @ev: expire it and return true if past max_age, or
 * annotate @ev->text if past stale and return false.
 */
static bool fyai_pending_event_aged(struct fyai_waitq *q,
				    struct fyai_pending_event *ev)
{
	long long age;
	char *aged;

	if (!ev->received || !ev->lane)
		return false;
	age = (long long)time(NULL) - ev->received;
	if (age < 0)
		age = 0;
	if (ev->max_age > 0 && age > ev->max_age) {
		fyai_pending_event_expire(q, ev, age);
		return true;
	}
	if (ev->stale > 0 && age > ev->stale && ev->text) {
		aged = fyai_event_aged_text(ev->text, age);
		if (aged) {
			free(ev->text);
			ev->text = aged;
		}
	}
	return false;
}

bool fyai_event_take_live_input(struct fyai_waitq *q,
				struct fyai_event_input *input)
{
	struct fyai_pending_event **link, *ev;

	memset(input, 0, sizeof(*input));
	if (!q)
		return false;
	link = &q->events;
	while ((ev = *link)) {
		if (ev->seen) {
			link = &ev->next;
			continue;
		}
		*link = ev->next;
		if (!*link)
			q->events_tail = link;
		if (fyai_event_owner_live(q, ev)) {
			if (fyai_pending_event_aged(q, ev))
				continue;
			input->text = ev->text;
			input->from = ev->from;
			input->message_id = ev->message_id;
			input->reply_to = ev->reply_to;
			input->execution = ev->execution;
			if (ev->lane) {
				input->lane = strdup(ev->lane);
				input->seq = ev->seq;
			}
			if (ev->seen_source && ev->seen_id) {
				input->seen_source = strdup(ev->seen_source);
				input->seen_id = strdup(ev->seen_id);
			}
			ev->text = ev->from = ev->message_id = ev->reply_to = NULL;
			fyai_pending_event_delivered(q, ev);
			return true;
		}
		fyai_waitq_trace(q, "dropped stale %s wait from '%s'",
				 ev->owner_kind == FYAI_EVENT_OWNER_AGENT ?
				 "agent" : "session",
				 ev->owner ? ev->owner : "?");
		fyai_pending_event_free(ev);
	}
	return false;
}

char *fyai_event_take_live(struct fyai_waitq *q)
{
	struct fyai_event_input input;
	char *text;

	if (!fyai_event_take_live_input(q, &input))
		return NULL;
	text = input.text;
	input.text = NULL;
	fyai_event_input_clear(&input);
	return text;
}
