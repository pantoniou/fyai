/* SPDX-License-Identifier: MIT */
/*
 * Built-in event source `agents` for incoming session and user messages.
 * Runs in-process: turn publication invokes @published so the server notifies
 * the sender, and rejections or drops return the reason string directly to
 * the caller.
 */
#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai.h"
#include "fyai_agents_source.h"
#include "fyai_config.h"
#include "fyai_evcore.h"
#include "fyai_inbox.h"
#include "fyai_app.h"

#define AGENTS_SOURCE "agents"
#define AGENTS_KIND "message"
/* Prefix for locally synthesized IDs when the server supplies none. */
#define AGENTS_ID_PREFIX "agents-"

static struct fyai_agents_source *agents_of(const struct fyai_evcore *core)
{
	return container_of(core, struct fyai_agents_source, ev);
}

static const char *agents_ev_name(const struct fyai_evcore *core)
{
	(void)core;
	return AGENTS_SOURCE;
}

static struct fyai_ctx *agents_ev_session(struct fyai_evcore *core)
{
	return agents_of(core)->session;
}

static struct fy_generic_builder *agents_ev_transient(struct fyai_evcore *core)
{
	return fyai_ctx_transient_gb(agents_of(core)->session);
}

static struct fy_generic_builder *agents_ev_arena(struct fyai_evcore *core)
{
	return agents_of(core)->session->cfg->gb;
}

static struct fyai_diag *agents_ev_diag(struct fyai_evcore *core)
{
	return agents_of(core)->session->cfg->diag;
}

static struct fyai_cfg *agents_ev_cfg(struct fyai_evcore *core)
{
	return agents_of(core)->session->cfg;
}

static struct fyai_evcore *agents_ev_find(void *owner, const char *name)
{
	struct fyai_agents_source *as = owner;

	return strcmp(name, AGENTS_SOURCE) ? NULL : &as->ev;
}

/* Notify the server that the turn containing message @id is published. */
static void agents_ev_ack(struct fyai_evcore *core,
			  struct fy_generic_builder *gb, const char *id,
			  const char *cursor, const char *branch, bool published)
{
	struct fyai_agents_source *as = agents_of(core);

	(void)gb, (void)cursor, (void)branch;
	if (published && as->published &&
	    strncmp(id, AGENTS_ID_PREFIX, strlen(AGENTS_ID_PREFIX)))
		as->published(as->data, id);
}

/* Notify the server that message @id expired before delivery. */
static void agents_ev_expired(struct fyai_evcore *core,
			      struct fy_generic_builder *gb, const char *id)
{
	struct fyai_agents_source *as = agents_of(core);

	(void)gb;
	if (as->expired && strncmp(id, AGENTS_ID_PREFIX, strlen(AGENTS_ID_PREFIX)))
		as->expired(as->data, id);
}

/* Format validation problems onto one line in @as->why for the sender. */
static void agents_ev_reject(struct fyai_evcore *core,
			     struct fy_generic_builder *gb, fy_generic params,
			     fy_generic problems)
{
	struct fyai_agents_source *as = agents_of(core);
	fy_generic problem;
	size_t n = 0;

	(void)gb, (void)params;
	as->why[0] = '\0';
	fy_foreach(problem, problems) {
		const char *text = fy_is_string(problem) ?
				   fy_castp(&problem, "") : "a problem";

		n += snprintf(as->why + n, sizeof(as->why) - n, "%s%s",
			      n ? "; " : "", text);
		if (n >= sizeof(as->why))
			break;
	}
	if (!as->why[0])
		snprintf(as->why, sizeof(as->why), "the message was rejected");
}

/* Record that a routing rule dropped the message. */
static void agents_ev_handled(struct fyai_evcore *core,
			      struct fy_generic_builder *gb, const char *id,
			      long long credits, const char *how)
{
	(void)gb, (void)id, (void)credits, (void)how;
	agents_of(core)->dropped = true;
}

static void agents_ev_publish(struct fyai_evcore *core)
{
	(void)core;
}

static bool agents_ev_has_conv(struct fyai_evcore *core)
{
	(void)core;
	return false;
}

static int agents_ev_conv_sink(struct fyai_evcore *core, const char *id,
			       const char *branch, const char *from, char *text,
			       void (*ack)(void *, bool), void *ackdata,
			       const struct fyai_event_age *age)
{
	(void)core, (void)id, (void)branch, (void)from, (void)text;
	(void)ack, (void)ackdata, (void)age;
	return 1;
}

/* Routes for `agents` only support drop and wake; deliver immediately. */
static void agents_ev_decide(struct fyai_evcore *core,
			     struct fy_generic_builder *gb, fy_generic rule,
			     fy_generic record, const char *cursor)
{
	(void)rule;
	fyai_evcore_deliver(core, gb, record, cursor, NULL);
}

static void agents_ev_answer_line(struct fyai_evcore *core, FILE *mf,
				  const char *kind, const char *id)
{
	(void)core, (void)mf, (void)kind, (void)id;
}

/* Format a `message` event as the model-facing `[message 'FROM']` block. */
static char *agents_ev_text(struct fyai_evcore *core,
			    struct fy_generic_builder *gb, const char *kind,
			    const char *id, fy_generic data)
{
	fy_generic from = fy_get(data, "from", fy_invalid);
	fy_generic text = fy_get(data, "text", fy_invalid);
	const char *who = fy_is_string(from) ? fy_castp(&from, "") : "";
	char *out = NULL;

	(void)core, (void)gb, (void)id;
	if (strcmp(kind, AGENTS_KIND) || !fy_is_string(text))
		return NULL;
	if (asprintf(&out, "[message '%s']\n%s", *who ? who : "supervisor",
		     fy_castp(&text, "")) < 0)
		return NULL;
	return out;
}

static const struct fyai_evcore_ops agents_ev_ops = {
	.durable = true,
	.noun = "built-in source",
	.text = agents_ev_text,
	.name = agents_ev_name,
	.session = agents_ev_session,
	.transient = agents_ev_transient,
	.arena = agents_ev_arena,
	.diag = agents_ev_diag,
	.cfg = agents_ev_cfg,
	.find = agents_ev_find,
	.ack = agents_ev_ack,
	.reject = agents_ev_reject,
	.handled = agents_ev_handled,
	.expired = agents_ev_expired,
	.publish = agents_ev_publish,
	.has_conv = agents_ev_has_conv,
	.conv_sink = agents_ev_conv_sink,
	.decide = agents_ev_decide,
	.answer_line = agents_ev_answer_line,
};

/*
 * Define the `message` event kind schema. `principal` carries the
 * server-authenticated sender identity for `agents.events.principals` trust
 * checks; `from` is only the display label in the model header.
 */
static fy_generic agents_ev_kinds(struct fy_generic_builder *gb)
{
	fy_generic string = fy_mapping(gb, "type", "string");
	fy_generic props, schema;

	props = fy_mapping(gb, "principal", string);
	props = fy_assoc(gb, props, "from", string);
	props = fy_assoc(gb, props, "text", string);
	schema = fy_mapping(gb, "type", "object");
	schema = fy_assoc(gb, schema, "required",
			  fy_sequence(gb, "principal", "text"));
	schema = fy_assoc(gb, schema, "properties", props);
	return fy_mapping(gb, AGENTS_KIND, fy_mapping(gb, "principal",
						      "/principal",
						      "schema", schema));
}

/*
 * Initialize kinds and policy from `agents.events` once. Defaults to `owner`
 * trust and wake-on-all when unconfigured. Invalid policy settings emit a
 * diagnostic and fall back to an empty policy.
 */
static void agents_ready(struct fyai_agents_source *as, struct fyai_ctx *ctx)
{
	struct fy_generic_builder *arena = ctx->cfg->gb;
	fy_generic config = fy_get(fy_get(ctx->cfg->config_doc, "agents",
					  fy_invalid), "events", fy_invalid);
	fy_generic trust;

	if (as->ready)
		return;
	as->ready = true;
	as->session = ctx;
	fyai_evcore_init(&as->ev, &agents_ev_ops, as);
	as->ev.kinds = agents_ev_kinds(arena);
	as->ev.listed = true;
	if (fy_is_mapping(config) && fyai_evcore_policy(&as->ev, config))
		(void)fyai_evcore_policy(&as->ev, fy_map_empty);
	/*
	 * Unlisted senders inherit the source trust level (defaults to
	 * "owner" unless `trust` is explicitly configured).
	 */
	trust = fy_get(config, "trust", fy_invalid);
	as->ev.unlisted = fy_is_string(trust) ? as->ev.trust : "owner";
	as->ev.trust = fy_is_string(trust) ? as->ev.trust : "owner";
}

struct fyai_evcore *fyai_agents_source_core(struct fyai_agents_source *as,
					    struct fyai_ctx *ctx)
{
	agents_ready(as, ctx);
	return &as->ev;
}

const char *fyai_agents_source_message(struct fyai_agents_source *as,
				       struct fyai_ctx *ctx,
				       const char *principal, const char *from,
				       const char *text, const char *id,
				       void (*published)(void *, const char *),
				       void (*expired)(void *, const char *),
				       void *data)
{
	struct fy_generic_builder *gb;
	fy_generic body;
	char made[48];

	agents_ready(as, ctx);
	gb = fyai_ctx_transient_gb(ctx);
	if (!gb)
		return "cannot queue the message";
	if (!id) {
		snprintf(made, sizeof(made), AGENTS_ID_PREFIX "%lu", ++as->seq);
		id = made;
	}
	body = fy_mapping(gb, "principal", principal, "text", text);
	body = fy_assoc(gb, body, "from", from);
	as->published = published;
	as->expired = expired;
	as->data = data;
	as->why[0] = '\0';
	as->dropped = false;
	/* Replenish local credits; flow control is not applied in-process. */
	as->ev.credits = FYAI_EVCORE_CREDITS;
	fyai_evcore_receive(&as->ev, gb, fy_mapping(gb, "kind", AGENTS_KIND,
						    "id", id, "data", body));
	if (as->why[0])
		return as->why;
	if (as->dropped)
		return "dropped by a route of agents.events";
	/*
	 * Flush the inbox commit before acknowledging acceptance so the
	 * message is durable before the sender is notified.
	 */
	(void)fyai_inbox_flush(ctx);
	return NULL;
}

void fyai_agents_source_release(struct fyai_agents_source *as)
{
	if (as->ready)
		fyai_evcore_release(&as->ev);
	as->ready = false;
}
