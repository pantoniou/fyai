/*
 * fyai_waitq.h - the waits component
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_WAITQ_H
#define FYAI_WAITQ_H

#include <stdarg.h>
#include <stdbool.h>

#include <libfyaml/libfyaml-generic.h>

struct fyai_diag;
struct fyai_event_source;
struct fyai_loop;
struct fyai_pending_event;
struct fyai_wait;
struct fyai_waiter;
struct fyai_waitq;

/*
 * The named waits of a run, the waits that hold a call, the timer of the
 * earliest deadline and the queue of events for the model. The component
 * stands on the loop for its timer and sources and on the diagnostics. The
 * owner is struct fyai_app. The queue tail points into the component, so the
 * component does not move.
 */
/*
 * Per-writer delivery lane in the branch inbox, tracking the next sequence
 * number and whether stored entries have been replayed.
 * See doc/event-durability-sdd.md.
 */
struct fyai_lane {
	struct fyai_lane *next;
	char *name;
	unsigned long long next_seq;
	bool booted;
};

/* Maximum deduplication IDs cached from stored turn metadata. */
#define FYAI_WAITQ_SEEN	256

struct fyai_cursor_note {
	struct fyai_cursor_note *next;
	char *source;
	char *cursor;
};

struct fyai_waitq {
	/* Dependencies. */
	struct fyai_loop *loop;
	struct fyai_diag *diag;

	struct fyai_wait *waits;	/* named waits, live for this run */
	struct fyai_waiter *waiters;	/* waits that hold a call, active */
	struct fyai_event_source *waiter_tick;	/* earliest deadline of a waiter */
	bool waiter_kick;		/* a look at the waiters is queued */
	/* Events queued for model turns in arrival order. */
	struct fyai_pending_event *events;
	struct fyai_pending_event **events_tail;
	/*
	 * Events with an acknowledgement that a turn took, waiting for the
	 * publish of that turn: fyai_waitq_published() acknowledges them.
	 */
	struct fyai_pending_event *delivered;
	/* Active delivery lanes written by this session. */
	struct fyai_lane *lanes;
	/*
	 * Event IDs ("SOURCE\x1fID") from resending sources cached once from
	 * stored turn metadata along the branch head.
	 */
	char *stored_seen[FYAI_WAITQ_SEEN];
	unsigned int stored_seen_count;
	bool stored_seen_booted;
	/* True when a deferred inbox flush callback is armed on the loop. */
	bool inbox_flush;
	/* Count of queued events dropped after exceeding max_age. */
	unsigned long expired;
	/*
	 * Source cursors from events published on other branches, pending
	 * persistence on this branch's next publish
	 * (via fyai_inbox_note_cursor()).
	 */
	struct fyai_cursor_note *cursor_notes;
	/*
	 * Called up: a queued event wakes the waiters that hold a call, and
	 * @owner_live says whether the job or session that an event names is
	 * still there. Without them the queue wakes nobody and takes every
	 * owner as live.
	 */
	void (*kick)(void *data);
	bool (*owner_live)(void *data, int owner_kind, const char *owner);
	void *hook_data;
};

void fyai_waitq_init(struct fyai_waitq *q, struct fyai_loop *loop,
		     struct fyai_diag *diag);
/* A forked child forgets the named waits of its parent and what they queued. */
void fyai_waitq_abandon(struct fyai_waitq *q);
/* Wake the waiters that hold a call, if the run said how. */
void fyai_waitq_kick(struct fyai_waitq *q);

/* Queue owned @text for the event-loop owner to submit between turns. */
int fyai_event_inject(struct fyai_waitq *q, char *text);
/* The same, with the text made from a format. Return 0, or -1 on failure. */
int fyai_event_injectf(struct fyai_waitq *q, const char *fmt, ...)
	__attribute__((format(printf, 2, 3)));
int fyai_event_vinjectf(struct fyai_waitq *q, const char *fmt, va_list ap)
	__attribute__((format(printf, 2, 0)));
/*
 * What a queued event reports for. A wait event names its owner: the
 * report reaches the model after the poll that queued it, and the wait
 * may be gone by then. The owner pairs the report with the liveness of
 * the job or session it came from: a stale wait is dropped instead of
 * starting a turn for a program that has ended.
 */
enum fyai_event_owner_kind {
	FYAI_EVENT_OWNER_NONE,		/* owned by nobody: always delivered */
	FYAI_EVENT_OWNER_AGENT,		/* branch of a live sub-agent job */
	FYAI_EVENT_OWNER_SESSION,	/* name of a live shell session */
};
/* Queue owned @text with its owner; the caller gives away @owner. */
int fyai_event_inject_owned(struct fyai_waitq *q, char *text,
			    enum fyai_event_owner_kind owner_kind,
			    char *owner);
/*
 * The acknowledgement of an event from a source outside fyai. It is called
 * once: with @published true after the turn that holds the event is
 * published, or false when the event is dropped unpublished, so the source
 * keeps it and sends it again. It owns @data and frees it in both cases. It
 * must not queue an event or touch the queue.
 */
typedef void (*fyai_event_ack_fn)(void *data, bool published);
/*
 * Queue owned @text with an acknowledgement. On failure the queue calls
 * @ack(@data, false) before returning. The callback releases @data.
 */
int fyai_event_inject_acked(struct fyai_waitq *q, char *text,
			    fyai_event_ack_fn ack, void *data);
/*
 * Event age thresholds in seconds: 0 disables the limit, -1 defers to
 * session config.
 */
struct fyai_event_age {
	long long stale;
	long long max_age;
};
/*
 * Delivery metadata attached to a durable or resending-source event: lane and
 * sequence number, arena-interned inbox entry (or fy_invalid if not persisted
 * on accept), committed state, age limits, and deduplication identifiers.
 */
struct fyai_event_delivery {
	const char *lane;
	unsigned long long seq;
	fy_generic entry;
	bool committed;
	/*
	 * Receipt timestamp (epoch seconds; 0 disables aging), staleness
	 * threshold for model annotation (stale), and hard expiry cutoff
	 * (max_age); 0 disables each limit. Expired events invoke
	 * @expire(ack_data) instead of @ack.
	 */
	long long received;
	long long stale, max_age;
	/*
	 * The time that the source gave the event (epoch seconds, 0 when
	 * unknown). Events of one source that are still queued are kept in
	 * this order; an event with no time keeps its place.
	 */
	long long event_time;
	void (*expire)(void *data);
	/*
	 * The kind of the event, and the call for when a newer event of the
	 * kind takes its place while it waits (fyai_waitq_supersede).
	 */
	const char *kind;
	/* The key under which the cursor is stored; the lane when NULL. */
	const char *cursor_key;
	void (*supersede)(void *data);
	const char *seen_source;
	const char *seen_id;
	/* Source resume cursor persisted atomically with the consuming turn. */
	const char *seen_cursor;
};
/*
 * Enqueue owned @text with optional @ack/@data and delivery metadata @d.
 * Calls @ack(@data, false) before returning -1 on failure.
 */
int fyai_event_inject_delivered(struct fyai_waitq *q, char *text,
				fyai_event_ack_fn ack, void *data,
				const struct fyai_event_delivery *d);
/*
 * Drop the oldest queued events of @source and @kind that no turn has taken,
 * until fewer than @keep wait: each calls its supersede hook (else its ack
 * with false). Returns how many went.
 */
int fyai_waitq_supersede(struct fyai_waitq *q, const char *source,
			 const char *kind, unsigned int keep);
/* The turn that took the delivered events is published: acknowledge them. */
void fyai_waitq_published(struct fyai_waitq *q);
/* Agent input keeps its sender separate from model-visible text. */
struct fyai_event_input {
	char *text;
	char *from;
	char *message_id;
	char *reply_to;
	long long execution;
	/* Durable delivery coordinates and resending-source dedup ID. */
	char *lane;
	unsigned long long seq;
	char *seen_source;
	char *seen_id;
};
/* Return true if (@lane, @seq) is currently queued or awaiting publish. */
bool fyai_waitq_lane_holds(const struct fyai_waitq *q, const char *lane,
			   unsigned long long seq);
/*
 * Attach @ack/@expire/@data to an already-queued or in-flight (@lane, @seq)
 * replayed from the inbox. Returns false if not found. If the entry already
 * has an ack callback, invokes @ack(@data, false) without modifying it; if
 * already expired, invokes @expire(@data) (or @ack(@data, false) if NULL).
 */
bool fyai_waitq_lane_attach(struct fyai_waitq *q, const char *lane,
			    unsigned long long seq, fyai_event_ack_fn ack,
			    void (*expire)(void *), void *data);
/*
 * Collect pending inbox mutations for the next publish into @gb:
 * - *@addsp: sequence of {lane, seq, entry} for uncommitted queued events;
 * - *@fencep: mapping (lane -> max seq) for delivered events present in @held
 *   (or consumed by a waiter/expired), advancing in-order without skipping
 *   uncommitted earlier sequences;
 * - *@cursorsp: mapping (lane -> cursor) for the newest fenced event per lane.
 * Marks collected entries staged/fenced so fyai_waitq_published() only
 * acknowledges events persisted by this publish. Returns true if non-empty.
 */
bool fyai_waitq_inbox_collect(struct fyai_waitq *q,
			      struct fy_generic_builder *gb, fy_generic held,
			      fy_generic *addsp, fy_generic *fencep,
			      fy_generic *cursorsp);
/*
 * Return true if any event is queued or awaiting turn publish.
 */
bool fyai_waitq_events_queued(const struct fyai_waitq *q);
/* Return true if dirty inbox entries, expired fences, or cursor notes wait. */
bool fyai_waitq_inbox_dirty(const struct fyai_waitq *q);
/* Return true if any lane event is awaiting fence advancement on publish. */
bool fyai_waitq_inbox_taken(const struct fyai_waitq *q);
/*
 * Finalize staged inbox state after a publish attempt: promote staged entries
 * and drop cursor notes if @stored is true, or clear fenced marks otherwise.
 */
void fyai_waitq_inbox_done(struct fyai_waitq *q, bool stored);
/* Look up or allocate the lane tracking state for @name. */
struct fyai_lane *fyai_waitq_lane(struct fyai_waitq *q, const char *name);
int fyai_event_inject_agent(struct fyai_waitq *q, const char *text,
			    const char *from, long long execution,
			    const char *message_id, const char *reply_to);
bool fyai_event_take_live_input(struct fyai_waitq *q,
				struct fyai_event_input *input);
void fyai_event_input_clear(struct fyai_event_input *input);
/* Take the oldest queued event, or NULL. The caller owns it. */
char *fyai_event_take(struct fyai_waitq *q);
bool fyai_event_queued(const struct fyai_waitq *q);
/* Whether a live event whose text starts with @prefix is queued. */
bool fyai_event_pending_prefix(struct fyai_waitq *q, const char *prefix);
/*
 * Copy the oldest live event whose text starts with @prefix, or return NULL.
 * The event stays queued and is marked as seen by a waiter: every waiter that
 * asks while the mark stands gets the same event, and the turn loop does not
 * deliver it. fyai_events_purge_seen() removes the marked events.
 */
char *fyai_event_peek_prefix(struct fyai_waitq *q, const char *prefix);
/* Remove the events that waiters have seen. */
void fyai_events_purge_seen(struct fyai_waitq *q);
/* Take the oldest event with a live owner, dropping stale waits first. */
char *fyai_event_take_live(struct fyai_waitq *q);
void fyai_events_release(struct fyai_waitq *q);
/*
 * Serialize up to FYAI_EVENTS_PENDING_MAX unowned pending events into @gb
 * for branch persistence: [{kind: "event", text}]. An event with an
 * acknowledgement is not kept: its source sends it again.
 */
#define FYAI_EVENTS_PENDING_MAX 64
fy_generic fyai_events_pending(struct fyai_waitq *q, struct fy_generic_builder *gb);
/* Drop the queued wait events of one settled owner. */
void fyai_events_drop_agent(struct fyai_waitq *q, const char *branch);
void fyai_events_drop_session(struct fyai_waitq *q, const char *name);



/* What the component reports into its sink. */
#define fyai_waitq_error_check(_q, _cond, _label, _fmt, ...) \
	fyai_diag_check((_q)->diag, (_cond), _label, (_fmt) , \
			## __VA_ARGS__)

#endif
