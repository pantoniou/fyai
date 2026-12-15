/* SPDX-License-Identifier: MIT */
/*
 * The state of the fleet as a stream of events (fyai_fleet_stream.h).
 *
 * A project server sends each subscriber all of its live sessions whenever
 * one changes (fyai_fleet_subscribe). A frame is whole, so a lost frame
 * loses nothing. This stream alone numbers the events that it makes from the
 * difference of two views, with no gap.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "fyai.h"
#include "fyai_event.h"
#include "fyai_fleet.h"
#include "fyai_fleet_ops.h"
#include "fyai_fleet_stream.h"
#include "fyai_remote.h"

#define FYAI_MODULE FYAIEM_REMOTE

/* How often the stream reads `fleet list` with no change heard, in ms. */
#define STREAM_LIST_MS		5000

/* A subscription to the server of one project. */
struct stream_sub {
	struct stream_sub *next;
	struct fyai_fleet_stream *st;
	char *project;			/* relative to the root, `.` for it */
	struct fyai_remote_subscription *conn;
	struct fy_generic_builder *gb;	/* holds @sessions */
	fy_generic sessions;		/* the live sessions of the last frame */
	bool ended;
};

struct fyai_fleet_stream {
	struct fyai_ctx *ctx;
	fyai_fleet_stream_fn fn;
	void *data;
	char *root;
	struct stream_sub *subs;
	/* The rows of the last `fleet list`, and the rows of the last view. */
	struct fy_generic_builder *list_gb, *view_gb;
	fy_generic list, view;
	fyai_event_ms_t listed;
	bool relist;			/* read `fleet list` at the next service */
	bool changed;			/* a frame came: make the view again */
	bool started;			/* the snapshot went */
	unsigned long long seq;
};

static struct fyai_ctx *stream_ctx(const struct fyai_fleet_stream *st)
{
	return st->ctx;
}

static const char *stream_row_name(fy_generic row, char *buf, size_t size)
{
	snprintf(buf, size, "%s:%s", fy_get(row, "project", "."),
		 fy_get(row, "branch", ""));
	return buf;
}

static bool stream_live_state(fy_generic state)
{
	return fy_any_equal(state, "idle", "running", "waiting");
}

/* ---- subscriptions ---- */

/* The answer to the subscription, a frame of a change, or its end. */
static void stream_sub_frame(void *data, fy_generic frame)
{
	struct stream_sub *sub = data;
	struct fy_generic_builder *gb;

	if (fy_is_invalid(frame)) {
		sub->ended = true;
		sub->st->relist = true;
		return;
	}
	if (fy_is_valid(fy_get(frame, "type", fy_invalid)) &&
	    !fy_equal(fy_get(frame, "subtype", fy_invalid), "fleet_sessions"))
		return;
	if (!fy_is_sequence(fy_get(frame, "sessions", fy_invalid)))
		return;
	gb = fy_generic_builder_create(NULL);
	if (!gb)
		return;
	if (sub->gb)
		fy_generic_builder_destroy(sub->gb);
	sub->gb = gb;
	sub->sessions = fy_gb_internalize(gb, fy_get(frame, "sessions",
						     fy_seq_empty));
	sub->st->changed = true;
}

static void stream_sub_free(struct stream_sub *sub)
{
	fyai_remote_subscription_close(sub->conn);
	if (sub->gb)
		fy_generic_builder_destroy(sub->gb);
	free(sub->project);
	free(sub);
}

static struct stream_sub *stream_sub_of(struct fyai_fleet_stream *st,
					const char *project)
{
	struct stream_sub *sub;

	for (sub = st->subs; sub; sub = sub->next)
		if (!strcmp(sub->project, project))
			return sub;
	return NULL;
}

/* The directory of @project, in @buf. */
static const char *stream_dir(struct fyai_fleet_stream *st, const char *project,
			      char *buf, size_t size)
{
	if (!strcmp(project, "."))
		snprintf(buf, size, "%s", st->root);
	else
		snprintf(buf, size, "%s/%s", st->root, project);
	return buf;
}

/*
 * Subscribe to the server of @project when it runs one: its record of live
 * sessions is there. A project with no server is heard of at the next list.
 */
static void stream_subscribe(struct fyai_fleet_stream *st, const char *project)
{
	struct fyai_ctx *ctx = stream_ctx(st);
	struct stream_sub *sub;
	char dir[PATH_MAX], record[PATH_MAX + 64];
	struct stat sb;

	if (stream_sub_of(st, project))
		return;
	stream_dir(st, project, dir, sizeof(dir));
	snprintf(record, sizeof(record), "%s/.fyai/unix/remote.sock.live", dir);
	if (stat(record, &sb))
		return;
	sub = calloc(1, sizeof(*sub));
	if (!sub)
		return;
	sub->st = st;
	sub->project = strdup(project);
	if (!sub->project)
		goto fail;
	/* The answer comes to stream_sub_frame() before the call returns. */
	sub->conn = fyai_remote_fleet_subscribe(ctx, dir, stream_sub_frame, sub);
	if (!sub->conn)
		goto fail;
	sub->next = st->subs;
	st->subs = sub;
	st->changed = true;
	return;
fail:
	/* The server went between the record and the request: the next
	 * list tries again. */
	fyai_diag_reset(fyai_ctx_diag(ctx));
	stream_sub_free(sub);
}

/* Drop the subscriptions whose server closed them. */
static void stream_reap(struct fyai_fleet_stream *st)
{
	struct stream_sub **link = &st->subs, *sub;

	while ((sub = *link)) {
		if (!sub->ended) {
			link = &sub->next;
			continue;
		}
		*link = sub->next;
		stream_sub_free(sub);
		st->changed = true;
	}
}

/* ---- the rows ---- */

/* Read `fleet list`, and subscribe to each project that runs a server. */
static void stream_list(struct fyai_fleet_stream *st)
{
	struct fyai_ctx *ctx = stream_ctx(st);
	struct fy_generic_builder *gb;
	fy_generic rows, row;

	st->relist = false;
	st->listed = fyai_event_now_ms();
	gb = fy_generic_builder_create(NULL);
	if (!gb)
		return;
	if (fyai_fleet_rows_list(ctx, gb, &rows)) {
		/* Keep what it had: a list that fails now may not later. */
		fyai_diag_reset(fyai_ctx_diag(ctx));
		fy_generic_builder_destroy(gb);
		return;
	}
	if (st->list_gb)
		fy_generic_builder_destroy(st->list_gb);
	st->list_gb = gb;
	st->list = rows;
	st->changed = true;
	fy_foreach(row, rows)
		stream_subscribe(st, fy_get(row, "project", "."));
}

/* The live session of @branch in @sessions, or fy_invalid. */
static fy_generic stream_session(fy_generic sessions, fy_generic branch)
{
	fy_generic session;

	fy_foreach(session, sessions)
		if (fy_equal(fy_get(session, "branch", fy_invalid), branch))
			return session;
	return fy_invalid;
}

/* @row without its key @key. */
static fy_generic stream_without(struct fy_generic_builder *gb, fy_generic row,
				 const char *key)
{
	fy_generic k, v, out = fy_map_empty;

	fy_foreach_key_value(k, v, row)
		if (!fy_equal(k, key))
			out = fy_assoc(gb, out, k, v);
	return out;
}

/* @row as the live session @live says it is now. */
static fy_generic stream_patch(struct fy_generic_builder *gb, fy_generic row,
			       fy_generic live)
{
	fy_generic question = fy_get(live, "question", fy_invalid);

	row = stream_without(gb, row, "question");
	row = fy_assoc(gb, row, "state", fyai_remote_live_state(live),
		       "attached", fy_get(live, "attached", false),
		       "pid", fy_get(live, "pid", 0LL));
	if (fy_is_int(fy_get(live, "generation", fy_invalid)))
		row = fy_assoc(gb, row, "generation",
			       fy_get(live, "generation", 0LL));
	if (fy_get(live, "waiting", false) && fy_is_mapping(question))
		row = fy_assoc(gb, row, "question", question);
	return row;
}

/*
 * The rows now: the list, with the live sessions that each subscription
 * heard last. A session that a server lists and the list does not, or the
 * reverse, asks for a new list.
 */
static fy_generic stream_compose(struct fyai_fleet_stream *st,
				 struct fy_generic_builder *gb)
{
	fy_generic row, live, session, out = fy_seq_empty;
	struct stream_sub *sub;
	const char *project;
	bool found;

	fy_foreach(row, st->list) {
		project = fy_get(row, "project", ".");
		sub = stream_sub_of(st, project);
		if (!sub || sub->ended) {
			out = fy_append(gb, out, row);
			continue;
		}
		live = stream_session(sub->sessions, fy_get(row, "branch", fy_invalid));
		if (fy_is_valid(live))
			row = stream_patch(gb, row, live);
		else if (stream_live_state(fy_get(row, "state", fy_invalid)))
			st->relist = true;	/* it ended: stored or lost? */
		out = fy_append(gb, out, row);
	}
	for (sub = st->subs; sub; sub = sub->next) {
		if (sub->ended)
			continue;
		fy_foreach(session, sub->sessions) {
			found = false;
			fy_foreach(row, st->list)
				if (fy_equal(fy_get(row, "project", fy_invalid),
					     sub->project) &&
				    fy_equal(fy_get(row, "branch", fy_invalid),
					     fy_get(session, "branch", fy_invalid)))
					found = true;
			if (found)
				continue;
			/* A session that the list does not have yet. */
			st->relist = true;
			out = fy_append(gb, out, stream_patch(gb, fy_mapping(gb,
				"project", fy_value(gb, sub->project),
				"branch", fy_get(session, "branch", "")), session));
		}
	}
	return out;
}

/* The row named @name in @rows, or fy_invalid. */
static fy_generic stream_find(fy_generic rows, const char *name)
{
	char buf[2 * 256 + 2];
	fy_generic row;

	fy_foreach(row, rows)
		if (!strcmp(stream_row_name(row, buf, sizeof(buf)), name))
			return row;
	return fy_invalid;
}

static const char *stream_qid(fy_generic row)
{
	fy_generic q = fy_get(row, "question", fy_invalid);

	return fy_is_mapping(q) ? fy_get(q, "id", "") : "";
}

/* Give @fn the event @what with @fields. */
static void stream_emit(struct fyai_fleet_stream *st,
			struct fy_generic_builder *gb, const char *what,
			fy_generic row, fy_generic fields)
{
	fy_generic event;
	fy_generic k, v;

	event = fy_mapping(gb, "seq", (long long)++st->seq,
			   "time", (long long)time(NULL), "event", what);
	if (fy_is_valid(row))
		event = fy_assoc(gb, event,
			"project", fy_get(row, "project", "."),
			"branch", fy_get(row, "branch", ""),
			"name", fy_sprintfa("%s:%s", fy_get(row, "project", "."),
					    fy_get(row, "branch", "")));
	fy_foreach_key_value(k, v, fields)
		event = fy_assoc(gb, event, k, v);
	st->fn(st->data, event);
}

/* The events from the view @old to the view @new. */
static void stream_diff(struct fyai_fleet_stream *st,
			struct fy_generic_builder *gb, fy_generic old,
			fy_generic new)
{
	char buf[2 * 256 + 2];
	fy_generic row, was, q;
	const char *qa, *qb;

	fy_foreach(row, new) {
		was = stream_find(old, stream_row_name(row, buf, sizeof(buf)));
		if (fy_is_invalid(was)) {
			stream_emit(st, gb, "member.added", row,
				    fy_mapping(gb, "session", row));
			q = fy_get(row, "question", fy_invalid);
			if (fy_is_mapping(q))
				stream_emit(st, gb, "question.opened", row,
					    fy_mapping(gb, "question", q));
			continue;
		}
		if (fy_is_int(fy_get(was, "generation", fy_invalid)) &&
		    fy_is_int(fy_get(row, "generation", fy_invalid)) &&
		    fy_get(was, "generation", 0LL) != fy_get(row, "generation", 0LL))
			stream_emit(st, gb, "member.restarted", row, fy_mapping(gb,
				"generation", fy_get(row, "generation", 0LL),
				"session", row));
		qa = stream_qid(was);
		qb = stream_qid(row);
		if (*qa && strcmp(qa, qb))
			stream_emit(st, gb, "question.closed", row,
				    fy_mapping(gb, "id", qa));
		if (!fy_equal(fy_get(was, "state", fy_invalid),
			      fy_get(row, "state", fy_invalid)))
			stream_emit(st, gb, "state", row, fy_mapping(gb,
				"state", fy_get(row, "state", ""),
				"from", fy_get(was, "state", ""),
				"session", row));
		if (*qb && strcmp(qa, qb))
			stream_emit(st, gb, "question.opened", row, fy_mapping(gb,
				"question", fy_get(row, "question", fy_invalid)));
	}
	fy_foreach(row, old)
		if (fy_is_invalid(stream_find(new, stream_row_name(row, buf,
								   sizeof(buf)))))
			stream_emit(st, gb, "member.removed", row, fy_map_empty);
}

/* Make the view again, and give the events of its change. */
static void stream_update(struct fyai_fleet_stream *st)
{
	struct fy_generic_builder *gb;
	fy_generic view;

	st->changed = false;
	gb = fy_generic_builder_create(NULL);
	if (!gb)
		return;
	view = stream_compose(st, gb);
	if (!st->started) {
		st->started = true;
		stream_emit(st, gb, "snapshot", fy_invalid,
			    fy_mapping(gb, "sessions", view));
	} else
		stream_diff(st, gb, st->view, view);
	if (st->view_gb)
		fy_generic_builder_destroy(st->view_gb);
	st->view_gb = gb;
	st->view = view;
}

/* ---- the interface ---- */

struct fyai_fleet_stream *fyai_fleet_stream_open(struct fyai_ctx *ctx,
						 fyai_fleet_stream_fn fn,
						 void *data)
{
	struct fyai_fleet_stream *st;
	fy_generic row;
	char *cwd;

	st = calloc(1, sizeof(*st));
	fyai_error_check(ctx, st, err, "fleet: cannot keep the stream");
	st->ctx = ctx;
	st->fn = fn;
	st->data = data;
	st->list = st->view = fy_seq_empty;
	cwd = getcwd(NULL, 0);
	st->root = cwd ? fyai_fleet_root_of(cwd) : NULL;
	free(cwd);
	fyai_error_check(ctx, st->root, err_free,
			 "fleet: no project holds the current directory");
	/* The first list must work: a stream of nothing says so now. */
	st->list_gb = fy_generic_builder_create(NULL);
	fyai_error_check(ctx, st->list_gb, err_free, "fleet: out of memory");
	if (fyai_fleet_rows_list(ctx, st->list_gb, &st->list))
		goto err_free;
	st->listed = fyai_event_now_ms();
	fy_foreach(row, st->list)
		stream_subscribe(st, fy_get(row, "project", "."));
	stream_update(st);
	return st;
err_free:
	fyai_fleet_stream_close(st);
err:
	return NULL;
}

long long fyai_fleet_stream_service(struct fyai_fleet_stream *st)
{
	fyai_event_ms_t now;
	int rounds;

	stream_reap(st);
	/* A view can ask for a list, and a list makes the view again. */
	for (rounds = 0; rounds < 2; rounds++) {
		now = fyai_event_now_ms();
		if (st->relist || now - st->listed >= STREAM_LIST_MS)
			stream_list(st);
		if (!st->changed)
			break;
		stream_update(st);
	}
	now = fyai_event_now_ms();
	return st->listed + STREAM_LIST_MS > now ?
	       (long long)(st->listed + STREAM_LIST_MS - now) : 0;
}

void fyai_fleet_stream_refresh(struct fyai_fleet_stream *st)
{
	st->relist = true;
}

fy_generic fyai_fleet_stream_rows(struct fyai_fleet_stream *st)
{
	return st->view;
}

unsigned int fyai_fleet_stream_servers(struct fyai_fleet_stream *st)
{
	struct stream_sub *sub;
	unsigned int n = 0;

	for (sub = st->subs; sub; sub = sub->next)
		if (!sub->ended)
			n++;
	return n;
}

void fyai_fleet_stream_close(struct fyai_fleet_stream *st)
{
	struct stream_sub *sub;

	if (!st)
		return;
	while ((sub = st->subs)) {
		st->subs = sub->next;
		stream_sub_free(sub);
	}
	if (st->list_gb)
		fy_generic_builder_destroy(st->list_gb);
	if (st->view_gb)
		fy_generic_builder_destroy(st->view_gb);
	free(st->root);
	free(st);
}
