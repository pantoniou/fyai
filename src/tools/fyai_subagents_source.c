/* SPDX-License-Identifier: MIT */
/*
 * Built-in `subagents` event source: emits sub-agent lifecycle and notice
 * events in-process. Acknowledgements are no-ops; rejections log via evcore.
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
#include "fyai_subagents_source.h"

#define SUBAGENTS_SOURCE "subagents"
#define SUB_LIFECYCLE "lifecycle"
#define SUB_NOTICE "notice"
#define SUB_ID_PREFIX "subagents-"

static struct fyai_subagents_source *sub_of(const struct fyai_evcore *core)
{
	return container_of(core, struct fyai_subagents_source, ev);
}

static const char *sub_ev_name(const struct fyai_evcore *core)
{
	(void)core;
	return SUBAGENTS_SOURCE;
}

static struct fyai_ctx *sub_ev_session(struct fyai_evcore *core)
{
	return sub_of(core)->session;
}

static struct fy_generic_builder *sub_ev_transient(struct fyai_evcore *core)
{
	return fyai_ctx_transient_gb(sub_of(core)->session);
}

static struct fy_generic_builder *sub_ev_arena(struct fyai_evcore *core)
{
	return sub_of(core)->session->cfg->gb;
}

static struct fyai_diag *sub_ev_diag(struct fyai_evcore *core)
{
	return sub_of(core)->session->cfg->diag;
}

static struct fyai_cfg *sub_ev_cfg(struct fyai_evcore *core)
{
	return sub_of(core)->session->cfg;
}

static struct fyai_evcore *sub_ev_find(void *owner, const char *name)
{
	struct fyai_subagents_source *ms = owner;

	return strcmp(name, SUBAGENTS_SOURCE) ? NULL : &ms->ev;
}

/* In-process source: no external sender awaits acknowledgements. */
static void sub_ev_ack(struct fyai_evcore *core,
			   struct fy_generic_builder *gb, const char *id,
			   const char *cursor, const char *branch,
			   bool published)
{
	(void)core, (void)gb, (void)id, (void)cursor, (void)branch;
	(void)published;
}

/* fyai_evcore already logs rejections; no external peer to notify. */
static void sub_ev_reject(struct fyai_evcore *core,
			      struct fy_generic_builder *gb, fy_generic params,
			      fy_generic problems)
{
	(void)core, (void)gb, (void)params, (void)problems;
}

/* Dropped events need no notification for an in-process source. */
static void sub_ev_handled(struct fyai_evcore *core,
			       struct fy_generic_builder *gb, const char *id,
			       long long credits, const char *how)
{
	(void)core, (void)gb, (void)id, (void)credits, (void)how;
}

static void sub_ev_publish(struct fyai_evcore *core)
{
	(void)core;
}

static bool sub_ev_has_conv(struct fyai_evcore *core)
{
	(void)core;
	return false;
}

static int sub_ev_conv_sink(struct fyai_evcore *core, const char *id,
				const char *branch, const char *from,
				char *text, void (*ack)(void *, bool),
				void *ackdata, const struct fyai_event_age *age)
{
	(void)core, (void)id, (void)branch, (void)from, (void)text;
	(void)ack, (void)ackdata, (void)age;
	return 1;
}

/* Sub-agent routes only drop or wake; deliver directly without a decider. */
static void sub_ev_decide(struct fyai_evcore *core,
			      struct fy_generic_builder *gb, fy_generic rule,
			      fy_generic record, const char *cursor)
{
	(void)rule;
	fyai_evcore_deliver(core, gb, record, cursor, NULL);
}

static void sub_ev_answer_line(struct fyai_evcore *core, FILE *mf,
				   const char *kind, const char *id)
{
	(void)core, (void)mf, (void)kind, (void)id;
}

/* Return true if @name contains no header-breaking characters. */
static bool sub_name_plain(const char *name)
{
	return name && *name && !strpbrk(name, "'\n\r]");
}

/*
 * Extract string field @key from @data into *@hold and return its C string,
 * or NULL if absent. Inline strings point into *@hold; keep it in scope.
 */
static const char *sub_str(fy_generic data, const char *key, fy_generic *hold)
{
	*hold = fy_get(data, key, fy_invalid);
	return fy_is_string(*hold) ? fy_castp(hold, "") : NULL;
}

/*
 * Format canonical sub-agent event text (`[agent 'NAME' ...]`). Return NULL
 * for malformed or synthetic payloads so fyai_evcore falls back to external
 * data framing.
 */
static char *sub_ev_text(struct fyai_evcore *core,
			 struct fy_generic_builder *gb, const char *kind,
			 const char *id, fy_generic data)
{
	fy_generic hname, hstate, hreport, hask, hreason;
	const char *name = sub_str(data, "agent", &hname);
	const char *state = sub_str(data, "state", &hstate);
	const char *report = sub_str(data, "report", &hreport);
	const char *ask = sub_str(data, "ask", &hask);
	const char *reason = sub_str(data, "reason", &hreason);
	char *out = NULL;
	int rc;

	(void)core, (void)gb, (void)id;
	if (!sub_name_plain(name) || !state)
		return NULL;
	if (!strcmp(kind, SUB_LIFECYCLE)) {
		if (!strcmp(state, "finished") && report)
			rc = asprintf(&out, "[agent '%s' finished]\n%s", name,
				      report);
		else if (!strcmp(state, "failed"))
			rc = asprintf(&out, "[agent '%s' failed: %s]", name,
				      report && *report ? report :
				      "no reason was recorded");
		else if (!strcmp(state, "restarted"))
			rc = asprintf(&out, "[agent '%s' restarted: the session "
				      "was lost and it goes on from its last "
				      "stored step; a message sent to it or by "
				      "it before can be lost]", name);
		else
			return NULL;
		return rc < 0 ? NULL : out;
	}
	if (strcmp(kind, SUB_NOTICE))
		return NULL;
	if (!strcmp(state, "queued") || !strcmp(state, "not_queued"))
		rc = asprintf(&out, "[agent_message '%s' %s]", name,
			      strcmp(state, "queued") ? "not queued" : "queued");
	else if (!strcmp(state, "waiting") && sub_name_plain(ask))
		rc = asprintf(&out, "[agent '%s' is waiting for input: "
			      "ask_parent '%s']", name, ask);
	else if (!strcmp(state, "ask_not_queued"))
		rc = asprintf(&out, "[ask_parent '%s' not queued]%s%s", name,
			      reason && *reason ? "\n" : "",
			      reason && *reason ? reason : "");
	else
		return NULL;
	return rc < 0 ? NULL : out;
}

static const struct fyai_evcore_ops sub_ev_ops = {
	.durable = true,
	.noun = "built-in source",
	.text = sub_ev_text,
	.name = sub_ev_name,
	.session = sub_ev_session,
	.transient = sub_ev_transient,
	.arena = sub_ev_arena,
	.diag = sub_ev_diag,
	.cfg = sub_ev_cfg,
	.find = sub_ev_find,
	.ack = sub_ev_ack,
	.reject = sub_ev_reject,
	.handled = sub_ev_handled,
	.publish = sub_ev_publish,
	.has_conv = sub_ev_has_conv,
	.conv_sink = sub_ev_conv_sink,
	.decide = sub_ev_decide,
	.answer_line = sub_ev_answer_line,
};

/*
 * Build schemas for `lifecycle` and `notice` events. Both extract the
 * sub-agent name as principal so `subagents.events.principals` matches by name.
 */
static fy_generic sub_ev_kinds(struct fy_generic_builder *gb)
{
	fy_generic string = fy_mapping(gb, "type", "string");
	fy_generic props, schema, states, kinds;

	states = fy_sequence(gb, "finished", "failed", "restarted");
	props = fy_mapping(gb, "agent", string);
	props = fy_assoc(gb, props, "state", fy_mapping(gb, "enum", states));
	props = fy_assoc(gb, props, "report", string);
	schema = fy_mapping(gb, "type", "object");
	schema = fy_assoc(gb, schema, "required",
			  fy_sequence(gb, "agent", "state"));
	schema = fy_assoc(gb, schema, "properties", props);
	kinds = fy_mapping(gb, SUB_LIFECYCLE, fy_mapping(gb, "principal",
							 "/agent",
							 "schema", schema));

	states = fy_sequence(gb, "queued", "not_queued", "waiting",
			     "ask_not_queued");
	props = fy_mapping(gb, "agent", string);
	props = fy_assoc(gb, props, "state", fy_mapping(gb, "enum", states));
	props = fy_assoc(gb, props, "ask", string);
	props = fy_assoc(gb, props, "reason", string);
	schema = fy_mapping(gb, "type", "object");
	schema = fy_assoc(gb, schema, "required",
			  fy_sequence(gb, "agent", "state"));
	schema = fy_assoc(gb, schema, "properties", props);
	return fy_assoc(gb, kinds, SUB_NOTICE,
			fy_mapping(gb, "principal", "/agent", "schema", schema));
}

/*
 * Lazily initialize the `subagents` event core and apply `subagents.events`.
 * Invalid policy config logs a diagnostic and falls back to an empty policy.
 * Unlisted principals inherit `trust`, defaulting to "owner".
 */
struct fyai_evcore *fyai_subagents_source_core(struct fyai_ctx *ctx)
{
	struct fyai_subagents_source *ss = &ctx->jobs->subagents_src;
	fy_generic config, trust;

	if (ss->ready)
		return &ss->ev;
	ss->ready = true;
	ss->session = ctx;
	config = fy_get(fy_get(ctx->cfg->config_doc, "subagents", fy_invalid),
			"events", fy_invalid);
	fyai_evcore_init(&ss->ev, &sub_ev_ops, ss);
	ss->ev.kinds = sub_ev_kinds(ctx->cfg->gb);
	ss->ev.listed = true;
	if (fy_is_mapping(config) && fyai_evcore_policy(&ss->ev, config))
		(void)fyai_evcore_policy(&ss->ev, fy_map_empty);
	/* Default unlisted principals and source trust to "owner". */
	trust = fy_get(config, "trust", fy_invalid);
	ss->ev.unlisted = fy_is_string(trust) ? ss->ev.trust : "owner";
	ss->ev.trust = fy_is_string(trust) ? ss->ev.trust : "owner";
	return &ss->ev;
}

/* Emit event @kind with @data for sub-agent @name; log and continue on error. */
static void sub_send(struct fyai_ctx *ctx, const char *name, const char *kind,
		     fy_generic data)
{
	struct fyai_evcore *core = fyai_subagents_source_core(ctx);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct fyai_subagents_source *ss;
	char id[48];

	if (!core || !gb) {
		fyai_warning(ctx, "an event of the sub-agent '%s' was lost", name);
		return;
	}
	ss = sub_of(core);
	snprintf(id, sizeof(id), SUB_ID_PREFIX "%lu", ++ss->seq);
	/* Local in-process source: replenish credits directly. */
	core->credits = fyai_evcore_window(core);
	fyai_evcore_receive(core, gb, fy_mapping(gb, "kind", kind, "id", id,
						 "data", data));
}

void fyai_subagents_source_lifecycle(struct fyai_ctx *ctx, const char *name,
				     enum fyai_subagent_state state,
				     const char *text)
{
	static const char *const states[] = {
		[FYAI_SUBAGENT_FINISHED] = "finished",
		[FYAI_SUBAGENT_FAILED] = "failed",
		[FYAI_SUBAGENT_RESTARTED] = "restarted",
	};
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic data;

	if (!gb) {
		fyai_warning(ctx, "an event of the sub-agent '%s' was lost", name);
		return;
	}
	data = fy_assoc(gb, fy_mapping(gb, "agent", name), "state",
			states[state]);
	if (text && state != FYAI_SUBAGENT_RESTARTED)
		data = fy_assoc(gb, data, "report", text);
	sub_send(ctx, name, SUB_LIFECYCLE, data);
}

void fyai_subagents_source_notice(struct fyai_ctx *ctx, const char *name,
				  enum fyai_subagent_notice state,
				  const char *ask, const char *reason)
{
	static const char *const states[] = {
		[FYAI_SUBAGENT_QUEUED] = "queued",
		[FYAI_SUBAGENT_NOT_QUEUED] = "not_queued",
		[FYAI_SUBAGENT_WAITING] = "waiting",
		[FYAI_SUBAGENT_ASK_NOT_QUEUED] = "ask_not_queued",
	};
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic data;

	if (!gb) {
		fyai_warning(ctx, "an event of the sub-agent '%s' was lost", name);
		return;
	}
	data = fy_assoc(gb, fy_mapping(gb, "agent", name), "state",
			states[state]);
	if (ask)
		data = fy_assoc(gb, data, "ask", ask);
	if (reason && *reason)
		data = fy_assoc(gb, data, "reason", reason);
	sub_send(ctx, name, SUB_NOTICE, data);
}

/*
 * Release fyai_evcore internals while keeping the struct in ctx->jobs so
 * pending wait-queue ack callbacks can still resolve the core by name.
 */
void fyai_subagents_source_release(struct fyai_ctx *ctx)
{
	struct fyai_subagents_source *ss = &ctx->jobs->subagents_src;

	if (ss->ready)
		fyai_evcore_release(&ss->ev);
	ss->ready = false;
}
