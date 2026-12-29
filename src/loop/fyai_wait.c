/*
 * fyai_wait.c - the time and wait tools
 *
 * The time tool reports the current clock. The wait tool uses the event loop,
 * keeping the UI responsive and allowing interruption. Named waits return
 * immediately and later notify the model in a new turn. They last only for
 * the current invocation.
 *
 * SPDX-License-Identifier: MIT
 */
#define FYAI_MODULE FYAIEM_TOOLS
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif
#include <assert.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fyai.h"
#include "fyai_event.h"
#include "fyai_wait.h"
#include "fyai_agent.h"
#include "fyai_agents.h"
#include "fyai_asks.h"
#include "fyai_tools.h"
#include "fyai_monitor.h"
#include "fyai_tool_registry.h"
#include "utils.h"

/* A name says what is being waited for, as a session name does. */
#define FYAI_WAIT_NAME_MAX	32
/* A synchronous wait must have a finite duration. */
#define FYAI_WAIT_MAX_MS	(6 * 60 * 60 * 1000LL)

struct fyai_wait {
	struct fyai_wait *next;
	struct fyai_waitq *q;
	char *name;
	char *reason;
	struct fyai_event_source *timer;
	int64_t due_ms;			/* when it fires, monotonic */
	bool fired;
};

/* The queue that this wait stands on. */
static inline struct fyai_waitq *fyai_wait_waitq(const struct fyai_wait *o)
{
	return o->q;
}

/*
 * The time in the form that a user writes, and in the form that a machine
 * reads.
 */
char *fyai_time_now_text(void)
{
	char local[64], utc[64];
	struct tm tm;
	time_t now;

	now = time(NULL);
	if (!localtime_r(&now, &tm) ||
	    !strftime(local, sizeof(local), "%Y-%m-%dT%H:%M:%S%z", &tm))
		return NULL;
	if (!gmtime_r(&now, &tm) ||
	    !strftime(utc, sizeof(utc), "%Y-%m-%dT%H:%M:%SZ", &tm))
		return NULL;
	return strdup(fy_sprintfa("%s (local)\n%s\nepoch %lld", local, utc,
				  (long long)now));
}

/* Parse a local time and return seconds until it, or -1 if invalid. */
static double fyai_wait_until_seconds(const char *text)
{
	struct tm tm, requested;
	time_t now, then;
	int y, mo, d, h, mi, se;
	double delta;
	int n, used;

	now = time(NULL);
	if (!localtime_r(&now, &tm))
		return -1;

	/* Commit date fields only after the complete date was parsed. */
	used = 0;
	n = sscanf(text, "%d-%d-%dT%d:%d:%d%n", &y, &mo, &d, &h, &mi, &se,
		   &used);
	if (n != 6 || text[used]) {
		used = 0;
		n = sscanf(text, "%d-%d-%dT%d:%d%n", &y, &mo, &d, &h, &mi,
			   &used);
		if (n != 5 || text[used])
			n = 0;
		else
			se = 0;
	}
	if (n >= 5) {
		if (mo < 1 || mo > 12 || d < 1 || d > 31)
			return -1;
		tm.tm_year = y - 1900;
		tm.tm_mon = mo - 1;
		tm.tm_mday = d;
	} else {
		used = 0;
		n = sscanf(text, "%d:%d:%d%n", &h, &mi, &se, &used);
		if (n != 3 || text[used]) {
			used = 0;
			n = sscanf(text, "%d:%d%n", &h, &mi, &used);
			if (n != 2 || text[used])
				return -1;
			se = 0;
		}
	}
	if (h < 0 || h > 23 || mi < 0 || mi > 59 || se < 0 || se > 59)
		return -1;
	tm.tm_hour = h;
	tm.tm_min = mi;
	tm.tm_sec = se;
	tm.tm_isdst = -1;
	requested = tm;
	then = mktime(&tm);
	if (then == (time_t)-1)
		return -1;
	/* mktime normalizes values such as February 30; do not wait for the
	 * different date that normalization produced. */
	if (tm.tm_year != requested.tm_year || tm.tm_mon != requested.tm_mon ||
	    tm.tm_mday != requested.tm_mday || tm.tm_hour != requested.tm_hour ||
	    tm.tm_min != requested.tm_min || tm.tm_sec != requested.tm_sec)
		return -1;
	delta = difftime(then, now);
	return delta > 0 ? delta : 0;
}

/* Read a seconds or nonempty until argument, returning -1 if invalid. */
static double fyai_wait_seconds(fy_generic args, char **whyp)
{
	fy_generic until;
	const char *until_text;
	double seconds;

	*whyp = NULL;
	seconds = fy_number(fy_get(args, "seconds", fy_invalid), -1.0);

	until = fy_get(args, "until", fy_invalid);
	until_text = fy_is_string(until) ? fy_castp(&until, "") : NULL;
	while (until_text && (*until_text == ' ' || *until_text == '\t'))
		until_text++;
	if (until_text && !*until_text)
		until_text = NULL;

	if (seconds >= 0 && until_text) {
		*whyp = strdup(fy_sprintfa("give seconds or until, not both; "
					   "this asked for %.3g seconds and "
					   "until '%s'", seconds, until_text));
		return -1;
	}
	if (until_text) {
		seconds = fyai_wait_until_seconds(until_text);
		if (seconds < 0)
			*whyp = strdup(fy_sprintfa("until must be HH:MM, "
						   "HH:MM:SS or "
						   "YYYY-MM-DDTHH:MM:SS; this "
						   "asked for '%s'",
						   until_text));
		return seconds;
	}
	if (seconds < 0) {
		*whyp = strdup("say how long to wait with seconds or until, or "
				       "give for to hold the turn for work you "
				       "started");
		return -1;
	}
	return seconds;
}

static bool fyai_wait_name_valid(const char *name)
{
	size_t i;

	if (!name || !*name || strlen(name) > FYAI_WAIT_NAME_MAX)
		return false;
	for (i = 0; name[i]; i++) {
		if (isalnum((unsigned char)name[i]) ||
		    strchr("-/_", name[i]))
			continue;
		return false;
	}
	return true;
}

static struct fyai_wait *fyai_wait_find(struct fyai_waitq *q, const char *name)
{
	struct fyai_wait *w;

	for (w = q->waits; w; w = w->next)
		if (!strcmp(w->name, name))
			return w;
	return NULL;
}

static void fyai_wait_free(struct fyai_wait *w)
{
	if (!w)
		return;
	if (w->timer)
		fyai_event_source_remove(w->timer);
	free(w->name);
	free(w->reason);
	free(w);
}

/* What the model is told when a wait fires. */
static char *fyai_wait_fired_text(const struct fyai_wait *w)
{
	return strdup(fy_sprintfa("[wait '%s' fired%s%s]", w->name,
				  w->reason && *w->reason ? ": " : "",
				  w->reason ? w->reason : ""));
}

/*
 * The wait fired. This function asks the model nothing. The owner of the loop
 * starts the turn that carries the event, because only the owner can tell
 * whether a turn runs already.
 */
static enum fyai_event_action fyai_wait_fired(const struct fyai_event *ev)
{
	struct fyai_wait *w = ev->userdata;

	w->fired = true;
	if (w->timer) {
		fyai_event_source_remove(w->timer);
		w->timer = NULL;
	}
	(void)fyai_event_inject(fyai_wait_waitq(w), fyai_wait_fired_text(w));
	return FYAIEA_CONTINUE;
}

/* Drop the waits that have fired: their event is queued already. */
static void fyai_waits_reap(struct fyai_waitq *q)
{
	struct fyai_wait **pp, *w;

	for (pp = &q->waits; *pp; ) {
		if (!(*pp)->fired) {
			pp = &(*pp)->next;
			continue;
		}
		w = *pp;
		*pp = w->next;
		fyai_wait_free(w);
	}
}

bool fyai_waits_scheduled(struct fyai_waitq *q)
{
	fyai_waits_reap(q);
	return q->waits != NULL;
}

bool fyai_wait_exists(struct fyai_waitq *q, const char *name)
{
	fyai_waits_reap(q);
	return fyai_wait_find(q, name) != NULL;
}

bool fyai_wait_cancel(struct fyai_waitq *q, const char *name)
{
	struct fyai_wait **pp, *w;

	fyai_waits_reap(q);
	for (pp = &q->waits; (w = *pp); pp = &w->next) {
		if (strcmp(w->name, name))
			continue;
		*pp = w->next;
		fyai_wait_free(w);
		if (q->kick)
			q->kick(q->hook_data);
		return true;
	}
	return false;
}

fy_generic fyai_waits_rows(struct fyai_waitq *q, struct fy_generic_builder *gb)
{
	const struct fyai_wait *w;
	fy_generic rows, row;
	int64_t left;

	rows = fy_sequence(gb);
	fyai_waits_reap(q);
	for (w = q->waits; w; w = w->next) {
		left = w->due_ms - fyai_event_now_ms();
		row = fy_mapping(gb, "name", w->name,
				 "remaining_seconds", (long long)(left > 0 ? (left + 999) / 1000 : 0));
		if (w->reason && *w->reason)
			row = fy_assoc(gb, row, "reason", fy_value(gb, w->reason));
		rows = fy_append(gb, rows, row);
	}
	return rows;
}

/* Current CLOCK_REALTIME in ms for persisting deadlines across restarts. */
static int64_t fyai_wait_wall_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_REALTIME, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

fy_generic fyai_waits_pending(struct fyai_waitq *q, struct fy_generic_builder *gb)
{
	const struct fyai_wait *w;
	fy_generic rows, row;
	int64_t due;

	rows = fy_sequence(gb);
	fyai_waits_reap(q);
	for (w = q->waits; w; w = w->next) {
		due = fyai_wait_wall_ms() + (w->due_ms - fyai_event_now_ms());
		row = fy_mapping(gb, "kind", "wait", "name", w->name,
				 "due", (long long)due);
		if (w->reason && *w->reason)
			row = fy_assoc(gb, row, "reason", fy_value(gb, w->reason));
		rows = fy_append(gb, rows, row);
	}
	return rows;
}

static char *fyai_wait_start(struct fyai_waitq *q, const char *name,
			     const char *reason, double seconds);

char *fyai_wait_restore(struct fyai_waitq *q, const char *name,
			const char *reason, long long due)
{
	long long left = due - fyai_wait_wall_ms();

	/* Clamp past-due timers to 1ms so they fire on the next loop tick. */
	return fyai_wait_start(q, name, reason, left > 0 ? left / 1000.0 : 0.001);
}

void fyai_waits_release(struct fyai_waitq *q)
{
	struct fyai_wait *w, *next;

	if (!q)
		return;
	for (w = q->waits; w; w = next) {
		next = w->next;
		fyai_wait_free(w);
	}
	q->waits = NULL;
}

/* Drop inherited wait records without removing the parent's timers. */
void fyai_waits_abandon(struct fyai_waitq *q)
{
	struct fyai_wait *w, *next;

	if (!q)
		return;
	for (w = q->waits; w; w = next) {
		next = w->next;
		w->timer = NULL;
		fyai_wait_free(w);
	}
	q->waits = NULL;
}

/* Start a wait that does not hold the turn. */
static char *fyai_wait_start(struct fyai_waitq *q, const char *name,
			     const char *reason, double seconds)
{
	struct fyai_event_loop *el;
	struct fyai_wait *w;
	int64_t ms;
	int rc;

	if (!fyai_wait_name_valid(name))
		return strdup(fy_sprintfa("tool error: '%s' is not a usable "
					  "wait name; use letters, digits, "
					  "'-' or '_'", name));
	if (fyai_wait_find(q, name))
		return strdup(fy_sprintfa("tool error: a wait named '%s' is "
					  "already open; use another name",
					  name));

	el = fyai_loop_get(q->loop);
	assert(el);

	w = calloc(1, sizeof(*w));
	fyai_waitq_error_check(q, w, out, "wait: could not allocate wait");
	w->q = q;
	w->name = strdup(name);
	w->reason = reason ? strdup(reason) : NULL;
	fyai_waitq_error_check(q, w->name && (!reason || w->reason), out_free,
			       "wait: could not allocate wait fields");
	ms = (int64_t)(seconds * 1000.0);
	if (ms < 1)
		ms = 1;
	w->due_ms = fyai_event_now_ms() + ms;
	rc = fyai_event_add_timer(el, ms, 0, fyai_wait_fired, w, &w->timer);
	fyai_waitq_error_check(q, !rc, out_free, "wait: could not arm timer");
	w->next = q->waits;
	q->waits = w;
	return strdup(fy_sprintfa("[wait '%s' started: %.3g seconds]\nIt does "
				  "not hold your turn. Keep working; you are "
				  "told when it fires.", name, seconds));

out_free:
	fyai_wait_free(w);
out:
	return NULL;
}

/* The most things one wait holds the turn for. */
#define FYAI_WAIT_FOR_MAX	16

enum fyai_wait_for_kind {
	FYAI_WAIT_FOR_NONE,
	FYAI_WAIT_FOR_AGENT,
	FYAI_WAIT_FOR_SHELL,
	FYAI_WAIT_FOR_WAIT,
	FYAI_WAIT_FOR_MONITOR,
	FYAI_WAIT_FOR_QUESTION,
	FYAI_WAIT_FOR_PARENT_ASK,
	FYAI_WAIT_FOR_AGENT_MESSAGE,
	FYAI_WAIT_FOR_SOURCE,		/* the next event of an MCP source */
};

struct fyai_wait_for_item {
	enum fyai_wait_for_kind kind;
	char *name;		/* owned */
	char *text;		/* its report, once it has one; owned */
};

/*
 * A wait that holds a tool call. Several can be active at once, and each one
 * is woken by every event it waits for: a waiter reads an event without
 * removing it, and the events that waiters have read leave the queue when no
 * waiter is active. The model thus gets an event once for each waiter.
 */
/* What ends a waiter. Only the target kinds have items. */
enum fyai_waiter_kind {
	FYAI_WAITER_ANY,		/* the first target to end */
	FYAI_WAITER_ALL,		/* every target */
	FYAI_WAITER_POLL,		/* report what has ended and return at once */
	FYAI_WAITER_SLEEP,		/* no target: ends at the deadline or earlier */
	FYAI_WAITER_SLEEP_EVENT,	/* a sleep that also ends on a queued event */
};

struct fyai_waiter {
	struct fyai_waiter *next;
	struct fyai_ctx *ctx;
	struct fyai_wait_for_item items[FYAI_WAIT_FOR_MAX];
	size_t n;
	enum fyai_waiter_kind kind;
	bool done;
	double seconds;
	fyai_event_ms_t deadline;
	char *result;
	bool ok;
	void (*complete)(void *userdata);
	void *userdata;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *fyai_waiter_ctx(const struct fyai_waiter *o)
{
	return o->ctx;
}

/*
 * Look for the end of one target. Return its report, copied from the event
 * queue, or NULL while the target goes on.
 */
static char *fyai_wait_for_check(struct fyai_ctx *ctx,
				 const struct fyai_wait_for_item *it)
{
	char *text;
	bool known;

	switch (it->kind) {
	case FYAI_WAIT_FOR_AGENT:
		/* An end and a request for input both start this way. */
		return fyai_event_peek_prefix(ctx->waitq,
				fy_sprintfa("[agent '%s' ", it->name));
	case FYAI_WAIT_FOR_SHELL:
		text = fyai_shell_session_ended_text(ctx, it->name, &known);
		if (text)
			return text;
		return fyai_event_peek_prefix(ctx->waitq,
				fy_sprintfa("[shell '%s' is waiting", it->name));
	case FYAI_WAIT_FOR_WAIT:
		return fyai_event_peek_prefix(ctx->waitq,
				fy_sprintfa("[wait '%s' fired", it->name));
	case FYAI_WAIT_FOR_MONITOR:
		text = fyai_event_peek_prefix(ctx->waitq,
				fy_sprintfa("[monitor '%s'", it->name));
		if (text)
			return text;
		/* A command in the background reports its end as a shell. */
		return fyai_event_peek_prefix(ctx->waitq,
				fy_sprintfa("[shell '%s' ended", it->name));
	case FYAI_WAIT_FOR_QUESTION:
		return fyai_event_peek_prefix(ctx->waitq,
				fy_sprintfa("[question '%s' ", it->name));
	case FYAI_WAIT_FOR_PARENT_ASK:
		return fyai_event_peek_prefix(ctx->waitq,
				fy_sprintfa("[ask_parent '%s' ", it->name));
	case FYAI_WAIT_FOR_AGENT_MESSAGE:
		return fyai_event_peek_prefix(ctx->waitq,
				fy_sprintfa("[agent_message '%s' ", it->name));
	case FYAI_WAIT_FOR_SOURCE:
		return fyai_event_peek_prefix(ctx->waitq,
				fy_sprintfa("[event '%s/", it->name));
	default:
		return NULL;
	}
}

/* Whether a target can still produce the report that a wait is for. */
static bool fyai_wait_for_alive(struct fyai_ctx *ctx,
				const struct fyai_wait_for_item *it)
{
	bool known;

	switch (it->kind) {
	case FYAI_WAIT_FOR_AGENT:
		return fyai_agent_background_running(ctx, it->name);
	case FYAI_WAIT_FOR_SHELL:
		(void)fyai_shell_session_ended_text(ctx, it->name, &known);
		return known;
	case FYAI_WAIT_FOR_WAIT:
		return fyai_wait_exists(ctx->waitq, it->name);
	case FYAI_WAIT_FOR_MONITOR:
		return fyai_monitor_running(ctx, it->name);
	case FYAI_WAIT_FOR_QUESTION:
		return fyai_asks_exists(ctx->askq, it->name);
	case FYAI_WAIT_FOR_PARENT_ASK:
		return fyai_agents_parent_ask_pending(ctx, it->name);
	case FYAI_WAIT_FOR_AGENT_MESSAGE:
		return fyai_agents_message_pending(ctx, it->name);
	case FYAI_WAIT_FOR_SOURCE:
		return fyai_mcp_source_up(ctx->mcp, it->name);
	default:
		return false;
	}
}

/* Pick what @target names: a sub-agent, a monitor, a session or a named wait. */
static enum fyai_wait_for_kind fyai_wait_for_resolve(struct fyai_ctx *ctx,
						     const char *target)
{
	bool known;

	if (fyai_agent_background_running(ctx, target) ||
	    fyai_event_pending_prefix(ctx->waitq, fy_sprintfa("[agent '%s' ", target)))
		return FYAI_WAIT_FOR_AGENT;
	if (fyai_monitor_running(ctx, target) ||
	    fyai_event_pending_prefix(ctx->waitq, fy_sprintfa("[monitor '%s'", target)) ||
	    fyai_event_pending_prefix(ctx->waitq, fy_sprintfa("[shell '%s' ended",
						       target)))
		return FYAI_WAIT_FOR_MONITOR;
	free(fyai_shell_session_ended_text(ctx, target, &known));
	if (known)
		return FYAI_WAIT_FOR_SHELL;
	if (fyai_wait_exists(ctx->waitq, target) ||
	    fyai_event_pending_prefix(ctx->waitq, fy_sprintfa("[wait '%s' fired",
						       target)))
		return FYAI_WAIT_FOR_WAIT;
	if (fyai_asks_exists(ctx->askq, target) ||
	    fyai_event_pending_prefix(ctx->waitq, fy_sprintfa("[question '%s' ",
						       target)))
		return FYAI_WAIT_FOR_QUESTION;
	if (fyai_agents_parent_ask_pending(ctx, target) ||
	    fyai_event_pending_prefix(ctx->waitq, fy_sprintfa("[ask_parent '%s' ",
						       target)))
		return FYAI_WAIT_FOR_PARENT_ASK;
	if (fyai_agents_message_pending(ctx, target) ||
	    fyai_event_pending_prefix(ctx->waitq, fy_sprintfa("[agent_message '%s' ",
						       target)))
		return FYAI_WAIT_FOR_AGENT_MESSAGE;
	if (fyai_mcp_source_known(ctx->mcp, target) ||
	    fyai_event_pending_prefix(ctx->waitq, fy_sprintfa("[event '%s/",
						       target)))
		return FYAI_WAIT_FOR_SOURCE;
	return FYAI_WAIT_FOR_NONE;
}

/* Join the reports that a wait collected, each one as its own paragraph. */
static char *fyai_waiter_report(const struct fyai_waiter *w)
{
	struct fyai_buf out = {0}, pending = {0};
	const char *sep = "";
	size_t i;

	for (i = 0; i < w->n; i++) {
		if (!w->items[i].text) {
			if ((pending.len && fyai_buf_append(&pending, ", ")) ||
			    fyai_buf_append(&pending, "'") ||
			    fyai_buf_append(&pending, w->items[i].name) ||
			    fyai_buf_append(&pending, "'"))
				goto fail;
			continue;
		}
		if (fyai_buf_append(&out, sep) ||
		    fyai_buf_append(&out, w->items[i].text))
			goto fail;
		sep = "\n\n";
	}
	if (pending.len) {
		if (fyai_buf_append(&out, sep) ||
		    fyai_buf_append(&out, w->kind == FYAI_WAITER_POLL ?
				fy_sprintfa("[still running: %s]", pending.data) :
				fy_sprintfa("[still waiting for %s after %.3g seconds]",
					    pending.data, w->seconds)))
			goto fail;
	}
	free(pending.data);
	return out.data ? out.data : strdup("");
fail:
	free(pending.data);
	free(out.data);
	return NULL;
}

/* Look at the targets of one waiter; finish it when its condition holds. */
/*
 * A plain wait ends at its time, on an interrupt, or when an event waits for
 * the model: a background task that ended must not leave the turn asleep.
 */
static void fyai_waiter_poll_sleep(struct fyai_waiter *w)
{
	struct fyai_ctx *ctx = fyai_waiter_ctx(w);
	const char *text;

	w->ok = true;
	if (fyai_interrupt_pending(ctx)) {
		text = fy_sprintfa("[wait interrupted after less than %.3g "
				   "seconds]", w->seconds);
		w->ok = false;
	} else if (w->kind == FYAI_WAITER_SLEEP_EVENT &&
		   fyai_event_pending_prefix(ctx->waitq, "[")) {
		text = "[wait ended early: an event arrived]";
	} else if (fyai_event_now_ms() >= w->deadline) {
		text = fy_sprintfa("[waited %.3g seconds]", w->seconds);
	} else {
		return;
	}
	w->result = strdup(text);
	if (!w->result) {
		w->result = strdup("tool error: out of memory");
		w->ok = false;
	}
	w->done = true;
}

static void fyai_waiter_poll(struct fyai_waiter *w)
{
	struct fyai_ctx *ctx = fyai_waiter_ctx(w);
	size_t i, ended = 0;

	if (w->done)
		return;
	if (w->kind == FYAI_WAITER_SLEEP || w->kind == FYAI_WAITER_SLEEP_EVENT) {
		fyai_waiter_poll_sleep(w);
		return;
	}
	for (i = 0; i < w->n; i++) {
		struct fyai_wait_for_item *it = &w->items[i];

		if (!it->text)
			it->text = fyai_wait_for_check(ctx, it);
		if (!it->text && !fyai_wait_for_alive(ctx, it))
			it->text = strdup(fy_sprintfa(
				"[%s ended without a report]", it->name));
		ended += it->text != NULL;
	}
	if (!(w->kind == FYAI_WAITER_ALL ? ended == w->n : ended > 0) &&
	    fyai_event_now_ms() < w->deadline && !fyai_interrupt_pending(ctx))
		return;
	w->result = fyai_waiter_report(w);
	w->ok = w->result != NULL;
	if (!w->result)
		w->result = strdup("tool error: out of memory");
	w->done = true;
}

static bool fyai_waiters_active(const struct fyai_ctx *ctx)
{
	const struct fyai_waiter *w;

	for (w = ctx->waitq->waiters; w; w = w->next)
		if (!w->done)
			return true;
	return false;
}

/* Remove the events that waiters have read, once no waiter can still want them. */
static void fyai_waiters_purge(void *userdata)
{
	struct fyai_ctx *ctx = userdata;

	if (!fyai_waiters_active(ctx))
		fyai_events_purge_seen(ctx->waitq);
}

/*
 * Arm the one timer to the earliest deadline of the active waiters, or remove
 * it when none is active. A waiter has no other clock: events wake it through
 * fyai_waiters_kick(), and a cancelled turn cancels its group.
 */
static enum fyai_event_action fyai_waiters_timer(const struct fyai_event *ev);

static void fyai_waiters_arm(struct fyai_ctx *ctx)
{
	struct fyai_event_loop *el = fyai_ctx_loop(ctx);
	const struct fyai_waiter *w;
	fyai_event_ms_t first = -1, now = fyai_event_now_ms(), left;

	for (w = ctx->waitq->waiters; w; w = w->next) {
		if (w->done)
			continue;
		left = w->deadline - now;
		if (first < 0 || left < first)
			first = left;
	}
	if (first < 0) {
		fyai_event_source_remove(ctx->waitq->waiter_tick);
		ctx->waitq->waiter_tick = NULL;
		(void)fyai_event_defer(el, fyai_waiters_purge, ctx);
		return;
	}
	if (first < 1)
		first = 1;
	if (ctx->waitq->waiter_tick)
		(void)fyai_event_timer_rearm(ctx->waitq->waiter_tick, first, 0);
	else if (el)
		(void)fyai_event_add_timer(el, first, 0, fyai_waiters_timer, ctx,
					   &ctx->waitq->waiter_tick);
}

/* Look at every active waiter; finish those whose condition holds. */
static void fyai_waiters_poll(struct fyai_ctx *ctx)
{
	struct fyai_waiter *w, *next;
	bool was_done;

	for (w = ctx->waitq->waiters; w; w = next) {
		next = w->next;
		was_done = w->done;
		fyai_waiter_poll(w);
		if (!was_done && w->done && w->complete)
			w->complete(w->userdata);
	}
	fyai_waiters_arm(ctx);
}

static enum fyai_event_action fyai_waiters_timer(const struct fyai_event *ev)
{
	fyai_waiters_poll(ev->userdata);
	return FYAIEA_CONTINUE;
}

static void fyai_waiters_kicked(void *userdata)
{
	struct fyai_ctx *ctx = userdata;

	ctx->waitq->waiter_kick = false;
	fyai_waiters_poll(ctx);
}

void fyai_waiters_kick(struct fyai_ctx *ctx)
{
	if (!ctx || ctx->waitq->waiter_kick || !fyai_waiters_active(ctx))
		return;
	/* Many changes in one pass of the loop make one look. */
	ctx->waitq->waiter_kick = !fyai_event_defer(fyai_ctx_loop(ctx),
					     fyai_waiters_kicked, ctx);
}

static void fyai_waiter_unlink(struct fyai_waiter *w)
{
	struct fyai_waiter **pp;

	for (pp = &fyai_waiter_ctx(w)->waitq->waiters; *pp; pp = &(*pp)->next) {
		if (*pp != w)
			continue;
		*pp = w->next;
		return;
	}
}

void fyai_waiter_destroy(struct fyai_waiter *w)
{
	size_t i;

	if (!w)
		return;
	fyai_waiter_unlink(w);
	fyai_waiters_arm(fyai_waiter_ctx(w));
	for (i = 0; i < w->n; i++) {
		free(w->items[i].name);
		free(w->items[i].text);
	}
	free(w->result);
	free(w);
}

bool fyai_waiter_done(const struct fyai_waiter *w)
{
	return w && w->done;
}

char *fyai_waiter_result(struct fyai_waiter *w, bool *okp)
{
	char *result = w->result;

	*okp = w->ok;
	w->result = NULL;
	return result;
}

void fyai_waiter_cancel(struct fyai_waiter *w)
{
	if (!w || w->done)
		return;
	w->result = strdup("[wait interrupted]");
	w->ok = false;
	w->done = true;
}

bool fyai_wait_for_requested(fy_generic args)
{
	fy_generic forv = fy_get(args, "for", fy_invalid);

	return fy_is_string(forv) || fy_is_sequence(forv);
}

/* A wait without `for` holds the call in the parent; one with it is a waiter. */
bool fyai_wait_in_parent(fy_generic args)
{
	return !fyai_wait_for_requested(args);
}

/* Give the refusal @msg to the model as *errp. Always return -1. */
static int fyai_waiter_refuse(struct fyai_ctx *ctx, char **errp,
			      const char *msg)
{
	*errp = strdup(msg);
	fyai_error_check(ctx, *errp, err, "wait: could not copy the refusal");
err:
	return -1;
}

/*
 * Read the `for` arguments of a wait. A name is copied: a short string lives
 * in the generic that it was read from, which the loop variable of the list
 * replaces at each item. Return 0, or -1 with the cause in *errp.
 */
static int fyai_waiter_parse(struct fyai_waiter *w, fy_generic args,
			     char **errp)
{
	struct fyai_ctx *ctx = fyai_waiter_ctx(w);
	fy_generic forv = fy_get(args, "for", fy_invalid), item, mode;
	char *why;

	if (fy_is_string(forv)) {
		w->items[w->n].name = strdup(fy_castp(&forv, ""));
		fyai_error_check(ctx, w->items[w->n].name, oom,
				 "wait: could not copy a name");
		w->n++;
	} else {
		fy_foreach(item, forv) {
			if (w->n == FYAI_WAIT_FOR_MAX || !fy_is_string(item))
				return fyai_waiter_refuse(ctx, errp,
					fy_sprintfa("tool error: for takes up "
						    "to %d names",
						    FYAI_WAIT_FOR_MAX));
			w->items[w->n].name = strdup(fy_castp(&item, ""));
			fyai_error_check(ctx, w->items[w->n].name, oom,
					 "wait: could not copy a name");
			w->n++;
		}
	}
	if (!w->n)
		return fyai_waiter_refuse(ctx, errp,
					  "tool error: for names nothing");
	/* A poll looks once: what has ended is reported, the rest is running. */
	w->kind = fy_get(args, "poll", false) ? FYAI_WAITER_POLL :
		FYAI_WAITER_ANY;
	/* The time is a limit here, and is optional. */
	if (w->kind == FYAI_WAITER_POLL) {
		w->seconds = 0;
	} else if (fy_is_valid(fy_get(args, "seconds", fy_invalid)) ||
	    fy_is_valid(fy_get(args, "until", fy_invalid))) {
		w->seconds = fyai_wait_seconds(args, &why);
		if (w->seconds < 0) {
			fyai_waiter_refuse(ctx, errp,
				fy_sprintfa("tool error: %s", why ? why :
					    "the wait could not be read"));
			free(why);
			return -1;
		}
	} else {
		w->seconds = FYAI_WAIT_MAX_MS / 1000.0;
	}
	mode = fy_get(args, "mode", fy_invalid);
	if (fy_is_string(mode) && !fy_any_equal(mode, "any", "all"))
		return fyai_waiter_refuse(ctx, errp,
					  "tool error: mode is any or all");
	if (w->kind != FYAI_WAITER_POLL && fy_equal(mode, "all"))
		w->kind = FYAI_WAITER_ALL;
	return 0;
oom:
	return fyai_waiter_refuse(ctx, errp, "tool error: out of memory");
}

struct fyai_waiter *fyai_waiter_start(struct fyai_ctx *ctx, fy_generic args,
				      void (*complete)(void *userdata),
				      void *userdata, char **errp)
{
	struct fyai_event_loop *el;
	struct fyai_waiter *w;
	const char *original;
	char *copy;
	size_t i;

	*errp = NULL;
	w = calloc(1, sizeof(*w));
	if (!w) {
		fyai_waiter_refuse(ctx, errp, "tool error: out of memory");
		return NULL;
	}
	w->ctx = ctx;
	w->complete = complete;
	w->userdata = userdata;
	if (fyai_waiter_parse(w, args, errp))
		goto err;
	for (i = 0; i < w->n; i++) {
		original = fyai_agent_background_original_name(ctx,
			w->items[i].name);
		if (original && strcmp(original, w->items[i].name) &&
		    (fyai_agent_background_running(ctx, original) ||
		     fyai_event_pending_prefix(ctx->waitq,
			fy_sprintfa("[agent '%s' ", original)))) {
			copy = strdup(original);
			if (!copy) {
				fyai_waiter_refuse(ctx, errp,
					"tool error: out of memory");
				goto err;
			}
			free(w->items[i].name);
			w->items[i].name = copy;
		}
		w->items[i].kind = fyai_wait_for_resolve(ctx, w->items[i].name);
		if (w->items[i].kind == FYAI_WAIT_FOR_NONE) {
			fyai_waiter_refuse(ctx, errp, fy_sprintfa(
				"tool error: nothing named '%s' is running to "
				"wait for; use list to see what is open",
				w->items[i].name));
			goto err;
		}
	}
	el = fyai_ctx_loop(ctx);
	if (!el) {
		fyai_waiter_refuse(ctx, errp,
				   "tool error: no event loop for a wait");
		goto err;
	}
	w->deadline = fyai_event_now_ms() + (fyai_event_ms_t)(w->seconds * 1000.0);
	w->next = ctx->waitq->waiters;
	ctx->waitq->waiters = w;
	/* The condition can hold at once; the owner reads it from done. */
	fyai_waiter_poll(w);
	fyai_waiters_arm(ctx);
	return w;
err:
	for (i = 0; i < w->n; i++)
		free(w->items[i].name);
	free(w);
	return NULL;
}

/* Start a plain wait of @seconds on the loop. Return NULL with *errp set. */
static struct fyai_waiter *fyai_waiter_start_sleep(struct fyai_ctx *ctx,
						   double seconds, bool on_event,
						   void (*complete)(void *),
						   void *userdata, char **errp)
{
	struct fyai_waiter *w;

	*errp = NULL;
	w = calloc(1, sizeof(*w));
	if (!w) {
		fyai_waiter_refuse(ctx, errp, "tool error: out of memory");
		return NULL;
	}
	w->ctx = ctx;
	w->complete = complete;
	w->userdata = userdata;
	w->kind = on_event ? FYAI_WAITER_SLEEP_EVENT : FYAI_WAITER_SLEEP;
	w->seconds = seconds;
	w->deadline = fyai_event_now_ms() + (fyai_event_ms_t)(seconds * 1000.0);
	w->next = ctx->waitq->waiters;
	ctx->waitq->waiters = w;
	fyai_waiter_poll(w);
	fyai_waiters_arm(ctx);
	return w;
}

void fyai_waiters_release(struct fyai_ctx *ctx)
{
	if (!ctx)
		return;
	if (ctx->waitq->waiter_kick)
		fyai_event_defer_cancel(fyai_ctx_loop(ctx), fyai_waiters_kicked,
					ctx);
	ctx->waitq->waiter_kick = false;
	while (ctx->waitq->waiters)
		fyai_waiter_destroy(ctx->waitq->waiters);
	fyai_event_source_remove(ctx->waitq->waiter_tick);
	ctx->waitq->waiter_tick = NULL;
}

/* Drop the waiters of the parent in a forked child, without ending them. */
void fyai_waiters_abandon(struct fyai_ctx *ctx)
{
	if (!ctx)
		return;
	ctx->waitq->waiters = NULL;
	ctx->waitq->waiter_tick = NULL;
	ctx->waitq->waiter_kick = false;
}

/*
 * Hold the turn until the wait ends, on the event loop. Only a call that no
 * group runs asks for this; a group holds the waiter and goes on.
 */
static void fyai_wait_for_sync_done(void *userdata)
{
	*(volatile bool *)userdata = true;
}

static char *fyai_wait_for_sync(struct fyai_ctx *ctx, fy_generic args,
				bool *okp)
{
	struct fyai_event_loop *el = fyai_ctx_loop(ctx);
	volatile bool finished = false;
	struct fyai_waiter *w;
	char *err, *result;

	w = fyai_waiter_start(ctx, args, fyai_wait_for_sync_done,
			      (void *)&finished, &err);
	if (!w)
		return err;
	if (!fyai_waiter_done(w) && el)
		(void)fyai_event_loop_run_until(el, &finished, -1);
	fyai_waiter_cancel(w);
	result = fyai_waiter_result(w, okp);
	fyai_waiter_destroy(w);
	return result ? result : strdup("tool error: out of memory");
}

bool fyai_wait_sleep(struct fyai_ctx *ctx, long long ms)
{
	struct fyai_event_loop *el = fyai_ctx_loop(ctx);
	volatile bool finished = false;
	struct fyai_waiter *w;
	char *err, *result;
	bool ok;

	if (ms <= 0)
		return !fyai_interrupt_pending(ctx);
	if (!el)
		return false;
	w = fyai_waiter_start_sleep(ctx, ms / 1000.0, false,
				    fyai_wait_for_sync_done,
				    (void *)&finished, &err);
	if (!w) {
		free(err);
		return false;
	}
	if (!fyai_waiter_done(w))
		(void)fyai_event_loop_run_until(el, &finished, -1);
	fyai_waiter_cancel(w);
	result = fyai_waiter_result(w, &ok);
	free(result);
	fyai_waiter_destroy(w);
	return ok;
}

fy_generic fyai_wait_tool(struct fyai_ctx *ctx, fy_generic args, bool *okp)
{
	struct fy_generic_builder *gb = ctx->transient->gb;
	struct fyai_event_loop *el;
	fy_generic reason, text;
	const char *name, *reason_text;
	double seconds;
	volatile bool finished = false;
	struct fyai_waiter *w;
	char *why;
	char *out;

	*okp = false;
	if (fyai_wait_for_requested(args))
		return fyai_tool_take_text(ctx,
					   fyai_wait_for_sync(ctx, args, okp));
	seconds = fyai_wait_seconds(args, &why);
	if (seconds < 0) {
		text = fy_stringf(gb, "tool error: %s", why ? why :
				  "the wait could not be read");
		free(why);
		return text;
	}
	if (seconds * 1000.0 > (double)FYAI_WAIT_MAX_MS)
		return fy_stringf(gb, "tool error: a wait of %.0f seconds is "
				  "longer than this program lives; wait for "
				  "less, or ask the user", seconds);

	reason = fy_get(args, "reason", fy_invalid);
	reason_text = fy_is_string(reason) ? fy_castp(&reason, "") : NULL;

	name = fy_get(args, "name", "");
	if (!fy_str_empty(name)) {
		out = fyai_wait_start(ctx->waitq, name, reason_text, seconds);
		*okp = out && strncmp(out, "tool error:", 11);
		return fyai_tool_take_text(ctx, out);
	}

	/* Wait on the event loop so UI and interrupts remain active. */
	el = fyai_ctx_loop(ctx);
	if (!el)
		return fy_value(gb, "tool error: no event loop for a wait");
	w = fyai_waiter_start_sleep(ctx, seconds, true,
				    fyai_wait_for_sync_done,
				    (void *)&finished, &why);
	if (!w)
		return fyai_tool_take_text(ctx, why);
	if (!fyai_waiter_done(w))
		(void)fyai_event_loop_run_until(el, &finished, -1);
	fyai_waiter_cancel(w);
	out = fyai_waiter_result(w, okp);
	fyai_waiter_destroy(w);
	if (!out)
		return fy_value(gb, "tool error: out of memory");
	return fyai_tool_take_text(ctx, out);
}

fy_generic fyai_time_tool(struct fyai_ctx *ctx, bool *okp)
{
	char *text = fyai_time_now_text();

	*okp = text != NULL;
	if (!text)
		return fy_value(ctx->transient->gb,
				"tool error: could not read the clock");
	return fyai_tool_take_text(ctx, text);
}

static fy_generic tool_time(struct fyai_ctx *ctx, fy_generic args, bool *okp)
{
	(void)args;
	return fyai_time_tool(ctx, okp);
}

static void tool_head_time(struct fyai_ctx *ctx, FILE *mf,
			   struct fy_generic_builder *gb, fy_generic args,
			   int preview_lines, struct fyai_md_blocks *blocks)
{
	(void)ctx;
	(void)gb;
	(void)args;
	(void)preview_lines;
	(void)blocks;
	fprintf(mf, "**time**\n\n");
}

/* What the wait is for, when the model said, and its name when it fires alone. */
static void tool_head_wait(struct fyai_ctx *ctx, FILE *mf,
			   struct fy_generic_builder *gb, fy_generic args,
			   int preview_lines, struct fyai_md_blocks *blocks)
{
	fy_generic greason = fy_get(args, "reason"), gname = fy_get(args, "name");
	fy_generic gfor;
	const char *reason = fy_castp(&greason, ""), *name = fy_castp(&gname, "");

	(void)ctx;
	(void)gb;
	(void)preview_lines;
	(void)blocks;
	fprintf(mf, "**wait**");
	gfor = fy_get(args, "for");
	if (fy_is_string(gfor) && *fy_castp(&gfor, ""))
		fprintf(mf, " for %s", fy_castp(&gfor, ""));
	if (*name)
		fprintf(mf, " [%s]", name);
	if (*reason)
		fprintf(mf, " %s", reason);
	fprintf(mf, "\n\n");
}

/* The waits and the clock belong to the parent, which has the event loop. */
const struct fyai_tool_def fyai_wait_defs[] = {
	{ .name = "time", .run = tool_time, .head = tool_head_time,
	  .flags = FYAI_TOOL_PARENT },
	{ .name = "wait", .run = fyai_wait_tool, .head = tool_head_wait,
	  .in_parent = fyai_wait_in_parent },
};
const size_t fyai_wait_defs_count = sizeof(fyai_wait_defs) /
				    sizeof(fyai_wait_defs[0]);


void fyai_waitq_abandon(struct fyai_waitq *q)
{
	fyai_waits_abandon(q);
	fyai_events_release(q);
}
