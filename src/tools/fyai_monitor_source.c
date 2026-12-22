/* SPDX-License-Identifier: MIT */
/*
 * Built-in `monitor` event source: emits monitor output and lifecycle events
 * in-process. Acknowledgements are no-ops; rejections log via fyai_evcore.
 */
#define FYAI_MODULE FYAIEM_TOOLS
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai.h"
#include "fyai_app.h"
#include "fyai_config.h"
#include "fyai_evcore.h"
#include "fyai_jobs.h"
#include "fyai_monitor_source.h"

#define MONITOR_SOURCE "monitor"
#define MONITOR_LINES "lines"
#define MONITOR_ENDED "ended"
#define MONITOR_RESTARTED "restarted"
#define MONITOR_ID_PREFIX "monitor-"

static struct fyai_monitor_source *monitor_of(const struct fyai_evcore *core)
{
	return container_of(core, struct fyai_monitor_source, ev);
}

static const char *monitor_ev_name(const struct fyai_evcore *core)
{
	(void)core;
	return MONITOR_SOURCE;
}

static struct fyai_ctx *monitor_ev_session(struct fyai_evcore *core)
{
	return monitor_of(core)->session;
}

static struct fy_generic_builder *monitor_ev_transient(struct fyai_evcore *core)
{
	return fyai_ctx_transient_gb(monitor_of(core)->session);
}

static struct fy_generic_builder *monitor_ev_arena(struct fyai_evcore *core)
{
	return monitor_of(core)->session->cfg->gb;
}

static struct fyai_diag *monitor_ev_diag(struct fyai_evcore *core)
{
	return monitor_of(core)->session->cfg->diag;
}

static struct fyai_cfg *monitor_ev_cfg(struct fyai_evcore *core)
{
	return monitor_of(core)->session->cfg;
}

static struct fyai_evcore *monitor_ev_find(void *owner, const char *name)
{
	struct fyai_monitor_source *ms = owner;

	return strcmp(name, MONITOR_SOURCE) ? NULL : &ms->ev;
}

/* In-process source: no external sender awaits acknowledgements. */
static void monitor_ev_ack(struct fyai_evcore *core,
			   struct fy_generic_builder *gb, const char *id,
			   const char *cursor, const char *branch,
			   bool published)
{
	(void)core, (void)gb, (void)id, (void)cursor, (void)branch;
	(void)published;
}

/* fyai_evcore already logs rejections; no external peer to notify. */
static void monitor_ev_reject(struct fyai_evcore *core,
			      struct fy_generic_builder *gb, fy_generic params,
			      fy_generic problems)
{
	(void)core, (void)gb, (void)params, (void)problems;
}

/* Dropped events need no notification for an in-process source. */
static void monitor_ev_handled(struct fyai_evcore *core,
			       struct fy_generic_builder *gb, const char *id,
			       long long credits, const char *how)
{
	(void)core, (void)gb, (void)id, (void)credits, (void)how;
}

static void monitor_ev_publish(struct fyai_evcore *core)
{
	(void)core;
}

static bool monitor_ev_has_conv(struct fyai_evcore *core)
{
	(void)core;
	return false;
}

static int monitor_ev_conv_sink(struct fyai_evcore *core, const char *id,
				const char *branch, const char *from,
				char *text, void (*ack)(void *, bool),
				void *ackdata, const struct fyai_event_age *age)
{
	(void)core, (void)id, (void)branch, (void)from, (void)text;
	(void)ack, (void)ackdata, (void)age;
	return 1;
}

/* Monitor routes only drop or wake; deliver directly without a decider. */
static void monitor_ev_decide(struct fyai_evcore *core,
			      struct fy_generic_builder *gb, fy_generic rule,
			      fy_generic record, const char *cursor)
{
	(void)rule;
	fyai_evcore_deliver(core, gb, record, cursor, NULL);
}

static void monitor_ev_answer_line(struct fyai_evcore *core, FILE *mf,
				   const char *kind, const char *id)
{
	(void)core, (void)mf, (void)kind, (void)id;
}

/* Return true if @name contains no header-breaking characters. */
static bool monitor_name_plain(const char *name)
{
	return name && *name && !strpbrk(name, "'\n\r]");
}

/*
 * Format canonical monitor event text (`[monitor 'NAME'] ...`). Return NULL
 * for malformed or synthetic payloads so fyai_evcore falls back to external
 * data framing.
 */
static char *monitor_ev_text(struct fyai_evcore *core,
			     struct fy_generic_builder *gb, const char *kind,
			     const char *id, fy_generic data)
{
	fy_generic gname = fy_get(data, "monitor", fy_invalid);
	fy_generic glines = fy_get(data, "lines", fy_invalid);
	fy_generic gstate = fy_get(data, "state", fy_invalid);
	fy_generic gstatus = fy_get(data, "status", fy_invalid);
	const char *name = fy_is_string(gname) ? fy_castp(&gname, "") : NULL;
	const char *state;
	long long seconds = fy_get(data, "seconds", 0LL);
	long long events = fy_get(data, "events", 0LL);
	char *out = NULL;
	int rc;

	(void)core, (void)gb, (void)id;
	if (!monitor_name_plain(name))
		return NULL;
	if (!strcmp(kind, MONITOR_LINES)) {
		if (!fy_is_string(glines))
			return NULL;
		rc = asprintf(&out, "[monitor '%s'] %s", name,
			      fy_castp(&glines, ""));
		return rc < 0 ? NULL : out;
	}
	if (!strcmp(kind, MONITOR_RESTARTED)) {
		fy_generic gwhat = fy_get(data, "what", fy_invalid);
		const char *what = fy_is_string(gwhat) ? fy_castp(&gwhat, "") : "";

		if (strcmp(what, "monitor") && strcmp(what, "shell"))
			return NULL;
		rc = asprintf(&out, "[%s '%s' restarted: the session was lost and "
			      "the command ran again; its earlier output can "
			      "print again]", what, name);
		return rc < 0 ? NULL : out;
	}
	if (strcmp(kind, MONITOR_ENDED) || !fy_is_string(gstate))
		return NULL;
	state = fy_castp(&gstate, "");
	if (!strcmp(state, "ended"))
		rc = asprintf(&out, "[monitor '%s' ended]", name);
	else if (!strcmp(state, "failed"))
		rc = asprintf(&out, "[monitor '%s' ended with a failure]", name);
	else if (!strcmp(state, "limit"))
		rc = asprintf(&out, "[monitor '%s' ended: its time limit of "
			      "%lld seconds passed; start it again to go on]",
			      name, seconds);
	else if (!strcmp(state, "stopped"))
		rc = asprintf(&out, "[monitor '%s' stopped: more than %lld "
			      "events; start it again with a narrower filter]",
			      name, events);
	else if (!strcmp(state, "killed"))
		rc = asprintf(&out, "[monitor '%s' stopped by the user]", name);
	else if (!strcmp(state, "shell") && fy_is_string(gstatus) &&
		 monitor_name_plain(fy_castp(&gstatus, "")))
		rc = asprintf(&out, "[shell '%s' ended: %s]", name,
			      fy_castp(&gstatus, ""));
	else
		return NULL;
	return rc < 0 ? NULL : out;
}

static const struct fyai_evcore_ops monitor_ev_ops = {
	.durable = true,
	.noun = "built-in source",
	.text = monitor_ev_text,
	.name = monitor_ev_name,
	.session = monitor_ev_session,
	.transient = monitor_ev_transient,
	.arena = monitor_ev_arena,
	.diag = monitor_ev_diag,
	.cfg = monitor_ev_cfg,
	.find = monitor_ev_find,
	.ack = monitor_ev_ack,
	.reject = monitor_ev_reject,
	.handled = monitor_ev_handled,
	.publish = monitor_ev_publish,
	.has_conv = monitor_ev_has_conv,
	.conv_sink = monitor_ev_conv_sink,
	.decide = monitor_ev_decide,
	.answer_line = monitor_ev_answer_line,
};

/*
 * Build schemas for `lines`, `ended`, and `restarted` events. All extract the
 * monitor name as principal so `monitor.events.principals` can match by name.
 */
static fy_generic monitor_ev_kinds(struct fy_generic_builder *gb)
{
	fy_generic string = fy_mapping(gb, "type", "string");
	fy_generic integer = fy_mapping(gb, "type", "integer");
	fy_generic props, schema, states, kinds;

	props = fy_mapping(gb, "monitor", string);
	props = fy_assoc(gb, props, "lines", string);
	schema = fy_mapping(gb, "type", "object");
	schema = fy_assoc(gb, schema, "required",
			  fy_sequence(gb, "monitor", "lines"));
	schema = fy_assoc(gb, schema, "properties", props);
	/*
	 * Mark `lines` non-durable to avoid a root commit per output burst;
	 * restarted monitors reproduce their output on recovery.
	 */
	kinds = fy_mapping(gb, MONITOR_LINES, fy_mapping(gb, "principal",
							 "/monitor",
							 "schema", schema));
	kinds = fy_assoc(gb, kinds, MONITOR_LINES,
			 fy_assoc(gb, fy_get(kinds, MONITOR_LINES, fy_invalid),
				  "durable", false));

	states = fy_sequence(gb, "ended", "failed", "limit", "stopped",
			     "shell", "killed");
	props = fy_mapping(gb, "monitor", string);
	props = fy_assoc(gb, props, "state", fy_mapping(gb, "enum", states));
	props = fy_assoc(gb, props, "seconds", integer);
	props = fy_assoc(gb, props, "events", integer);
	props = fy_assoc(gb, props, "status", string);
	schema = fy_mapping(gb, "type", "object");
	schema = fy_assoc(gb, schema, "required",
			  fy_sequence(gb, "monitor", "state"));
	schema = fy_assoc(gb, schema, "properties", props);
	kinds = fy_assoc(gb, kinds, MONITOR_ENDED,
			 fy_mapping(gb, "principal", "/monitor", "schema", schema));

	/* Emitted when a monitor or background shell restarts after recovery. */
	props = fy_mapping(gb, "monitor", string);
	props = fy_assoc(gb, props, "what", fy_mapping(gb, "enum",
				fy_sequence(gb, "monitor", "shell")));
	schema = fy_mapping(gb, "type", "object");
	schema = fy_assoc(gb, schema, "required",
			  fy_sequence(gb, "monitor", "what"));
	schema = fy_assoc(gb, schema, "properties", props);
	return fy_assoc(gb, kinds, MONITOR_RESTARTED,
			fy_mapping(gb, "principal", "/monitor", "schema", schema));
}

/*
 * Lazily initialize the `monitor` event core and apply `monitor.events`.
 * Invalid policy config logs a diagnostic and falls back to an empty policy.
 * Unlisted principals inherit `trust`, defaulting to "owner".
 */
struct fyai_evcore *fyai_monitor_source_core(struct fyai_ctx *ctx)
{
	struct fyai_monitor_source *ms = &ctx->jobs->monitor_src;
	fy_generic config, trust;

	if (ms->ready)
		return &ms->ev;
	ms->ready = true;
	ms->session = ctx;
	config = fy_get(fy_get(ctx->cfg->config_doc, "monitor", fy_invalid),
			"events", fy_invalid);
	fyai_evcore_init(&ms->ev, &monitor_ev_ops, ms);
	ms->ev.kinds = monitor_ev_kinds(ctx->cfg->gb);
	ms->ev.listed = true;
	if (fy_is_mapping(config) && fyai_evcore_policy(&ms->ev, config))
		(void)fyai_evcore_policy(&ms->ev, fy_map_empty);
	/* Default unlisted principals and source trust to "owner". */
	trust = fy_get(config, "trust", fy_invalid);
	ms->ev.unlisted = fy_is_string(trust) ? ms->ev.trust : "owner";
	ms->ev.trust = fy_is_string(trust) ? ms->ev.trust : "owner";
	return &ms->ev;
}

/* Emit event @kind with @data for monitor @name; log and continue on error. */
static void monitor_send(struct fyai_ctx *ctx, const char *name,
			 const char *kind, fy_generic data)
{
	struct fyai_evcore *core = fyai_monitor_source_core(ctx);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct fyai_monitor_source *ms;
	char id[48];

	if (!core || !gb) {
		fyai_warning(ctx, "an event of the monitor '%s' was lost", name);
		return;
	}
	ms = monitor_of(core);
	snprintf(id, sizeof(id), MONITOR_ID_PREFIX "%lu", ++ms->seq);
	/* Local in-process source: replenish credits directly. */
	core->credits = fyai_evcore_window(core);
	fyai_evcore_receive(core, gb, fy_mapping(gb, "kind", kind, "id", id,
						 "data", data));
}

void fyai_monitor_source_lines(struct fyai_ctx *ctx, const char *name,
			       const char *text)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);

	if (!gb) {
		fyai_warning(ctx, "an event of the monitor '%s' was lost", name);
		return;
	}
	monitor_send(ctx, name, MONITOR_LINES,
		     fy_assoc(gb, fy_mapping(gb, "monitor", name), "lines",
			      text));
}

void fyai_monitor_source_ended(struct fyai_ctx *ctx, const char *name,
			       enum fyai_monitor_end how, long long seconds,
			       long long events, const char *status)
{
	static const char *const states[] = {
		[FYAI_MONITOR_ENDED] = "ended",
		[FYAI_MONITOR_FAILED] = "failed",
		[FYAI_MONITOR_LIMIT] = "limit",
		[FYAI_MONITOR_STOPPED] = "stopped",
		[FYAI_MONITOR_SHELL] = "shell",
		[FYAI_MONITOR_KILLED] = "killed",
	};
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic data;

	if (!gb) {
		fyai_warning(ctx, "an event of the monitor '%s' was lost", name);
		return;
	}
	data = fy_assoc(gb, fy_mapping(gb, "monitor", name), "state",
			states[how]);
	if (how == FYAI_MONITOR_LIMIT)
		data = fy_assoc(gb, data, "seconds", seconds);
	if (how == FYAI_MONITOR_STOPPED)
		data = fy_assoc(gb, data, "events", events);
	if (how == FYAI_MONITOR_SHELL && status)
		data = fy_assoc(gb, data, "status", status);
	monitor_send(ctx, name, MONITOR_ENDED, data);
}

void fyai_monitor_source_restarted(struct fyai_ctx *ctx, const char *name,
				   const char *what)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);

	if (!gb) {
		fyai_warning(ctx, "an event of the monitor '%s' was lost", name);
		return;
	}
	monitor_send(ctx, name, MONITOR_RESTARTED,
		     fy_assoc(gb, fy_mapping(gb, "monitor", name), "what", what));
}

/*
 * Release fyai_evcore internals while keeping the struct in ctx->jobs so
 * pending wait-queue ack callbacks can still resolve the core by name.
 */
void fyai_monitor_source_release(struct fyai_ctx *ctx)
{
	struct fyai_monitor_source *ms = &ctx->jobs->monitor_src;

	if (ms->ready)
		fyai_evcore_release(&ms->ev);
	ms->ready = false;
}
