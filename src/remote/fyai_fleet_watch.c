/* SPDX-License-Identifier: MIT */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fyai.h"
#include "fyai_app.h"
#include "fyai_buf.h"
#include "fyai_config.h"
#include "fyai_evcore.h"
#include "fyai_fleet.h"
#include "fyai_fleet_ops.h"
#include "fyai_fleet_watch.h"
#include "fyai_jsonrpc.h"
#include "fyai_markdown.h"
#include "fyai_remote.h"
#include "fyai_uimodel.h"
#include "fyai_wait.h"
#include "fyai_waitq.h"

#define FYAI_MODULE FYAIEM_REMOTE

/* Persistent supervisor connection to a fleet member's server. */
struct fyai_fleet_watcher {
	struct fyai_fleet_watcher *next;
	struct fyai_fleet_watch *owner;
	struct fyrpc_conn *conn;
	int in, out;
	char *name;			/* PROJECT:BRANCH */
	const char *state;		/* last state reported by server */
	char *last;			/* truncated first line of reply */
	char *title;			/* branch description, or NULL */
	bool ended;			/* pending reap outside dispatch */
	bool crashed;			/* worker exited abnormally */
	int restarts;			/* crash restarts under this root */
};

/* Maximum automatic crash restarts per member under one root session. */
#define FLEET_RESTARTS_MAX	2

/* Maximum UTF-8 characters shown per member's last reply in the fleet panel. */
#define FLEET_PANEL_LAST	60

void fyai_fleet_watch_init(struct fyai_fleet_watch *fw, struct fyai_loop *loop,
			   struct fyai_waitq *waitq)
{
	memset(fw, 0, sizeof(*fw));
	fw->loop = loop;
	fw->waitq = waitq;
}

/*
 * Publish current watched members to the UI panels store under `fleet` as
 * rows of {name, state, title?, last?}, or null when fleet/panel is disabled.
 */
static void fleet_watch_panel(struct fyai_ctx *ctx)
{
	struct fy_generic_builder *gb = fyai_uimodel_begin(ctx);
	struct fyai_fleet_watcher *w;
	fy_generic rows, row;

	if (!gb)
		return;
	rows = fy_seq_empty;
	for (w = ctx->fleet->watchers; w; w = w->next) {
		row = fy_mapping(gb, "name", w->name, "state", w->state);
		if (w->title)
			row = fy_assoc(gb, row, "title", fy_value(gb, w->title));
		if (w->last)
			row = fy_assoc(gb, row, "last", fy_value(gb, w->last));
		rows = fy_append(gb, rows, row);
	}
	/* Null hides the panel when fleet/panel is false. */
	if (!fy_get(fy_get(ctx->cfg->config_doc, "fleet", fy_invalid), "panel",
		    true))
		rows = fy_null;
	if (!fy_is_valid(rows) ||
	    fyai_uimodel_set_member(ctx, FYAI_UI_PANELS, "fleet", rows) < 0)
		fyai_warning(ctx, "fleet: cannot keep the members for the display");
	fyai_uimodel_end(ctx);
}

/* Store first line of @text, truncated to FLEET_PANEL_LAST UTF-8 chars. */
static void fleet_watch_last(struct fyai_fleet_watcher *w, const char *text)
{
	size_t len = strcspn(text, "\n"), i, chars;

	for (i = chars = 0; i < len; i++)
		if (((unsigned char)text[i] & 0xc0) != 0x80 &&
		    ++chars > FLEET_PANEL_LAST)
			break;
	free(w->last);
	w->last = *text ? strndup(text, i) : NULL;
}

/* The mark of the member state @state among @marks. */
static const char *fleet_panel_mark(const char *state, const char *const *marks)
{
	if (!strcmp(state, "running"))
		return marks[FYAI_FLEET_MARK_RUNNING];
	if (!strcmp(state, "waiting"))
		return marks[FYAI_FLEET_MARK_WAITING];
	if (!strcmp(state, "idle"))
		return marks[FYAI_FLEET_MARK_IDLE];
	return marks[FYAI_FLEET_MARK_ENDED];
}

char *fyai_fleet_panel_source(fy_generic rows, const char *const *marks,
			      const char *blank, bool *blinks)
{
	struct fyai_buf out = { 0 };
	const char *name, *last, *state, *title;
	fy_generic row, gn, gl, gs, gt;
	char *esc_name, *esc_last, *esc_title;
	int rc = 0;

	if (blinks)
		*blinks = false;
	if (!fy_is_sequence(rows))
		return NULL;
	if (fy_empty(rows)) {
		if (fyai_buf_append(&out, blank ? blank : "") ||
		    fyai_buf_append(&out, "no members\n")) {
			free(out.data);
			return NULL;
		}
		return out.data;
	}
	fy_foreach(row, rows) {
		gs = fy_get(row, "state", fy_invalid);
		state = fy_castp(&gs, "?");
		if (blinks && !strcmp(state, "running"))
			*blinks = true;
		gn = fy_get(row, "name", fy_invalid);
		name = fy_castp(&gn, "");
		gl = fy_get(row, "last", fy_invalid);
		last = fy_castp(&gl, "");
		gt = fy_get(row, "title", fy_invalid);
		title = fy_castp(&gt, "");
		esc_name = markdown_ui_escape(name);
		esc_last = *last ? markdown_ui_escape(last) : NULL;
		esc_title = *title ? markdown_ui_escape(title) : NULL;
		if (!esc_name || (*last && !esc_last) || (*title && !esc_title))
			rc = -1;
		if (!rc)
			/* The rows of one paragraph, each with its mark in
			 * the gutter. */
			rc = (out.data && fyai_buf_append(&out, "\\\n")) ||
			     fyai_buf_append(&out, fleet_panel_mark(state, marks)) ||
			     (esc_title ? fyai_buf_append(&out, esc_title) ||
					  fyai_buf_append(&out, " (") ||
					  fyai_buf_append(&out, esc_name) ||
					  fyai_buf_append(&out, ")") :
					  fyai_buf_append(&out, esc_name)) ||
			     fyai_buf_append(&out, " \u00b7 ") ||
			     fyai_buf_append(&out, state) ||
			     (esc_last && (fyai_buf_append(&out, " \u2014 ") ||
					   fyai_buf_append(&out, esc_last)));
		free(esc_name);
		free(esc_last);
		free(esc_title);
		if (rc)
			break;
	}
	if (rc || fyai_buf_append(&out, "\n")) {
		free(out.data);
		return NULL;
	}
	return out.data;
}

static void fleet_watch_trace_failure(struct fyai_ctx *ctx, const char *name);

/*
 * Refresh branch titles for watched members via fyai_fleet_rows_list().
 * Titles are written asynchronously after a turn, so this is re-queried on
 * each turn completion. Errors are traced and existing titles are retained.
 */
static void fleet_watch_titles(struct fyai_ctx *ctx)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct fyai_fleet_watcher *w;
	fy_generic rows, row, title;
	const char *name;

	if (!gb || fyai_fleet_rows_list(ctx, gb, &rows)) {
		fleet_watch_trace_failure(ctx, "the titles");
		return;
	}
	fy_foreach(row, rows) {
		title = fy_get(row, "title", fy_invalid);
		if (!fy_is_string(title))
			continue;
		name = fy_sprintfa("%s:%s", fy_get(row, "project", "."),
				   fy_get(row, "branch", ""));
		for (w = ctx->fleet->watchers; w; w = w->next) {
			if (w->ended || strcmp(w->name, name))
				continue;
			free(w->title);
			w->title = strdup(fy_castp(&title, ""));
		}
	}
}

/*
 * In-process `fleet` event source: no external ack/reject peer and no
 * persisted cursor.
 */
#define FLEET_SOURCE "fleet"
#define FLEET_KIND "session_state"
#define FLEET_NOTICE "session_notice"

static struct fyai_fleet_watch *fleet_of_core(const struct fyai_evcore *core)
{
	return container_of(core, struct fyai_fleet_watch, ev);
}

static const char *fleet_ev_name(const struct fyai_evcore *core)
{
	(void)core;
	return FLEET_SOURCE;
}

static struct fyai_ctx *fleet_ev_ctx(struct fyai_evcore *core)
{
	return fyai_fleet_watch_ctx(fleet_of_core(core));
}

static struct fy_generic_builder *fleet_ev_transient(struct fyai_evcore *core)
{
	return fyai_ctx_transient_gb(fleet_ev_ctx(core));
}

static struct fy_generic_builder *fleet_ev_arena(struct fyai_evcore *core)
{
	return fleet_ev_ctx(core)->cfg->gb;
}

static struct fyai_diag *fleet_ev_diag(struct fyai_evcore *core)
{
	return fleet_ev_ctx(core)->cfg->diag;
}

static struct fyai_cfg *fleet_ev_cfg(struct fyai_evcore *core)
{
	return fleet_ev_ctx(core)->cfg;
}

static struct fyai_evcore *fleet_ev_find(void *owner, const char *name)
{
	struct fyai_fleet_watch *fw = owner;

	return strcmp(name, FLEET_SOURCE) ? NULL : &fw->ev;
}

static void fleet_ev_ack(struct fyai_evcore *core,
			 struct fy_generic_builder *gb, const char *id,
			 const char *cursor, const char *branch, bool published)
{
	(void)core, (void)gb, (void)id, (void)cursor, (void)branch;
	(void)published;
}

static void fleet_ev_reject(struct fyai_evcore *core,
			    struct fy_generic_builder *gb, fy_generic params,
			    fy_generic problems)
{
	(void)core, (void)gb, (void)params, (void)problems;
}

static void fleet_ev_handled(struct fyai_evcore *core,
			     struct fy_generic_builder *gb, const char *id,
			     long long credits, const char *how)
{
	(void)core, (void)gb, (void)id, (void)credits, (void)how;
}

static void fleet_ev_publish(struct fyai_evcore *core)
{
	(void)core;
}

static bool fleet_ev_has_conv(struct fyai_evcore *core)
{
	(void)core;
	return false;
}

static int fleet_ev_conv_sink(struct fyai_evcore *core, const char *id,
			      const char *branch, const char *from, char *text,
			      void (*ack)(void *, bool), void *ackdata,
			      const struct fyai_event_age *age)
{
	(void)core, (void)id, (void)branch, (void)from, (void)text;
	(void)ack, (void)ackdata, (void)age;
	return 1;
}

/* Fleet routes allow drop/wake only; no decider is configured. */
static void fleet_ev_decide(struct fyai_evcore *core,
			    struct fy_generic_builder *gb, fy_generic rule,
			    fy_generic record, const char *cursor)
{
	(void)rule;
	fyai_evcore_deliver(core, gb, record, cursor, NULL);
}

static void fleet_ev_answer_line(struct fyai_evcore *core, FILE *mf,
				 const char *kind, const char *id)
{
	(void)core, (void)mf, (void)kind, (void)id;
}

/* Format a member state transition or lifecycle notice for the model. */
static char *fleet_ev_text(struct fyai_evcore *core,
			   struct fy_generic_builder *gb, const char *kind,
			   const char *id, fy_generic data)
{
	fy_generic session = fy_get(data, "session", fy_invalid);
	fy_generic state = fy_get(data, "state", fy_invalid);
	fy_generic last = fy_get(data, "last", fy_invalid);
	const char *name = fy_is_string(session) ? fy_castp(&session, "") : "?";
	char *out = NULL;
	int rc;

	fy_generic reason = fy_get(data, "reason", fy_invalid);

	(void)core, (void)gb, (void)id;
	if (!strcmp(kind, FLEET_NOTICE)) {
		const char *why = fy_is_string(reason) ? fy_castp(&reason, "") : "";

		if (!strcmp(why, "root_lost"))
			rc = asprintf(&out, "[session '%s' started: the root was "
				      "lost before its task started it]", name);
		else if (!strcmp(why, "process_lost"))
			rc = asprintf(&out, "[session '%s' restarted: its process "
				      "was lost; it goes on from its last stored "
				      "step]", name);
		else if (!strcmp(why, "crashed"))
			rc = asprintf(&out, "[session '%s' restarted: its process "
				      "crashed; it goes on from its last stored "
				      "step]", name);
		else if (!strcmp(why, "queue_free"))
			rc = asprintf(&out, "[session '%s' started: a place became "
				      "free for its queued task]", name);
		else if (!strcmp(why, "queue_failed"))
			rc = asprintf(&out, "[session '%s' dropped: its queued task "
				      "could not start]", name);
		else
			return NULL;
		return rc < 0 ? NULL : out;
	}
	if (strcmp(kind, FLEET_KIND))
		return NULL;
	if (fy_equal(state, "idle"))
		rc = asprintf(&out, "[session '%s' idle]\n%s", name,
			      fy_is_string(last) ? fy_castp(&last, "") : "");
	else if (fy_equal(state, "waiting"))
		rc = asprintf(&out, "[session '%s' waiting]\nA question of "
			      "the session waits for an answer.", name);
	else
		rc = asprintf(&out, "[session '%s' %s]", name,
			      fy_equal(state, "ended") ? "ended" : "running");
	return rc < 0 ? NULL : out;
}

static const struct fyai_evcore_ops fleet_ev_ops = {
	.durable = true,
	.noun = "built-in source",
	.text = fleet_ev_text,
	.name = fleet_ev_name,
	.session = fleet_ev_ctx,
	.transient = fleet_ev_transient,
	.arena = fleet_ev_arena,
	.diag = fleet_ev_diag,
	.cfg = fleet_ev_cfg,
	.find = fleet_ev_find,
	.ack = fleet_ev_ack,
	.reject = fleet_ev_reject,
	.handled = fleet_ev_handled,
	.publish = fleet_ev_publish,
	.has_conv = fleet_ev_has_conv,
	.conv_sink = fleet_ev_conv_sink,
	.decide = fleet_ev_decide,
	.answer_line = fleet_ev_answer_line,
};

/*
 * Register `session_state` and `session_notice` schemas. Both use
 * `/session` (PROJECT:BRANCH) as principal for `fleet.events.principals`.
 */
static fy_generic fleet_ev_kinds(struct fy_generic_builder *gb)
{
	fy_generic string = fy_mapping(gb, "type", "string");
	fy_generic states = fy_sequence(gb, "running", "waiting", "idle", "ended");
	fy_generic props, schema, kinds, reasons;

	props = fy_mapping(gb, "session", string);
	props = fy_assoc(gb, props, "branch", string);
	props = fy_assoc(gb, props, "state", fy_mapping(gb, "enum", states));
	props = fy_assoc(gb, props, "last", string);
	props = fy_assoc(gb, props, "crashed", fy_mapping(gb, "type", "boolean"));
	schema = fy_mapping(gb, "type", "object");
	schema = fy_assoc(gb, schema, "required",
			  fy_sequence(gb, "session", "branch", "state"));
	schema = fy_assoc(gb, schema, "properties", props);
	kinds = fy_mapping(gb, FLEET_KIND, fy_mapping(gb, "principal", "/session",
						      "schema", schema));

	/* Fleet-originated lifecycle notices (`session_notice`). */
	states = fy_sequence(gb, "started", "restarted", "dropped");
	reasons = fy_sequence(gb, "root_lost", "process_lost", "crashed",
			      "queue_free", "queue_failed");
	props = fy_mapping(gb, "session", string);
	props = fy_assoc(gb, props, "branch", string);
	props = fy_assoc(gb, props, "state", fy_mapping(gb, "enum", states));
	props = fy_assoc(gb, props, "reason", fy_mapping(gb, "enum", reasons));
	schema = fy_mapping(gb, "type", "object");
	schema = fy_assoc(gb, schema, "required", fy_sequence(gb, "session",
							     "branch", "state",
							     "reason"));
	schema = fy_assoc(gb, schema, "properties", props);
	return fy_assoc(gb, kinds, FLEET_NOTICE,
			fy_mapping(gb, "principal", "/session", "schema", schema));
}

/*
 * Initialize `fleet` event kinds and `fleet.events` policy once. Defaults to
 * owner trust and wake-all routing when unconfigured; invalid policy config
 * is logged and falls back to empty policy.
 */
static void fleet_ev_ready(struct fyai_ctx *ctx)
{
	struct fyai_fleet_watch *fw = ctx->fleet;
	struct fy_generic_builder *arena = ctx->cfg->gb;
	fy_generic config = fy_get(fy_get(ctx->cfg->config_doc, "fleet",
					  fy_invalid), "events", fy_invalid);
	fy_generic trust;

	if (fw->ev_ready)
		return;
	fw->ev_ready = true;
	fyai_evcore_init(&fw->ev, &fleet_ev_ops, fw);
	fw->ev.kinds = fleet_ev_kinds(arena);
	fw->ev.listed = true;
	if (fy_is_mapping(config) && fyai_evcore_policy(&fw->ev, config))
		(void)fyai_evcore_policy(&fw->ev, fy_map_empty);
	/* Unlisted members inherit source default trust (owner unless set). */
	trust = fy_get(config, "trust", fy_invalid);
	fw->ev.unlisted = fy_is_string(trust) ? fw->ev.trust : "owner";
	fw->ev.trust = fy_is_string(trust) ? fw->ev.trust : "owner";
}

struct fyai_evcore *fyai_fleet_event_core(struct fyai_ctx *ctx)
{
	fleet_ev_ready(ctx);
	return &ctx->fleet->ev;
}

/*
 * Emit a `fleet` `session_state` event for member @w transitioning to @state
 * (with optional reply @last and @crashed flag).
 */
static void fleet_ev_send(struct fyai_ctx *ctx, const struct fyai_fleet_watcher *w,
			  const char *state, const char *last, bool crashed)
{
	struct fyai_fleet_watch *fw = ctx->fleet;
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	const char *branch = strchr(w->name, ':');
	fy_generic data;
	char id[48];

	fleet_ev_ready(ctx);
	if (!gb)
		return;
	data = fy_mapping(gb, "session", (const char *)w->name,
			  "branch", branch ? branch + 1 : w->name,
			  "state", state);
	if (last)
		data = fy_assoc(gb, data, "last", last);
	if (crashed)
		data = fy_assoc(gb, data, "crashed", true);
	snprintf(id, sizeof(id), "fleet-%lu", ++fw->ev_seq);
	/* Local source: replenish credit unconditionally. */
	fw->ev.credits = FYAI_EVCORE_CREDITS;
	fyai_evcore_receive(&fw->ev, gb, fy_mapping(gb, "kind", FLEET_KIND,
						    "id", id, "data", data));
}

void fyai_fleet_notice(struct fyai_ctx *ctx, const char *name,
		       enum fyai_fleet_notice what)
{
	static const struct {
		const char *state, *reason;
	} notice[] = {
		[FYAI_FLEET_STARTED_ROOT_LOST] = { "started", "root_lost" },
		[FYAI_FLEET_RESTARTED_LOST] = { "restarted", "process_lost" },
		[FYAI_FLEET_RESTARTED_CRASHED] = { "restarted", "crashed" },
		[FYAI_FLEET_STARTED_FROM_QUEUE] = { "started", "queue_free" },
		[FYAI_FLEET_DROPPED_QUEUE] = { "dropped", "queue_failed" },
	};
	struct fyai_fleet_watch *fw = ctx->fleet;
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	const char *branch = strchr(name, ':');
	fy_generic data;
	char id[48];

	fleet_ev_ready(ctx);
	if (!gb) {
		fyai_warning(ctx, "fleet: the notice about '%s' was lost", name);
		return;
	}
	data = fy_mapping(gb, "session", name, "branch",
			  branch ? branch + 1 : name);
	data = fy_assoc(gb, data, "state", notice[what].state);
	data = fy_assoc(gb, data, "reason", notice[what].reason);
	snprintf(id, sizeof(id), "fleet-%lu", ++fw->ev_seq);
	fw->ev.credits = FYAI_EVCORE_CREDITS;
	fyai_evcore_receive(&fw->ev, gb, fy_mapping(gb, "kind", FLEET_NOTICE,
						    "id", id, "data", data));
}

/* Handle a session_state frame and emit a `fleet` event when actionable. */
static void fleet_watch_frame(struct fyrpc_conn *conn, fy_generic frame,
			      void *data)
{
	struct fyai_fleet_watcher *w = data;
	struct fyai_ctx *ctx = fyai_fleet_watch_ctx(w->owner);
	fy_generic state = fy_get(frame, "state", fy_invalid);
	fy_generic last = fy_get(frame, "last", fy_invalid);

	(void)conn;
	if (!fy_equal(fy_get(frame, "type", fy_invalid), "fyai") ||
	    !fy_equal(fy_get(frame, "subtype", fy_invalid), "session_state"))
		return;
	w->state = fy_equal(state, "running") ? "running" :
		   fy_equal(state, "waiting") ? "waiting" :
		   fy_equal(state, "ended") ? "ended" : "idle";
	if (fy_is_string(last)) {
		fleet_watch_last(w, fy_castp(&last, ""));
		fleet_watch_titles(ctx);
	}
	fleet_watch_panel(ctx);
	/* Suppress idle transitions without a reply payload. */
	if (fy_equal(state, "idle") && fy_is_string(last))
		fleet_ev_send(ctx, w, "idle", fy_castp(&last, ""), false);
	else if (fy_equal(state, "waiting"))
		fleet_ev_send(ctx, w, "waiting", NULL, false);
	else if (fy_equal(state, "ended")) {
		w->ended = true;
		w->crashed = fy_get(frame, "crashed", false);
		fleet_ev_send(ctx, w, "ended", NULL, w->crashed);
	} else {
		return;
	}
	fyai_waiters_kick(ctx);
}

static void fleet_watch_closed(void *data)
{
	struct fyai_fleet_watcher *w = data;

	w->ended = true;
}

static void fleet_watcher_free(struct fyai_fleet_watcher *w)
{
	free(w->last);
	free(w->title);
	fyrpc_conn_destroy(w->conn);
	if (w->in >= 0)
		close(w->in);
	if (w->out >= 0)
		close(w->out);
	free(w->name);
	free(w);
}

int fyai_fleet_watch_add(struct fyai_ctx *ctx, const char *name)
{
	struct fyai_fleet_watch *fw = ctx->fleet;
	struct fyai_fleet_watcher *w;
	const char *branch, *state;
	char *cwd = NULL, *dir = NULL;
	bool image = false;
	int fd = -1, rc = -1;

	for (w = fw->watchers; w; w = w->next)
		if (!w->ended && !strcmp(w->name, name))
			return 0;
	w = calloc(1, sizeof(*w));
	fyai_error_check(ctx, w, out, "fleet: cannot keep the supervision of '%s'", name);
	w->in = w->out = -1;
	w->owner = fw;
	w->name = strdup(name);
	cwd = getcwd(NULL, 0);
	fyai_error_check(ctx, w->name && cwd, out, "fleet: cannot keep the name '%s'",
			 name);
	rc = fyai_fleet_name_split(cwd, name, &dir, &branch);
	fyai_error_check(ctx, !rc && dir, out,
			 "fleet: '%s' is not PROJECT:BRANCH of the fleet", name);
	rc = fyai_remote_supervisor_open(ctx, dir, branch, &fd, &image, &state);
	if (rc)
		goto out;
	rc = -1;
	w->in = fcntl(fd, F_DUPFD_CLOEXEC, 10);
	w->out = fcntl(fd, F_DUPFD_CLOEXEC, 10);
	close(fd);
	fyai_error_check(ctx, w->in >= 0 && w->out >= 0, out,
			 "fleet: cannot keep the connection to '%s': %s", name,
			 strerror(errno));
	w->conn = fyrpc_conn_stdio(fyai_jsonrpc_cfg(ctx), w->out, w->in, 0, "fleet supervisor", NULL);
	fyai_error_check(ctx, w->conn, out, "fleet: cannot open the connection to '%s'",
			 name);
	if (image)
		(void)fyrpc_conn_set_image(w->conn);
	fyrpc_conn_on_close(w->conn, fleet_watch_closed, w);
	rc = fyrpc_conn_frames(w->conn, fleet_watch_frame, w);
	fyai_error_check(ctx, !rc, out, "fleet: cannot read the connection to '%s'",
			 name);
	w->state = state;
	w->next = fw->watchers;
	fw->watchers = w;
	w = NULL;
	fleet_watch_titles(ctx);
	fleet_watch_panel(ctx);
	/* Emit waiting event immediately if already blocked on input. */
	if (!strcmp(state, "waiting")) {
		fleet_ev_send(ctx, fw->watchers, "waiting", NULL, false);
		fyai_waiters_kick(ctx);
	}
	rc = 0;
out:
	if (w)
		fleet_watcher_free(w);
	free(dir);
	free(cwd);
	return rc ? -1 : 0;
}

/* Trace and clear a non-fatal restore/restart diagnostic. */
static void fleet_watch_trace_failure(struct fyai_ctx *ctx, const char *name)
{
	char *why = fyai_diag_string(fyai_ctx_diag(ctx));

	fyai_diag_reset(fyai_ctx_diag(ctx));
	fyai_diag_tracef(fyai_ctx_diag(ctx),
			 "fleet", "'%s' not taken up: %s", name,
			 why && *why ? why : "unknown");
	free(why);
}

/* Reattach to live members and restart missing/lost members for open tasks. */
static void fleet_watch_restore_open(struct fyai_ctx *ctx)
{
	struct fy_generic_builder *gb;
	fy_generic tasks, rows, row, key, task, state;
	const char *name;

	tasks = fyai_fleet_tasks_open(ctx);
	if (fy_empty(tasks))
		return;
	gb = fyai_ctx_transient_gb(ctx);
	if (fyai_fleet_rows_list(ctx, gb, &rows)) {
		fleet_watch_trace_failure(ctx, "the fleet");
		return;
	}
	fy_foreach_key_value(key, task, tasks) {
		name = fy_gb_intern_string(gb, fy_sprintfa("%s:%s",
			fy_get(task, "project", "."), fy_get(task, "branch", "")));
		state = fy_invalid;
		fy_foreach(row, rows)
			if (!strcmp(fy_sprintfa("%s:%s", fy_get(row, "project", "."),
						fy_get(row, "branch", "")), name))
				state = fy_get(row, "state", fy_invalid);
		/*
		 * Tasks are persisted before launch; dispatch any task whose
		 * root died before starting the member.
		 */
		if (fy_is_invalid(state)) {
			if (fyai_fleet_task_dispatch(ctx, key, task)) {
				fleet_watch_trace_failure(ctx, name);
				continue;
			}
			fyai_fleet_notice(ctx, name, FYAI_FLEET_STARTED_ROOT_LOST);
			state = fy_string("running");
		}
		/* Revive members whose worker died with work in flight. */
		if (fy_equal(state, "lost")) {
			if (fyai_fleet_revive(ctx, name)) {
				fleet_watch_trace_failure(ctx, name);
				continue;
			}
			fyai_fleet_notice(ctx, name, FYAI_FLEET_RESTARTED_LOST);
			state = fy_string("running");
		}
		if (fy_any_equal(state, "idle", "running", "waiting") &&
		    fyai_fleet_watch_add(ctx, name))
			fleet_watch_trace_failure(ctx, name);
	}
}

void fyai_fleet_watch_restore(struct fyai_ctx *ctx)
{
	if (ctx->fleet->restored || !fyai_fleet_is_root(ctx))
		return;
	ctx->fleet->restored = true;
	fleet_watch_restore_open(ctx);
	/* Always publish the panel on root startup, even when empty. */
	fleet_watch_panel(ctx);
	/* Dispatch any queued tasks left over from a prior root process. */
	(void)fyai_fleet_dequeue(ctx);
}

int fyai_fleet_watch_panel_set(struct fyai_ctx *ctx, bool on)
{
	if (fyai_config_session_set(ctx, "fleet/panel", on ? fy_true : fy_false))
		return -1;
	if (fyai_fleet_is_root(ctx))
		fleet_watch_panel(ctx);
	return 0;
}

size_t fyai_fleet_watch_live(struct fyai_ctx *ctx)
{
	struct fyai_fleet_watcher *w;
	size_t n = 0;

	for (w = ctx->fleet->watchers; w; w = w->next)
		if (!w->ended)
			n++;
	return n;
}

/* True if this root has an open task referencing @name. */
static bool fleet_task_open(struct fyai_ctx *ctx, const char *name)
{
	fy_generic tasks = fyai_fleet_tasks_open(ctx), key, task;

	fy_foreach_key_value(key, task, tasks) {
		(void)key;
		if (!strcmp(fy_sprintfa("%s:%s", fy_get(task, "project", "."),
					fy_get(task, "branch", "")), name))
			return true;
	}
	return false;
}

/*
 * Restart crashed member @name, reattach supervision, and carry over the
 * incremented restart counter onto the new watcher.
 */
static void fleet_watch_restart(struct fyai_ctx *ctx, const char *name,
				int restarts)
{
	if (fyai_fleet_revive(ctx, name) || fyai_fleet_watch_add(ctx, name)) {
		fleet_watch_trace_failure(ctx, name);
		return;
	}
	if (ctx->fleet->watchers && !strcmp(ctx->fleet->watchers->name, name))
		ctx->fleet->watchers->restarts = restarts + 1;
	fyai_fleet_notice(ctx, name, FYAI_FLEET_RESTARTED_CRASHED);
	fyai_waiters_kick(ctx);
}

void fyai_fleet_watch_reap(struct fyai_ctx *ctx)
{
	struct fyai_fleet_watcher **link, *w;
	bool changed = false;
	char *again;
	int restarts;

	for (;;) {
		again = NULL;
		restarts = 0;
		link = &ctx->fleet->watchers;
		while ((w = *link)) {
			if (!w->ended) {
				link = &w->next;
				continue;
			}
			*link = w->next;
			changed = true;
			/* Restart one at a time; watch_add mutates watchers. */
			if (w->crashed && w->restarts < FLEET_RESTARTS_MAX &&
			    fleet_task_open(ctx, w->name)) {
				again = strdup(w->name);
				restarts = w->restarts;
			}
			fleet_watcher_free(w);
			if (again)
				break;
		}
		if (!again)
			break;
		fleet_watch_restart(ctx, again, restarts);
		free(again);
	}
	/* Ending a member may free a slot for queued tasks. */
	if (changed && fyai_fleet_dequeue(ctx))
		changed = true;
	if (changed)
		fleet_watch_panel(ctx);
}

void fyai_fleet_watch_cleanup(struct fyai_fleet_watch *fw)
{
	struct fyai_fleet_watcher *w;

	while ((w = fw->watchers)) {
		fw->watchers = w->next;
		fleet_watcher_free(w);
	}
	if (fw->ev_ready)
		fyai_evcore_release(&fw->ev);
	fw->ev_ready = false;
}

void fyai_fleet_watch_abandon(struct fyai_fleet_watch *fw)
{
	struct fyai_fleet_watcher *w;

	/*
	 * Close inherited fds in the forked child without touching the parent's
	 * loop registrations.
	 */
	while ((w = fw->watchers)) {
		fw->watchers = w->next;
		if (w->in >= 0)
			close(w->in);
		if (w->out >= 0)
			close(w->out);
		free(w->last);
		free(w->name);
		free(w);
	}
	fw->restored = true;
}
