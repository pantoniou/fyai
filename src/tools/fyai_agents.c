/* SPDX-License-Identifier: MIT */
#define FYAI_MODULE FYAIEM_UNKNOWN

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "fyai_agents.h"
#include "fyai_agent.h"
#include "fyai_ask.h"
#include "fyai_branch.h"
#include "fyai_browser.h"
#include "fyai_display.h"
#include "fyai_event.h"
#include "fyai_subagents_source.h"
#include "fyai_jsonrpc.h"
#include "fyai_output.h"
#include "fyai_session.h"
#include "fyai_sink.h"
#include "fyai_storage.h"
#include "fyai_tools.h"
#include "fyai_wait.h"
#include "fyai_uistream.h"
#include "fyai_uiview.h"
#include "fyai_ui.h"
#include "fyai_pstatus.h"
#include "fyai_uimodel.h"
#include "fyai_workpane.h"

enum agent_state {
	AGENT_STARTING,
	AGENT_RUNNING,
	AGENT_WAITING,
	AGENT_FAILED,
	AGENT_INTERRUPTED,
	AGENT_COMPLETED,
	AGENT_CANCELLED,
};

/* Indexed by enum agent_state; the text is the wire and display name. */
static const char *const agent_state_names[] = {
	[AGENT_STARTING] = "starting",
	[AGENT_RUNNING] = "running",
	[AGENT_WAITING] = "waiting for input",
	[AGENT_FAILED] = "failed",
	[AGENT_INTERRUPTED] = "interrupted",
	[AGENT_COMPLETED] = "completed",
	[AGENT_CANCELLED] = "cancelled",
};

/* A line for an agent that does not run yet. */
struct agent_line {
	struct agent_line *next;
	char *branch, *text;
};

struct fyai_agents {
	struct fyai_ctx *ctx;
	struct agent_record *records;
	struct agent_forward *forwards;
	struct fyai_pstatus pst;	/* what this agent says it does (child side) */
	struct agent_question *questions, **question_tail;
	struct agent_message_ack *messages;
	struct agent_line *lines;	/* oldest first */
	struct agent_parent_ask *parent_asks;
	bool closing;
	struct fyai_event_source *timer;
	struct fytim_surface *surface;
	struct fyai_sink_band *progress;
	long long next_execution, selected, sequence;
	unsigned long generation, painted;
	bool subscribed, attached, question_presented;
	bool remote;		/* a client shows the view; this process draws none */
	/* The UI model of this agent, while its parent reads it (child side). */
	struct fyai_uistream stream;
	bool streaming;
	/* Takes the frames of the sub-agents, for the client of this run. */
	fyai_uistream_emit_fn ui_emit;
	void *ui_data;
	bool present_pending;	/* a deferred present is queued */
	char *draft;
	char *question_draft;
	char *history;
	size_t offset;
	char activity[24];
};

/* The context that this object stands on. */
static inline struct fyai_ctx *fyai_agents_ctx(const struct fyai_agents *o)
{
	return o->ctx;
}

static void agents_publish_view(struct fyai_ctx *ctx, const char *branch,
				const char *state, const char *md, bool attached);

/* Present the view that a client shows, once the loop is free again. */
static void agents_present_deferred(void *data)
{
	struct fyai_agents *a = data;

	a->present_pending = false;
	if (a->remote && !a->closing)
		fyai_agents_present(fyai_agents_ctx(a));
}

/* Notify the view when an agent changes state. */
static void agents_changed(struct fyai_agents *a)
{
	a->generation++;
	if (a->remote && !a->present_pending &&
	    !fyai_event_defer(fyai_ctx_loop(fyai_agents_ctx(a)),
			      agents_present_deferred, a))
		a->present_pending = true;
}

static struct fyai_agents *agents_get(struct fyai_ctx *ctx)
{
	struct fyai_agents *a;

	if (ctx->astate->registry)
		return ctx->astate->registry;
	a = calloc(1, sizeof(*a));
	fyai_error_check(ctx, a, err_out, "cannot allocate the agent registry");
	a->ctx = ctx;
	a->pst.progress = -1;
	a->question_tail = &a->questions;
	snprintf(a->activity, sizeof(a->activity), "running");
	ctx->astate->registry = a;
	return a;

err_out:
	return NULL;
}

struct agent_record {
	struct agent_record *next;
	struct fyrpc_conn *route;
	long long execution, parent, sequence, started;
	const char *branch, *model;
	char *source;
	enum agent_state state;
	bool subscribed;
	struct fyai_pstatus pst;	/* what the agent says it does, if anything */
	/* The mirror of the UI model of a sub-agent of this process, and
	 * whether it was asked for. */
	struct fyai_uiview *view;
	bool ui_asked;
};

struct agent_forward {
	struct agent_forward *next;
	struct fyai_ctx *ctx;
	struct fyrpc_conn *from, *to;
	struct fyrpc_request *request;
	struct fy_generic_builder *gb;
	fy_generic id;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *agent_forward_ctx(const struct agent_forward *o)
{
	return o->ctx;
}

struct agent_question {
	struct agent_question *next;
	struct fyai_ctx *ctx;	/* the context that puts it to the user */
	struct fyrpc_conn *from;
	struct fy_generic_builder *gb;
	fy_generic id, params;
	/* The replies a terminal without a page has read so far. */
	size_t cur;
	struct fyai_ask_reply replies[FYAI_ASK_FORM_MAX];
};

/* The context that this object stands on. */
static inline struct fyai_ctx *agent_question_ctx(const struct agent_question *o)
{
	return o->ctx;
}

/*
 * The acknowledgement of a message only moves forward, so a state before
 * SETTLED means that the message is outstanding. WAITING holds a message for a
 * branch that no agent has taken yet and has no request. SENT and CANCELLING
 * have one. CANCELLED settled without a report to the model.
 */
enum agent_ack_state {
	AGENT_ACK_WAITING,
	AGENT_ACK_SENT,
	AGENT_ACK_CANCELLING,
	AGENT_ACK_SETTLED,
	AGENT_ACK_CANCELLED,
};

struct agent_message_ack {
	struct agent_message_ack *next;
	struct fyai_ctx *ctx;
	struct fyrpc_request *request;
	char *name;
	char *agent;
	char *branch, *from, *text, *reply_to;
	enum agent_ack_state state;
	bool ask_parent;	/* the kind of message: a question to the parent */
};

/* The context that this object stands on. */
static inline struct fyai_ctx *agent_message_ack_ctx(const struct agent_message_ack *o)
{
	return o->ctx;
}

struct agent_parent_ask {
	struct agent_parent_ask *next;
	char *name;
	char *id;
};

static void agents_messages_admitted(struct fyai_agents *a,
				    struct agent_record *r);
static void agents_lines_flush(struct fyai_ctx *ctx, const char *branch,
			       struct agent_record *r);

/*
 * The parent reports through the context that owns the registry, and a
 * forward through the context it recorded.
 */
#define agents_error_check(_a, _cond, _label, _fmt, ...) \
	fyai_error_check(fyai_agents_ctx(_a), (_cond), _label, (_fmt) , ## __VA_ARGS__)

/* The view a zoomed agent opens in, before the work pane grants its share. */
#define AGENT_VIEW_ROWS 16
#define AGENT_VIEW_COLS 80

/* How often an agent reports its progress to its parent. */
#define AGENT_TICK_MS 250

/* Agents named in one progress band; the rest are reported as a count. */
#define AGENT_PROGRESS_SHOWN 3

/* The tail of a transcript one event carries. A subscriber is shown the end
 * of the output, so an agent that printed more sends the last of it. */
#define AGENT_SOURCE_MAX (64 * 1024)

/* An agent chain is bounded by the branch hierarchy it names, so a walk that
 * takes more hops than that has followed a cycle. */
#define AGENT_CHAIN_MAX FYAI_BRANCH_NAME_MAX

/*
 * The state of an agent as it goes over the wire, and the class the parent
 * makes of it. The wire keeps the string: a child names the work it is doing
 * and the parent presents that text. The class is what code decides on.
 */
enum agent_class {
	AGENT_CLASS_WAITING,	/* the agent wants the user */
	AGENT_CLASS_STOPPED,	/* it ended without completing */
	AGENT_CLASS_ENDED,	/* it completed or was cancelled */
	AGENT_CLASS_RUNNING,
};

/* The state that a wire name gives, or -1 when the name is unknown. */
static int agent_state_parse(const char *name)
{
	size_t i;

	for (i = 0; i < sizeof(agent_state_names) / sizeof(agent_state_names[0]); i++)
		if (!strcmp(agent_state_names[i], name))
			return (int)i;
	return -1;
}

static const char *agent_state_name(enum agent_state state)
{
	return agent_state_names[state];
}

static enum agent_class agent_state_class(enum agent_state state)
{
	switch (state) {
	case AGENT_WAITING:
		return AGENT_CLASS_WAITING;
	case AGENT_FAILED:
	case AGENT_INTERRUPTED:
		return AGENT_CLASS_STOPPED;
	case AGENT_COMPLETED:
	case AGENT_CANCELLED:
		return AGENT_CLASS_ENDED;
	default:
		return AGENT_CLASS_RUNNING;
	}
}

/* An agent is active until its state says it has stopped. */
static bool agent_active(const struct agent_record *r)
{
	enum agent_class class;

	class = agent_state_class(r->state);
	return class == AGENT_CLASS_WAITING || class == AGENT_CLASS_RUNNING;
}

/*
 * The name an agent was delegated under: the leaf of "main/agent:greeter" is
 * "greeter". NULL when @branch does not name an agent.
 */
static const char *agent_leaf_name(const char *branch)
{
	const size_t marklen = sizeof(FYAI_BRANCH_AGENT_PREFIX) - 1;
	const char *leaf;

	leaf = strrchr(branch, '/');
	if (!leaf || strncmp(leaf + 1, FYAI_BRANCH_AGENT_PREFIX, marklen))
		return NULL;
	return leaf + 1 + marklen;
}

static struct agent_record *agents_record(struct fyai_agents *a, long long id)
{
	struct agent_record *r;

	for (r = a ? a->records : NULL; r; r = r->next)
		if (r->execution == id)
			return r;
	return NULL;
}

static struct agent_record *agents_named(struct fyai_ctx *ctx, const char *name)
{
	struct agent_record *r, *found = NULL;
	const char *leaf;
	char slug[FYAI_BRANCH_COMPONENT_MAX + 1];

	if (!ctx->astate->registry || fy_str_empty(name))
		return NULL;
	fyai_branch_sanitize(name, "agent", slug, sizeof(slug));
	for (r = ctx->astate->registry->records; r; r = r->next) {
		if (!agent_active(r))
			continue;
		if (!strcmp(r->branch, name))
			return r;
		leaf = agent_leaf_name(r->branch);
		if (!leaf || (strcmp(leaf, name) && strcmp(leaf, slug)))
			continue;
		if (found)
			return NULL;
		found = r;
	}
	return found;
}

bool fyai_agents_ambiguous(struct fyai_ctx *ctx, const char *name)
{
	struct agent_record *r;
	const char *leaf;
	unsigned int matches = 0;

	if (!ctx->astate->registry || fy_str_empty(name))
		return false;
	for (r = ctx->astate->registry->records; r; r = r->next) {
		if (!agent_active(r))
			continue;
		if (!strcmp(r->branch, name))
			return false;
		leaf = agent_leaf_name(r->branch);
		if (leaf && !strcmp(leaf, name))
			matches++;
	}
	return matches > 1;
}

unsigned int fyai_agents_detail(unsigned int relative_depth)
{
	return relative_depth <= 1 ? 2 : relative_depth == 2 ? 1 : 0;
}

static void agents_forward_free(struct agent_forward *f)
{
	struct agent_forward **p;

	p = &agent_forward_ctx(f)->astate->registry->forwards;
	while (*p && *p != f)
		p = &(*p)->next;
	if (*p)
		*p = f->next;
	fyrpc_request_destroy(f->request);
	fy_generic_builder_destroy(f->gb);
	free(f);
}

static void agents_forward_done(struct fyrpc_request *req, void *user)
{
	struct agent_forward *f;
	fy_generic result, error;

	f = user;
	result = fyrpc_request_result(req);
	error = fy_invalid;
	if (!fyrpc_request_ok(req))
		error = fy_mapping(f->gb, "code", -32000LL,
			"message", "agent route disconnected");
	if (fyrpc_conn_respond(f->from, f->id, result, error))
		fyai_warning(agent_forward_ctx(f), "an agent is still waiting for its answer");
	agents_forward_free(f);
}

static int agents_forward(struct fyai_ctx *ctx, struct fyrpc_conn *from,
			  struct fyrpc_conn *to, const char *method,
			  fy_generic params, fy_generic id)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fyai_agents *a;
	struct agent_forward *f;

	a = agents_get(ctx);
	if (!a || !to || from == to)
		return -1;
	if (!fy_is_valid(id))
		return fyrpc_notify(to, method, params);
	f = calloc(1, sizeof(*f));
	fyai_error_check(ctx, f, err_out, "cannot allocate an agent route");
	/*
	 * A forward outlives the transient builder: it is settled when the
	 * far end answers, which is after this turn has released it.
	 */
	f->gb = fy_generic_builder_create(&cfg);
	if (!f->gb) {
		fyai_error(ctx, "cannot create the builder of an agent route");
		free(f);
		return -1;
	}
	f->ctx = ctx;
	f->from = from;
	f->to = to;
	f->id = fy_gb_internalize(f->gb, id);
	f->next = a->forwards;
	a->forwards = f;
	f->request = fyrpc_request_submit(to, method, params,
		fyrpc_conn_next_id(to), false, agents_forward_done, f);
	if (!f->request) {
		fyai_error(ctx, "cannot forward %s to the agent route", method);
		agents_forward_free(f);
		return -1;
	}
	fyrpc_conn_defer(from);
	return 0;

err_out:
	return -1;
}

static void agent_record_destroy(struct agent_record *r)
{
	if (!r)
		return;
	fyai_uiview_destroy(r->view);
	free(r->source);
	free(r);
}

/*
 * The status record of agent @r, from the state the registry holds. Returns
 * false when the agent has none: a cancelled agent leaves no trace to find.
 */
static bool agent_pstatus_fill(const struct agent_record *r,
			       struct fyai_pstatus *st)
{
	const char *leaf = agent_leaf_name(r->branch);

	memset(st, 0, sizeof(*st));
	st->progress = -1;
	if (leaf && *leaf)
		snprintf(st->id, sizeof(st->id), "agent/%s", leaf);
	else
		snprintf(st->id, sizeof(st->id), "agent/%lld", r->execution);
	snprintf(st->title, sizeof(st->title), "%s", leaf ? leaf : r->branch);
	snprintf(st->msg, sizeof(st->msg), "%s", agent_state_name(r->state));
	/* What the agent says of its own work wins while it is active. */
	if (agent_active(r) && r->pst.state != FYAI_PSTATUS_NONE) {
		st->state = r->pst.state;
		st->kind = r->pst.kind;
		st->progress = r->pst.progress;
		snprintf(st->msg, sizeof(st->msg), "%s", r->pst.msg);
		return true;
	}
	switch (r->state) {
	case AGENT_WAITING:
		st->state = FYAI_PSTATUS_BLOCKED;
		st->kind = FYAI_PSTATUS_QUESTION;
		return true;
	case AGENT_FAILED:
	case AGENT_INTERRUPTED:
		st->state = FYAI_PSTATUS_ERROR;
		return true;
	case AGENT_COMPLETED:
		st->state = FYAI_PSTATUS_DONE;
		return true;
	case AGENT_CANCELLED:
		return false;
	default:
		st->state = FYAI_PSTATUS_WORKING;
		return true;
	}
}

/*
 * Tell the terminal how agent @r stands. Only the root run holds the
 * terminal: an agent that delegates in turn passes its events up instead.
 */
/* Read the status an event carries into @r; whether it differs. Absent clears it. */
static bool agent_pstatus_read(struct agent_record *r, fy_generic params)
{
	struct fyai_pstatus n;

	fyai_pstatus_from_generic(fy_get(params, "pstatus", fy_null), &n);
	n.id[0] = n.title[0] = '\0';
	fyai_pstatus_normalize(&n);
	if (fyai_pstatus_same(&n, &r->pst))
		return false;
	r->pst = n;
	return true;
}

static void agents_pstatus(struct fyai_agents *a, const struct agent_record *r)
{
	struct fyai_ctx *ctx = fyai_agents_ctx(a);
	struct fyai_pstatus st;
	bool shown;

	if (ctx->astate->execution)
		return;
	shown = agent_pstatus_fill(r, &st);
	fyai_session_pstatus_child(ctx, st.id, shown ? &st : NULL);
}

static struct agent_record *agents_add(struct fyai_agents *a,
				      struct fyrpc_conn *route,
				      fy_generic params, long long execution)
{
	struct agent_record *r;
	const char *branch;

	branch = fy_get(params, "branch", "");
	agents_error_check(a, fyai_branch_name_ref_valid(branch) && execution >= 1,
			   err_out, "agent admission names no valid branch");
	r = calloc(1, sizeof(*r));
	agents_error_check(a, r, err_out, "cannot allocate an agent record");
	r->branch = fyai_ctx_keep_str(fyai_agents_ctx(a), branch);
	r->model = fyai_ctx_keep_str(fyai_agents_ctx(a), fy_get(params, "model", ""));
	if (!r->branch || !r->model) {
		agent_record_destroy(r);
		return NULL;
	}
	r->execution = execution;
	r->parent = fy_get(params, "parent", 0LL);
	r->started = fyai_event_now_ms();
	r->route = route;
	r->state = AGENT_STARTING;
	r->pst.progress = -1;
	r->next = a->records;
	a->records = r;
	agents_changed(a);
	agents_pstatus(a, r);
	return r;

err_out:
	return NULL;
}

static void agents_ui_ask(struct fyai_ctx *ctx, struct agent_record *r);

static void agents_event(struct fyai_ctx *ctx, struct fyrpc_conn *from,
			 fy_generic params)
{
	struct fyai_agents *a;
	struct agent_record *r;
	long long execution, sequence;
	fy_generic source;
	const char *name, *model, *text;
	const char *kept;
	char *copy;
	bool changed, pst_changed;
	int rc, state;

	a = agents_get(ctx);
	if (!a)
		return;
	execution = fy_get(params, "execution", 0LL);
	sequence = fy_get(params, "sequence", 0LL);
	r = agents_record(a, execution);
	if (!r && ctx->astate->execution)
		r = agents_add(a, from, params, execution);
	if (!r || r->route != from || sequence <= r->sequence || !agent_active(r))
		return;
	name = fy_get(params, "state", "running");
	state = agent_state_parse(name);
	if (state < 0) {
		fyai_warning(ctx, "agent %s reported the unknown state \"%s\"",
			     r->branch, name);
		return;
	}
	r->sequence = sequence;
	changed = r->state != (enum agent_state)state;
	r->state = state;
	pst_changed = agent_pstatus_read(r, params);
	if (changed || pst_changed)
		agents_pstatus(a, r);
	/* Running follows the admission response; the child now knows its ID. */
	if (agent_active(r))
		agents_messages_admitted(a, r);
	if (agent_active(r))
		agents_lines_flush(ctx, r->branch, r);
	agents_ui_ask(ctx, r);
	/* The item of an agent that ended leaves the work store. */
	if (!agent_active(r)) {
		fyai_uiview_destroy(r->view);
		r->view = NULL;
	}
	model = fy_get(params, "model", "");
	if (!fy_str_empty(model) && strcmp(model, r->model)) {
		kept = fyai_ctx_keep_str(ctx, model);
		fyai_error_check(ctx, kept, err_out,
				 "cannot record the model of agent %s", r->branch);
		r->model = kept;
		changed = true;
	}
	source = fy_get(params, "source", fy_invalid);
	text = fy_castp(&source, (const char *)NULL);
	if (text) {
		copy = strdup(text);
		fyai_error_check(ctx, copy, err_out,
				 "cannot record the output of agent %s", r->branch);
		free(r->source);
		r->source = copy;
	}
	agents_changed(a);
	if (ctx->astate->execution && ctx->jobs->rpc) {
		rc = fyrpc_notify(ctx->jobs->rpc, "agent/event", params);
		fyai_error_check(ctx, !rc, err_out,
				 "cannot pass on the event of agent %s", r->branch);
	}
	/* A new execution or model changes the live tile header. */
	if (r->branch)
		fyai_tool_agent_title_refresh(ctx, r->branch);
	if (changed && a->attached && a->selected == execution)
		fyai_session_banner_update(ctx);
err_out:
	fyai_ui_wake(ctx);
}

/* Tell the parent what this agent is doing. */
static int agents_publish(struct fyai_ctx *ctx, const char *state)
{
	struct fyai_agents *a;
	struct fy_generic_builder *gb;
	fy_generic params;
	const char *source, *line;
	size_t len;
	int rc;

	a = agents_get(ctx);
	gb = fyai_ctx_transient_gb(ctx);
	if (!a || !gb || !ctx->astate->execution || !ctx->jobs->rpc)
		return 0;
	params = fy_mapping(gb, "execution", ctx->astate->execution,
		"parent", ctx->astate->parent, "branch", ctx->bstate->agent_branch,
		"model", ctx->cfg->model ? ctx->cfg->model : "",
		"sequence", ++a->sequence, "state", state);
	if (a->pst.state != FYAI_PSTATUS_NONE)
		params = fy_assoc(gb, params, "pstatus",
				  fyai_pstatus_to_generic(gb, &a->pst));
	if (a->subscribed) {
		source = ctx->out->display_output ? fyai_output_markdown(ctx, &len) : NULL;
		if (source && len > AGENT_SOURCE_MAX) {
			/* Resume at a row boundary so the tail is legible. */
			line = strchr(source + len - AGENT_SOURCE_MAX, '\n');
			source = line ? line + 1 : "Output is available in the stored transcript.";
		}
		if (source)
			params = fy_assoc(gb, params, "source", source);
	}
	rc = fyrpc_notify(ctx->jobs->rpc, "agent/event", params);
	fyai_error_check(ctx, !rc, err_out, "cannot report the agent state to the parent");
	return 0;

err_out:
	return -1;
}

static enum fyai_event_action agents_tick(const struct fyai_event *event)
{
	struct fyai_ctx *ctx = event->userdata;

	if (fyrpc_conn_closed(ctx->jobs->rpc)) {
		fyai_loop_set_interrupted(ctx->loop, true);
		fyai_loop_set_terminating(ctx->loop, true);
		return FYAIEA_CONTINUE;
	}
	(void)agents_publish(ctx, fyai_loop_terminating(ctx->loop) ? "cancelled" :
			     ctx->astate->registry->activity);
	fyai_agents_present(ctx);
	return FYAIEA_CONTINUE;
}

void fyai_agents_pstatus_set(struct fyai_ctx *ctx, const struct fyai_pstatus *st)
{
	struct fyai_agents *a = ctx->astate->registry;
	struct fyai_pstatus n = { .progress = -1 };

	if (!ctx->astate->execution || !a)
		return;
	if (st)
		n = *st;
	fyai_pstatus_normalize(&n);
	n.id[0] = n.title[0] = '\0';
	if (fyai_pstatus_same(&n, &a->pst))
		return;
	a->pst = n;
	(void)agents_publish(ctx, a->activity);
}

static struct agent_record *agents_branch_record(struct fyai_ctx *ctx,
						 const char *branch);

int fyai_agents_branch_progress(struct fyai_ctx *ctx, const char *branch)
{
	struct agent_record *r = agents_branch_record(ctx, branch);

	return r && agent_active(r) ? r->pst.progress : -1;
}

bool fyai_agents_branch_pstatus_text(struct fyai_ctx *ctx, const char *branch,
				     char *buf, size_t size)
{
	struct agent_record *r = agents_branch_record(ctx, branch);
	struct fyai_pstatus st;

	if (size)
		buf[0] = '\0';
	if (!r || !agent_active(r) || r->pst.state == FYAI_PSTATUS_NONE ||
	    r->pst.state == FYAI_PSTATUS_IDLE)
		return false;
	st = r->pst;
	/* The percentage is the bar of the head, not text. */
	st.progress = -1;
	fyai_pstatus_msg_cut(&st, 40);
	return fyai_pstatus_row(buf, size, &st) > 0;
}

void fyai_agents_activity(struct fyai_ctx *ctx, const char *state)
{
	if (!ctx->astate->execution || !ctx->astate->registry)
		return;
	snprintf(ctx->astate->registry->activity, sizeof(ctx->astate->registry->activity), "%s", state);
	(void)agents_publish(ctx, state);
}

void fyai_agents_output(struct fyai_ctx *ctx)
{
	if (ctx->astate->registry && ctx->astate->registry->subscribed)
		(void)agents_publish(ctx, ctx->astate->registry->activity);
}

static int agents_question(struct fyai_ctx *ctx, struct fyrpc_conn *conn,
			   fy_generic params, fy_generic id)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fyai_agents *a;
	struct agent_question *q;

	a = agents_get(ctx);
	if (!a)
		return -1;
	q = calloc(1, sizeof(*q));
	fyai_error_check(ctx, q, err_out, "cannot allocate an agent question");
	/*
	 * A question waits for the user, which is past the turn that carried
	 * it, so it keeps the question and its answer in a builder of its own.
	 */
	q->gb = fy_generic_builder_create(&cfg);
	if (!q->gb) {
		fyai_error(ctx, "cannot create the builder of an agent question");
		free(q);
		return -1;
	}
	q->from = conn;
	q->ctx = ctx;
	q->id = fy_gb_internalize(q->gb, id);
	q->params = fy_gb_internalize(q->gb, params);
	*a->question_tail = q;
	a->question_tail = &q->next;
	fyrpc_conn_defer(conn);
	agents_changed(a);
	fyai_ui_wake(ctx);
	return 0;

err_out:
	return -1;
}

/* Whether one method was this component's to answer, and how it went. */
enum agents_served {
	AGENTS_SERVED_NO,	/* another component owns the method */
	AGENTS_SERVED_OK,
	AGENTS_SERVED_FAIL,
};

/*
 * A question from a descendant. An agent passes it to its own parent; the
 * invocation that owns the terminal puts it to the user. Nobody else can
 * answer one, so the method is left unserved.
 */
static enum agents_served agents_serve_ask(struct fyai_ctx *ctx,
					   struct fyrpc_conn *conn,
					   fy_generic params, fy_generic id)
{
	int rc;

	if (fyai_agent_delegated(ctx)) {
		fyai_error(ctx, "ask_user is only available to a user-owned agent");
		return AGENTS_SERVED_FAIL;
	}
	if (ctx->astate->execution && ctx->jobs->rpc)
		rc = agents_forward(ctx, conn, ctx->jobs->rpc, "user/ask", params, id);
	else if (fyai_ui_active(ctx) && ctx->turn->answer_next >= ctx->cfg->answer_count)
		rc = agents_question(ctx, conn, params, id);
	else
		return AGENTS_SERVED_NO;
	return rc ? AGENTS_SERVED_FAIL : AGENTS_SERVED_OK;
}

/*
 * Admit one delegated agent. An agent passes the request up: the invocation
 * holds the one registry, so the limit counts every agent of the invocation
 * and a name is active once.
 */
static enum agents_served agents_serve_admit(struct fyai_ctx *ctx,
					     struct fyai_agents *a,
					     struct fy_generic_builder *gb,
					     struct fyrpc_conn *conn,
					     fy_generic params, fy_generic id,
					     fy_generic *result)
{
	struct agent_record *r;
	const char *branch;
	int active = 0, rc;

	if (ctx->astate->execution && ctx->jobs->rpc) {
		rc = agents_forward(ctx, conn, ctx->jobs->rpc, "agent/admit", params, id);
		return rc ? AGENTS_SERVED_FAIL : AGENTS_SERVED_OK;
	}
	branch = fy_get(params, "branch", "");
	for (r = a->records; r; r = r->next) {
		if (!agent_active(r))
			continue;
		active++;
		if (!strcmp(r->branch, branch)) {
			fyai_error(ctx, "agent %s is already active", branch);
			return AGENTS_SERVED_FAIL;
		}
	}
	fyai_error_check(ctx, active < ctx->cfg->agent_max_live_agents, err_out,
			 "agent/max_live_agents (%d) reached",
			 ctx->cfg->agent_max_live_agents);
	r = agents_add(a, conn, params, ++a->next_execution);
	if (!r)
		return AGENTS_SERVED_FAIL;
	/*
	 * A client reads the model of a sub-agent of this process: the agent
	 * learns it here, so that it streams from its first step. A later
	 * request could come after a short agent ended.
	 */
	r->ui_asked = a->ui_emit && r->parent == ctx->astate->execution;
	*result = fy_mapping(gb, "execution", r->execution,
			     "ui", r->ui_asked);
	/* The execution id completes the live tile header. */
	if (r->branch)
		fyai_tool_agent_title_refresh(ctx, r->branch);
	return AGENTS_SERVED_OK;

err_out:
	return AGENTS_SERVED_FAIL;
}

/*
 * A frame of the UI model of this agent, for its parent. Only the stores that
 * a parent shows go, and of the session store only the state of the turn: the
 * rest describes the display of this process.
 */
static void agents_stream_frame(void *data, fy_generic frame)
{
	struct fyai_ctx *ctx = data;
	const char *store = fy_get(frame, "store", "");
	fy_generic root;

	if (*store && strcmp(store, "transcript") && strcmp(store, "work") &&
	    strcmp(store, "panels") && strcmp(store, "log") &&
	    strcmp(store, "session"))
		return;
	if (!strcmp(store, "session")) {
		root = fy_get(frame, "root", fy_invalid);
		frame = fy_assoc(frame, "root", fy_mapping("turn",
				 fy_get(root, "turn", fy_null)));
	}
	if (fyrpc_notify(ctx->jobs->rpc, "agent/ui",
			 fy_mapping("execution", ctx->astate->execution,
				    "frame", frame)))
		fyai_warning(ctx, "cannot send the display of the agent");
}

/* Start the stream with a snapshot, or end it. */
static int agents_stream(struct fyai_ctx *ctx, struct fyai_agents *a,
			 bool enabled)
{
	static const enum fyai_ui_store stores[] = {
		FYAI_UI_TRANSCRIPT, FYAI_UI_WORK, FYAI_UI_PANELS,
		FYAI_UI_LOG, FYAI_UI_SESSION,
	};
	size_t i;

	if (!enabled) {
		if (a->streaming)
			fyai_uistream_stop(&a->stream);
		a->streaming = false;
		return 0;
	}
	a->stream.source = ctx;
	a->stream.emit = agents_stream_frame;
	a->stream.data = ctx;
	if (!a->streaming && fyai_uistream_start(&a->stream))
		return -1;
	a->streaming = true;
	fyai_uistream_texts(&a->stream);
	for (i = 0; i < ARRAY_SIZE(stores); i++)
		fyai_uistream_store(&a->stream, stores[i]);
	return 0;
}

/* Act on a control addressed to this agent. */
static enum agents_served agents_serve_own_control(struct fyai_ctx *ctx,
						   struct fyai_agents *a,
						   struct fy_generic_builder *gb,
						   const char *action,
						   fy_generic params,
						   fy_generic *result)
{
	fy_generic input;
	const char *text;
	char *copy;
	int rc;

	if (!strcmp(action, "subscribe")) {
		a->subscribed = fy_get(params, "enabled", true);
		rc = agents_publish(ctx, a->activity);
		if (rc)
			return AGENTS_SERVED_FAIL;
	} else if (!strcmp(action, "ui")) {
		rc = agents_stream(ctx, a, fy_get(params, "enabled", true));
		if (rc)
			return AGENTS_SERVED_FAIL;
	} else if (!strcmp(action, "interrupt")) {
		/* As Escape at its prompt: the turn stops, not the agent. */
		fyai_loop_set_interrupted(ctx->loop, true);
		fyai_waiters_kick(ctx);
	} else if (!strcmp(action, "terminal-input")) {
		/* A shell that ended takes no more keys. */
		input = fy_get(params, "text", fy_invalid);
		text = fy_castp(&input, "");
		(void)fyai_tools_session_input(ctx,
				fy_get(params, "name", ""), text,
				strlen(text));
	} else if (!strcmp(action, "terminal-size")) {
		(void)fyai_tools_session_resize(ctx,
				fy_get(params, "name", ""),
				fy_get(params, "rows", 0),
				fy_get(params, "cols", 0));
	} else if (!strcmp(action, "terminal-close")) {
		(void)fyai_tools_session_close(ctx,
				fy_get(params, "name", ""), false);
	} else if (!strcmp(action, "cancel")) {
		fyai_loop_set_interrupted(ctx->loop, true);
		fyai_loop_set_terminating(ctx->loop, true);
	} else if (!strcmp(action, "input")) {
		input = fy_get(params, "text", fy_invalid);
		text = fy_castp(&input, (const char *)NULL);
		fyai_error_check(ctx, text, err_out, "agent input carries no text");
		/* The queue owns the text it is given. */
		copy = strdup(text);
		fyai_error_check(ctx, copy, err_out, "cannot queue the agent input");
		rc = fyai_event_inject(ctx->waitq, copy);
		if (rc)
			return AGENTS_SERVED_FAIL;
	} else {
		fyai_error(ctx, "unknown agent control \"%s\"", action);
		return AGENTS_SERVED_FAIL;
	}
	*result = fy_mapping(gb, "ok", true);
	return AGENTS_SERVED_OK;

err_out:
	return AGENTS_SERVED_FAIL;
}

/*
 * A control names one execution. It is this agent's own, or it belongs to a
 * descendant and travels down the route that agent was admitted on.
 */
static enum agents_served agents_serve_control(struct fyai_ctx *ctx,
					       struct fyai_agents *a,
					       struct fy_generic_builder *gb,
					       struct fyrpc_conn *conn,
					       fy_generic params, fy_generic id,
					       fy_generic *result)
{
	struct agent_record *r;
	long long execution;
	const char *action;
	int rc;

	execution = fy_get(params, "execution", 0LL);
	action = fy_get(params, "action", "");
	if (execution > 0 && execution == ctx->astate->execution)
		return agents_serve_own_control(ctx, a, gb, action, params, result);
	r = agents_record(a, execution);
	fyai_error_check(ctx, r && agent_active(r) && r->route, err_out,
			 "no live agent answers execution %lld", execution);
	rc = agents_forward(ctx, conn, r->route, "agent/control", params, id);
	return rc ? AGENTS_SERVED_FAIL : AGENTS_SERVED_OK;

err_out:
	return AGENTS_SERVED_FAIL;
}

static struct agent_parent_ask *agents_parent_ask_find(struct fyai_agents *a,
						       const char *name)
{
	struct agent_parent_ask *ask;

	for (ask = a ? a->parent_asks : NULL; ask; ask = ask->next)
		if (!strcmp(ask->name, name))
			return ask;
	return NULL;
}

static void agents_parent_ask_remove(struct fyai_agents *a,
				     struct agent_parent_ask *ask)
{
	struct agent_parent_ask **pp;

	for (pp = &a->parent_asks; *pp; pp = &(*pp)->next)
		if (*pp == ask) {
			*pp = ask->next;
			free(ask->name);
			free(ask->id);
			free(ask);
			return;
		}
}

static struct agent_parent_ask *agents_parent_ask_reply(struct fyai_agents *a,
							 const char *reply_to)
{
	struct agent_parent_ask *ask;

	for (ask = a->parent_asks; ask; ask = ask->next)
		if (!strcmp(ask->id, reply_to))
			return ask;
	return NULL;
}

static enum agents_served agents_serve_message(struct fyai_ctx *ctx,
		struct fyai_agents *a, struct fy_generic_builder *gb,
		struct fyrpc_conn *conn, fy_generic params, fy_generic id,
		fy_generic *result)
{
	struct agent_record *r;
	fy_generic text_v = fy_get(params, "text", fy_invalid);
	fy_generic msg_v = fy_get(params, "message_id", fy_invalid);
	fy_generic reply_v = fy_get(params, "reply_to", fy_invalid);
	const char *text = fy_castp(&text_v, "");
	const char *msg = fy_castp(&msg_v, "");
	const char *reply = fy_castp(&reply_v, "");
	const char *target = fy_get(params, "target", "");
	bool ask_parent = fy_get(params, "ask_parent", false);
	struct agent_parent_ask *ask;
	const char *from;
	long long execution = fy_get(params, "execution", 0LL);
	long long sender_execution;
	const char *wait_name, *leaf;
	int rc;
	fyai_error_check(ctx, *text && *msg, err_out,
		"agent message needs text and identity");
	if (!strcmp(target, "parent")) {
		for (r = a->records; r; r = r->next)
			if (r->route == conn && agent_active(r))
				break;
		fyai_error_check(ctx, r && r->execution == execution, err_out,
				 "agent message sender is not live");
		from = r->branch;
		sender_execution = r->execution;
		/* Agent waits follow parent-child edges. Reject the reverse edge
		 * while a foreground call already waits for this child. */
		if (ask_parent && fyai_tool_agent_foreground_wait(ctx, conn)) {
			*result = fy_mapping(gb, "ok", false, "reason",
				"deadlock: the parent is waiting for this agent to finish");
			return AGENTS_SERVED_OK;
		}
	} else if (execution > 0 && execution == ctx->astate->execution) {
		fyai_error_check(ctx, conn == ctx->jobs->rpc, err_out,
				 "agent message did not come from its parent");
		from = fy_get(params, "from", "");
		sender_execution = fy_get(params, "sender_execution", 0LL);
		fyai_error_check(ctx, *from, err_out,
				 "agent message has no sender");
	} else {
		r = agents_record(a, execution);
		fyai_error_check(ctx, r && agent_active(r) && r->route, err_out,
				 "agent message target is not live");
		rc = agents_forward(ctx, conn, r->route, "agent/message",
			params, id);
		return rc ? AGENTS_SERVED_FAIL : AGENTS_SERVED_OK;
	}
	ask = *reply ? agents_parent_ask_reply(a, reply) : NULL;
	if (ask) {
		rc = fyai_event_inject_agent(ctx->waitq,
			fy_sprintfa("[ask_parent '%s' answered]\n%s",
				ask->name, text), from, sender_execution,
			fy_sprintfa("%s:%s", from, msg), reply);
		if (!rc)
			agents_parent_ask_remove(a, ask);
	} else {
		rc = fyai_event_inject_agent(ctx->waitq,
			ask_parent ? fy_sprintfa("[ask_parent '%s' asks]\n%s",
				msg, text) : text,
			from, sender_execution,
			fy_sprintfa("%s:%s", from, msg), reply);
		if (!rc && ask_parent) {
			leaf = strrchr(from, '/');
			leaf = leaf ? leaf + 1 : from;
			if (!strncmp(leaf, "agent:", 6))
				leaf += 6;
			wait_name = fyai_agent_background_original_name(ctx, leaf);
			if (!wait_name)
				wait_name = leaf;
			fyai_subagents_source_notice(ctx, wait_name,
				FYAI_SUBAGENT_WAITING, msg, NULL);
		}
	}
	fyai_error_check(ctx, !rc, err_out, "could not queue agent message");
	*result = fy_mapping(gb, "ok", true);
	return AGENTS_SERVED_OK;
err_out:
	return AGENTS_SERVED_FAIL;
}

/*
 * Ask a sub-agent of this process for its UI model, once. A grandchild shows
 * as progress in the work store of its parent, so it is not asked.
 */
static int agents_control(struct fyai_ctx *ctx, struct agent_record *r,
			  const char *action, const char *text, bool enabled);

static void agents_ui_ask(struct fyai_ctx *ctx, struct agent_record *r)
{
	if (!ctx->astate->registry->ui_emit || r->ui_asked ||
	    !agent_active(r) || r->parent != ctx->astate->execution)
		return;
	r->ui_asked = !agents_control(ctx, r, "ui", NULL, true);
}

/* A frame of @r for the client, with the name of the agent. */
static void agents_ui_emit(struct fyai_agents *a, const struct agent_record *r,
			   fy_generic frame)
{
	if (a->ui_emit)
		a->ui_emit(a->ui_data, fy_assoc(frame, "agent", r->execution));
}

/* Keep the mirror of a sub-agent current, and pass the frame to the client. */
static void agents_ui_mirror(struct fyai_ctx *ctx, struct fyai_agents *a,
			     struct agent_record *r, fy_generic frame)
{
	if (!r->view)
		r->view = fyai_uiview_create(ctx, 0);
	if (!r->view || fyai_uiview_apply(r->view, frame)) {
		fyai_warning(ctx, "cannot keep the display of agent %s",
			     r->branch);
		return;
	}
	agents_ui_emit(a, r, frame);
}

struct agents_ui_snapshot {
	struct fyai_agents *a;
	const struct agent_record *r;
};

static void agents_ui_snapshot_frame(void *data, fy_generic frame)
{
	struct agents_ui_snapshot *s = data;

	agents_ui_emit(s->a, s->r, frame);
}

void fyai_agents_ui_start(struct fyai_ctx *ctx, fyai_uistream_emit_fn emit,
			  void *data)
{
	struct agents_ui_snapshot snapshot;
	struct agent_record *r;
	struct fyai_agents *a;

	a = agents_get(ctx);
	if (!a)
		return;
	a->ui_emit = emit;
	a->ui_data = data;
	snapshot.a = a;
	for (r = a->records; r; r = r->next) {
		/* What the view kept goes now; an agent that was not asked
		 * sends its own snapshot. */
		if (r->view && agent_active(r)) {
			snapshot.r = r;
			fyai_uiview_replay(r->view, agents_ui_snapshot_frame,
					   &snapshot);
		}
		agents_ui_ask(ctx, r);
	}
}

void fyai_agents_ui_stop(struct fyai_ctx *ctx)
{
	struct fyai_agents *a = ctx->astate->registry;

	if (a)
		a->ui_emit = NULL;
}

/*
 * A frame of the UI model of a descendant. A process takes it only from the
 * connection that admitted the agent, so that an agent cannot write the model
 * of another. An agent passes it on to its own parent.
 */
static void agents_ui(struct fyai_ctx *ctx, struct fyrpc_conn *from,
		      fy_generic params)
{
	struct agent_record *r;
	struct fyai_agents *a;

	a = agents_get(ctx);
	if (!a)
		return;
	r = agents_record(a, fy_get(params, "execution", 0LL));
	if (!r || r->route != from || !agent_active(r))
		return;
	if (!ctx->astate->execution) {
		agents_ui_mirror(ctx, a, r, fy_get(params, "frame",
						   fy_invalid));
		return;
	}
	if (ctx->jobs->rpc &&
	    fyrpc_notify(ctx->jobs->rpc, "agent/ui", params))
		fyai_warning(ctx, "cannot pass on the display of agent %s",
			     r->branch);
}

bool fyai_agents_serve(struct fyai_ctx *ctx, struct fyrpc_conn *conn,
		       const char *method, fy_generic params, fy_generic id,
		       fy_generic *result, fy_generic *error)
{
	struct fy_generic_builder *gb;
	struct fyai_agents *a;
	enum agents_served served;

	/* Settled before any return, so a caller reads no stale value. */
	*result = fy_invalid;
	*error = fy_invalid;
	if (strcmp(method, "user/ask") && strncmp(method, "agent/", 6))
		return false;
	/* The parent tells an agent that the user is at it: its own method. */
	if (!strcmp(method, "agent/focus"))
		return false;
	a = agents_get(ctx);
	gb = fyai_ctx_transient_gb(ctx);
	if (!a || !gb)
		return true;
	if (!strcmp(method, "agent/event")) {
		agents_event(ctx, conn, params);
		return true;
	}
	if (!strcmp(method, "agent/ui")) {
		agents_ui(ctx, conn, params);
		return true;
	}
	if (!strcmp(method, "user/ask"))
		served = agents_serve_ask(ctx, conn, params, id);
	else if (!strcmp(method, "agent/admit"))
		served = agents_serve_admit(ctx, a, gb, conn, params, id, result);
	else if (!strcmp(method, "agent/control"))
		served = agents_serve_control(ctx, a, gb, conn, params, id, result);
	else if (!strcmp(method, "agent/message"))
		served = agents_serve_message(ctx, a, gb, conn, params, id, result);
	else {
		fyai_error(ctx, "unknown agent method \"%s\"", method);
		served = AGENTS_SERVED_FAIL;
	}
	if (served == AGENTS_SERVED_NO)
		return false;
	if (served == AGENTS_SERVED_FAIL)
		*error = fy_mapping(gb, "code", -32000LL,
			"message", "agent is unavailable, name is already active, or live-agent limit reached");
	return true;
}

int fyai_agents_enter(struct fyai_ctx *ctx)
{
	struct fyai_agents *a;
	struct fy_generic_builder *gb;
	struct fyrpc_request *request;
	fy_generic result;
	bool stream;
	int rc;

	a = agents_get(ctx);
	gb = fyai_ctx_transient_gb(ctx);
	if (!a || !gb || !ctx->jobs->rpc || !ctx->bstate->agent_branch)
		return -1;
	request = fyrpc_request_submit(ctx->jobs->rpc, "agent/admit",
		fy_mapping(gb, "branch", ctx->bstate->agent_branch,
			"parent", ctx->astate->parent, "model", ctx->cfg->model),
		fyrpc_conn_next_id(ctx->jobs->rpc), false, NULL, NULL);
	fyai_error_check(ctx, request, err_out, "cannot ask the parent for admission");
	while (!fyrpc_request_done(request) && !fyai_loop_terminating(ctx->loop)) {
		rc = fyai_event_loop_step(fyai_ctx_loop(ctx), -1);
		if (rc < 0) {
			fyai_error(ctx, "the event loop stopped while waiting for admission");
			break;
		}
	}
	result = fyrpc_request_result(request);
	ctx->astate->execution = fyrpc_request_ok(request) ?
		fy_get(result, "execution", 0LL) : 0;
	stream = fyrpc_request_ok(request) && fy_get(result, "ui", false);
	fyrpc_request_destroy(request);
	fyai_error_check(ctx, ctx->astate->execution, err_out,
			 "agent admission refused: name is active or agent/max_live_agents reached");
	rc = fyai_event_add_timer(fyai_ctx_loop(ctx), AGENT_TICK_MS, AGENT_TICK_MS,
				 agents_tick, ctx, &a->timer);
	fyai_error_check(ctx, !rc, err_out, "cannot arm the agent progress timer");
	if (stream && agents_stream(ctx, a, true))
		fyai_warning(ctx, "cannot send the display of the agent");
	return agents_publish(ctx, "running");

err_out:
	return -1;
}

void fyai_agents_leave(struct fyai_ctx *ctx, bool ok)
{
	if (!ctx->astate->registry)
		return;
	(void)agents_publish(ctx, fyai_loop_terminating(ctx->loop) ? "cancelled" :
			     ok ? "completed" : "failed");
	(void)agents_stream(ctx, ctx->astate->registry, false);
	fyai_event_source_remove(ctx->astate->registry->timer);
	ctx->astate->registry->timer = NULL;
}

/*
 * A route has gone. Settle everything that named it: a question nobody can
 * answer now, a forward nobody will respond to, and the agents it carried.
 */
void fyai_agents_conn_closed(struct fyai_ctx *ctx, struct fyrpc_conn *conn)
{
	struct fyai_agents *a = ctx->astate->registry;
	struct agent_record *r;
	struct agent_forward *f, *next;
	struct agent_question **qp, *q;

	if (!a || !conn)
		return;
	if (a->questions && a->questions->from == conn && a->question_presented) {
		fyai_ask_close(ctx, a->questions);
		fyai_ui_input_set(ctx, a->question_draft);
		free(a->question_draft);
		a->question_draft = NULL;
		a->question_presented = false;
	}
	qp = &a->questions;
	while ((q = *qp)) {
		if (q->from != conn) {
			qp = &q->next;
			continue;
		}
		*qp = q->next;
		fy_generic_builder_destroy(q->gb);
		free(q);
	}
	a->question_tail = qp;
	for (f = a->forwards; f; f = next) {
		next = f->next;
		if (f->from != conn && f->to != conn)
			continue;
		if (f->from != conn)
			(void)fyrpc_conn_respond(f->from, f->id, fy_invalid,
				fy_mapping(f->gb, "code", -32000LL,
					"message", "agent route disconnected"));
		agents_forward_free(f);
	}
	for (r = a->records; r; r = r->next) {
		if (r->route != conn)
			continue;
		r->route = NULL;
		if (agent_active(r)) {
			r->state = AGENT_INTERRUPTED;
			agents_pstatus(a, r);
		}
	}
	agents_changed(a);
}

unsigned long fyai_agents_generation(const struct fyai_ctx *ctx)
{
	return ctx->astate->registry ? ctx->astate->registry->generation : 0;
}

/* The record of @branch, or NULL. */
static struct agent_record *agents_branch_record(struct fyai_ctx *ctx,
						 const char *branch)
{
	struct agent_record *r;

	if (!ctx->astate->registry || fy_str_empty(branch))
		return NULL;
	for (r = ctx->astate->registry->records; r; r = r->next)
		if (!strcmp(r->branch, branch))
			return r;
	return NULL;
}

const char *fyai_agents_state(struct fyai_ctx *ctx, const char *branch)
{
	struct agent_record *r;

	r = agents_branch_record(ctx, branch);
	return r ? agent_state_name(r->state) : NULL;
}

bool fyai_agents_branch_identity(struct fyai_ctx *ctx, const char *branch,
				 const char **model, long long *execution,
				 long long *started_ms)
{
	struct agent_record *r;

	r = agents_branch_record(ctx, branch);
	*model = r ? r->model : NULL;
	*execution = r ? r->execution : 0;
	*started_ms = r ? r->started : 0;
	return r != NULL;
}

fy_generic fyai_agents_rows(struct fyai_ctx *ctx, struct fy_generic_builder *gb)
{
	struct agent_record *r;
	fy_generic rows;

	rows = fy_sequence(gb);
	for (r = ctx->astate->registry ? ctx->astate->registry->records : NULL; r; r = r->next)
		rows = fy_append(gb, rows, fy_mapping(gb,
			"branch", r->branch, "state", agent_state_name(r->state),
			"execution", r->execution, "parent", r->parent,
			"model", r->model, "active", agent_active(r)));
	return rows;
}

static int agents_control(struct fyai_ctx *ctx, struct agent_record *r,
			  const char *action, const char *text, bool enabled)
{
	struct fy_generic_builder *gb;

	gb = fyai_ctx_transient_gb(ctx);
	if (!r || !r->route || !agent_active(r) || !gb)
		return -1;
	return fyrpc_notify(r->route, "agent/control", fy_mapping(gb,
		"execution", r->execution, "action", action,
		"text", text ? text : "", "enabled", enabled));
}

static void agents_grant(void *owner, int rows, int cols)
{
	struct fyai_agents *a = owner;

	if (fyai_ui_surface_resize(a->surface, rows, cols))
		fyai_warning(fyai_agents_ctx(a), "the agent view did not take its %dx%d grant",
			     cols, rows);
	fyai_workpane_grid_resized(fyai_agents_ctx(a)->screen->workpane, a->surface, rows, cols);
	a->painted = 0;
}

/* An agent that wants the user is named before one that stopped, and both
 * before one that is working. */
static int agents_priority(const struct agent_record *r)
{
	switch (agent_state_class(r->state)) {
	case AGENT_CLASS_WAITING:
		return 0;
	case AGENT_CLASS_STOPPED:
		return 1;
	default:
		return 2;
	}
}

static size_t agents_descendants(struct fyai_agents *a, struct agent_record *parent)
{
	struct agent_record *r, *p;
	size_t count = 0, hops;

	for (r = a->records; r; r = r->next) {
		if (!agent_active(r))
			continue;
		for (p = r, hops = 0; p && hops < AGENT_CHAIN_MAX; hops++) {
			if (p->parent == parent->execution) {
				count++;
				break;
			}
			p = agents_record(a, p->parent);
		}
	}
	return count;
}

/*
 * Whether @r is named before @held, which is the agent already holding a
 * place: the one that wants the user first, and the older of two alike.
 */
static bool agents_precedes(const struct agent_record *r,
			    const struct agent_record *held)
{
	if (agents_priority(r) != agents_priority(held))
		return agents_priority(r) < agents_priority(held);
	return r->execution < held->execution;
}

/*
 * Report the children of @parent, naming the first few and counting the rest.
 * Returns how many there are.
 */
static size_t agents_progress(FILE *fp, struct fyai_agents *a, long long parent)
{
	struct agent_record *r, *shown[AGENT_PROGRESS_SHOWN] = {};
	size_t count = 0, i, j;
	char *name;

	for (r = a->records; r; r = r->next) {
		if (r->parent != parent ||
		    (!agent_active(r) && (!r->route || agents_priority(r) != 1)))
			continue;
		count++;
		for (i = 0; i < AGENT_PROGRESS_SHOWN; i++) {
			if (shown[i] && !agents_precedes(r, shown[i]))
				continue;
			for (j = AGENT_PROGRESS_SHOWN - 1; j > i; j--)
				shown[j] = shown[j - 1];
			shown[i] = r;
			break;
		}
	}
	for (i = 0; i < AGENT_PROGRESS_SHOWN && shown[i]; i++) {
		r = shown[i];
		name = fyai_prompt_literal(r->branch);
		fprintf(fp, "%s · %s · %llds · %zu descendants  \n",
			name ? name : "agent", agent_state_name(r->state),
			(long long)((fyai_event_now_ms() - r->started) / 1000),
			agents_descendants(a, r));
		free(name);
	}
	if (count > AGENT_PROGRESS_SHOWN)
		fprintf(fp, "%zu more agents · /branches shows the complete tree\n",
			count - AGENT_PROGRESS_SHOWN);
	return count;
}

static const struct fyai_workpane_tile_ops agents_ops = {
	.apply_grant = agents_grant,
};

const char *fyai_agents_attached(const struct fyai_ctx *ctx)
{
	struct agent_record *r;

	if (!ctx->astate->registry || !ctx->astate->registry->attached)
		return NULL;
	r = agents_record(ctx->astate->registry, ctx->astate->registry->selected);
	return r ? r->branch : NULL;
}

const char *fyai_agents_model(const struct fyai_ctx *ctx)
{
	struct agent_record *r;

	if (!ctx->astate->registry || !ctx->astate->registry->attached)
		return NULL;
	r = agents_record(ctx->astate->registry, ctx->astate->registry->selected);
	return r ? r->model : NULL;
}

static char *agents_history(struct fyai_ctx *ctx, const char *name)
{
	struct fyai_ctx view = *ctx;
	struct fyai_cfg cfg;
	struct fyai_transient transient;
	struct fyai_view_own own;
	struct fyai_branch branch;
	struct fy_generic_builder_cfg gbcfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fy_generic_builder *gb;
	fy_generic root;
	char *text = NULL;

	fyai_cfg_copy_muted(&cfg, ctx->cfg);
	root = fyai_branches_snapshot(ctx);
	if (!fyai_branch_lookup(fy_get(root, "branches", fy_invalid), name, &branch))
		return NULL;
	/*
	 * Skip checkpoint entries from an active run; live output already
	 * displays them, so prepending stored history would duplicate them.
	 */
	if (fy_is_string(branch.op) &&
	    !strcmp(fy_castp(&branch.op, ""), FYAI_BRANCH_OP_CHECKPOINT))
		return NULL;
	gb = fy_generic_builder_create(&gbcfg);
	if (!gb)
		return NULL;
	view.cfg = &cfg;
	fyai_uimodel_view_detach(&view, &own);
	view.out->display_output = NULL;
	view.turn->last_message = branch.head;
	fyai_transient_init(&transient);
	transient.gb = gb;
	view.transient = &transient;
	view.out->sink = fyai_sink_create_capture(&view);
	if (view.out->sink) {
		/* The recap returns the exchanges it showed. */
		if (fyai_display_recap(&view, 10, 0) < 0)
			fyai_warning(ctx, "the stored history of %s is incomplete", name);
		text = strdup(fyai_sink_captured(view.out->sink, NULL));
		if (!text)
			fyai_warning(ctx, "cannot keep the history of %s", name);
		fyai_sink_destroy(view.out->sink);
	}
	fy_generic_builder_destroy(gb);
	return text;
}

const char *fyai_agents_zoom(struct fyai_ctx *ctx, const char *name, bool attach)
{
	struct fyai_agents *a;
	struct agent_record *r;
	bool remote;
	int rc;

	a = agents_get(ctx);
	r = agents_named(ctx, name);
	/* The client renders the worker's agent view. */
	remote = !fyai_ui_active(ctx) && fyai_uimodel_consumed(ctx);
	if (!a || !r || (!fyai_ui_active(ctx) && !remote))
		return NULL;
	fyai_agents_detach(ctx);
	a->selected = r->execution;
	a->attached = attach;
	a->history = agents_history(ctx, r->branch);
	a->offset = 0;
	a->remote = remote;
	if (!remote) {
		a->draft = attach ? fyai_ui_input_copy(ctx) : NULL;
		a->surface = fyai_ui_surface_open(ctx, AGENT_VIEW_ROWS,
						  AGENT_VIEW_COLS);
		fyai_error_check(ctx, a->surface, fail,
				 "cannot open the agent view");
		rc = fyai_workpane_register(ctx->screen->workpane, a->surface,
			FYAI_WORKPANE_TILE_AGENT_VIEW, a, &agents_ops,
			AGENT_VIEW_ROWS, 0);
		fyai_error_check(ctx, !rc, fail,
				 "cannot place the agent view in the work pane");
		(void)fyai_ui_surface_zoom(ctx, a->surface);
		if (attach)
			fyai_ui_input_set(ctx, "");
		else {
			(void)fyai_tools_focus_next(ctx);
			fyai_workpane_set_focus(ctx->screen->workpane, a->surface);
		}
	}
	rc = agents_control(ctx, r, "subscribe", NULL, true);
	fyai_error_check(ctx, !rc, fail, "agent %s does not answer", r->branch);
	r->subscribed = true;
	a->painted = 0;
	fyai_session_banner_update(ctx);
	fyai_ui_wake(ctx);
	agents_changed(a);
	return r->branch;
fail:
	fyai_agents_detach(ctx);
	return NULL;
}

void fyai_agents_detach(struct fyai_ctx *ctx)
{
	struct fyai_agents *a = ctx->astate->registry;
	struct agent_record *r;

	if (!a)
		return;
	for (r = a->records; r; r = r->next) {
		if (r->subscribed && agents_control(ctx, r, "subscribe", NULL, false))
			fyai_warning(ctx, "agent %s keeps reporting its output",
				     r->branch);
		r->subscribed = false;
	}
	if (a->surface)
		fyai_ui_surface_close(ctx, a->surface);
	a->surface = NULL;
	if (a->remote)
		agents_publish_view(ctx, NULL, NULL, NULL, false);
	a->remote = false;
	if (a->attached && fyai_ui_active(ctx))
		fyai_ui_input_set(ctx, a->draft);
	free(a->draft);
	a->draft = NULL;
	free(a->history);
	a->history = NULL;
	a->attached = false;
	a->selected = 0;
	fyai_session_banner_update(ctx);
	fyai_ui_wake(ctx);
}

/*
 * Send the answers to the agent that asked and take the question off the
 * queue. A NULL @replies says that the user gave none.
 */
static void agents_settle(struct fyai_ctx *ctx, struct fyai_agents *a,
			  const struct fyai_ask_reply *replies, size_t n)
{
	struct agent_question *q = a->questions;
	fy_generic result;
	int rc;

	result = fyai_ask_result(q->gb, fy_get(q->params, "questions", fy_invalid),
				 replies, n);
	rc = fyrpc_conn_respond(q->from, q->id, result, fy_invalid);
	if (rc)
		fyai_warning(ctx, "the agent that asked did not take the answer");
	a->questions = q->next;
	if (!a->questions)
		a->question_tail = &a->questions;
	fyai_ask_replies_free(q->replies, FYAI_ASK_FORM_MAX);
	fy_generic_builder_destroy(q->gb);
	free(q);
	fyai_ui_input_set(ctx, a->question_draft);
	free(a->question_draft);
	a->question_draft = NULL;
	a->question_presented = false;
	agents_changed(a);
}

/* Put question @n of the head of the queue to the user as plain text. */
static void agents_report_question(struct fyai_ctx *ctx, struct fyai_agents *a,
				   size_t n)
{
	fy_generic questions = fy_get(a->questions->params, "questions", fy_invalid);
	char *text;

	text = fyai_ask_text(fy_get_at(questions, n));
	if (!text) {
		fyai_error(ctx, "cannot format a question of an agent");
		return;
	}
	fyai_report(ctx, "[%s] %s", fy_get(a->questions->params, "branch", "agent"),
		    text);
	free(text);
}

/*
 * Take @line as the answer to the question the terminal showed. A blank line
 * declines them all; the last answer sends them.
 */
static void agents_answer(struct fyai_ctx *ctx, struct fyai_agents *a,
			  const char *line)
{
	struct agent_question *q = a->questions;
	fy_generic questions = fy_get(q->params, "questions", fy_invalid);
	size_t nq = fy_len(questions);
	int rc;

	rc = fyai_ask_reply_from_line(fy_get_at(questions, q->cur), line,
				      &q->replies[q->cur]);
	if (rc)
		fyai_error(ctx, "cannot keep the answer of an agent question");
	if (rc || !fyai_ask_reply_given(&q->replies[q->cur])) {
		agents_settle(ctx, a, NULL, 0);
		return;
	}
	if (++q->cur < nq) {
		agents_report_question(ctx, a, q->cur);
		return;
	}
	agents_settle(ctx, a, q->replies, nq);
}

bool fyai_agents_input(struct fyai_ctx *ctx, const char *line)
{
	struct fyai_agents *a = ctx->astate->registry;
	struct agent_record *r;

	if (!a)
		return false;
	if (a->questions && a->question_presented) {
		agents_answer(ctx, a, line);
		return true;
	}
	if (!a->attached)
		return false;
	if (!strcmp(line, "/branch detach")) {
		fyai_agents_detach(ctx);
		return true;
	}
	r = agents_record(a, a->selected);
	if (*line == '/')
		fyai_report(ctx, "attached view: use /branch detach to return");
	else if (agents_control(ctx, r, "input", line, true))
		fyai_report(ctx, "attached agent has stopped; use /branch detach to return");
	return true;
}

int fyai_agents_send(struct fyai_ctx *ctx, long long execution,
		     const char *line)
{
	struct fyai_agents *a = ctx->astate->registry;

	if (!a)
		return -1;
	return agents_control(ctx, agents_record(a, execution),
			      line ? "input" : "interrupt", line, true);
}

/* Give @r the lines that waited for the agent of @branch, or with a NULL @r
 * drop them: it ended with none. */
static void agents_lines_flush(struct fyai_ctx *ctx, const char *branch,
			       struct agent_record *r)
{
	struct agent_line **lp, *l;

	if (!ctx->astate->registry)
		return;
	lp = &ctx->astate->registry->lines;
	while ((l = *lp)) {
		if (branch && strcmp(l->branch, branch)) {
			lp = &l->next;
			continue;
		}
		if (r && agents_control(ctx, r, "input", l->text, true))
			fyai_warning(ctx, "a line for agent %s was lost",
				     l->branch);
		*lp = l->next;
		free(l->branch);
		free(l->text);
		free(l);
	}
}

int fyai_agents_input_branch(struct fyai_ctx *ctx, const char *branch,
			     const char *line)
{
	struct fyai_agents *a = agents_get(ctx);
	struct agent_record *r = agents_branch_record(ctx, branch);
	struct agent_line **lp, *l;

	if (!a)
		return -1;
	if (r && agent_active(r) && r->state != AGENT_STARTING)
		return agents_control(ctx, r, "input", line, true);
	l = calloc(1, sizeof(*l));
	fyai_error_check(ctx, l, err, "cannot keep a line for an agent");
	l->branch = strdup(branch);
	l->text = strdup(line);
	if (!l->branch || !l->text) {
		free(l->branch);
		free(l->text);
		free(l);
		goto err;
	}
	for (lp = &a->lines; *lp; lp = &(*lp)->next)
		;
	*lp = l;
	return 0;
err:
	return -1;
}

int fyai_agents_terminal(struct fyai_ctx *ctx, long long execution,
			 const char *name, const char *keys)
{
	struct fyai_agents *a = ctx->astate->registry;
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct agent_record *r;

	r = a ? agents_record(a, execution) : NULL;
	if (!r || !r->route || !agent_active(r) || !gb)
		return -1;
	return fyrpc_notify(r->route, "agent/control", fy_mapping(gb,
		"execution", r->execution,
		"action", keys ? "terminal-input" : "terminal-close",
		"name", name, "text", keys ? keys : ""));
}

int fyai_agents_terminal_size(struct fyai_ctx *ctx, long long execution,
			      const char *name, int rows, int cols)
{
	struct fyai_agents *a = ctx->astate->registry;
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct agent_record *r;

	r = a ? agents_record(a, execution) : NULL;
	if (!r || !r->route || !agent_active(r) || !gb)
		return -1;
	return fyrpc_notify(r->route, "agent/control", fy_mapping(gb,
		"execution", r->execution, "action", "terminal-size",
		"name", name, "rows", (long long)rows,
		"cols", (long long)cols));
}

int fyai_agents_kill(struct fyai_ctx *ctx, const char *name)
{
	return agents_control(ctx, agents_named(ctx, name), "cancel", NULL, false);
}

static void agents_message_done(struct fyrpc_request *request, void *userdata)
{
	struct agent_message_ack *ack = userdata;
	fy_generic result = fyrpc_request_result(request);
	bool queued = fyrpc_request_ok(request) &&
		fy_get(result, "ok", false);
	struct agent_parent_ask *ask;
	const char *reason = fy_get(result, "reason", "");
	bool cancelled = ack->state == AGENT_ACK_CANCELLING;

	ack->state = cancelled ? AGENT_ACK_CANCELLED : AGENT_ACK_SETTLED;
	ack->request = NULL;
	if (!ack->ask_parent && !agent_message_ack_ctx(ack)->astate->registry->closing && !cancelled)
		fyai_subagents_source_notice(agent_message_ack_ctx(ack),
			ack->name, queued ? FYAI_SUBAGENT_QUEUED :
					    FYAI_SUBAGENT_NOT_QUEUED, NULL, NULL);
	if (ack->ask_parent && !queued && !agent_message_ack_ctx(ack)->astate->registry->closing) {
		ask = agents_parent_ask_find(agent_message_ack_ctx(ack)->astate->registry, ack->name);
		if (ask) {
			fyai_subagents_source_notice(agent_message_ack_ctx(ack),
				ack->name, FYAI_SUBAGENT_ASK_NOT_QUEUED, NULL,
				reason);
			agents_parent_ask_remove(agent_message_ack_ctx(ack)->astate->registry, ask);
		}
	}
	fyrpc_request_destroy(request);
}

static void agents_message_settle(struct agent_message_ack *ack, bool queued)
{
	ack->state = AGENT_ACK_SETTLED;
	if (!agent_message_ack_ctx(ack)->astate->registry->closing)
		fyai_subagents_source_notice(agent_message_ack_ctx(ack),
			ack->name, queued ? FYAI_SUBAGENT_QUEUED :
					    FYAI_SUBAGENT_NOT_QUEUED, NULL, NULL);
}

static int agents_message_submit(struct agent_message_ack *ack,
				 struct agent_record *r)
{
	struct fyai_ctx *ctx = agent_message_ack_ctx(ack);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct fyrpc_conn *route = r ? r->route : ctx->jobs->rpc;
	long long execution = r ? r->execution : ctx->astate->execution;

	if (!gb || !route || !execution)
		return -1;
	ack->request = fyrpc_request_submit(route, "agent/message",
		fy_mapping(gb, "execution", execution,
			"target", r ? "agent" : "parent", "from", ack->from,
			"sender_execution", ctx->astate->execution,
			"text", ack->text, "message_id", ack->name,
			"reply_to", ack->reply_to,
			"ask_parent", ack->ask_parent),
		fyrpc_conn_next_id(route), false,
		agents_message_done, ack);
	if (!ack->request)
		return -1;
	ack->state = AGENT_ACK_SENT;
	return 0;
}

static void agents_messages_admitted(struct fyai_agents *a,
				    struct agent_record *r)
{
	struct agent_message_ack *ack;

	for (ack = a->messages; ack; ack = ack->next) {
		if (ack->state != AGENT_ACK_WAITING ||
		    strcmp(ack->branch, r->branch))
			continue;
		if (agents_message_submit(ack, r))
			agents_message_settle(ack, false);
	}
}

bool fyai_agents_message_pending(struct fyai_ctx *ctx, const char *name)
{
	struct agent_message_ack *ack;

	for (ack = ctx->astate->registry ? ctx->astate->registry->messages : NULL; ack;
	     ack = ack->next)
		if (!ack->ask_parent && !strcmp(ack->name, name))
			return ack->state < AGENT_ACK_SETTLED;
	return false;
}

fy_generic fyai_agents_message_rows(struct fyai_ctx *ctx,
				    struct fy_generic_builder *gb)
{
	struct agent_message_ack *ack;
	fy_generic rows = fy_sequence(gb);

	for (ack = ctx->astate->registry ? ctx->astate->registry->messages : NULL; ack;
	     ack = ack->next)
		if (ack->state < AGENT_ACK_SETTLED && !ack->ask_parent)
			rows = fy_append(gb, rows, fy_mapping(gb,
				"name", ack->name, "agent", ack->agent));
	return rows;
}

bool fyai_agents_message_cancel(struct fyai_ctx *ctx, const char *name)
{
	struct agent_message_ack *ack;

	for (ack = ctx->astate->registry ? ctx->astate->registry->messages : NULL; ack;
	     ack = ack->next) {
		if (strcmp(ack->name, name) || ack->state >= AGENT_ACK_SETTLED)
			continue;
		if (ack->request) {
			ack->state = AGENT_ACK_CANCELLING;
			fyrpc_request_cancel(ack->request);
		} else {
			ack->state = AGENT_ACK_CANCELLED;
		}
		return true;
	}
	return false;
}

static int agents_message_new(struct fyai_ctx *ctx, const char *name,
			      const char *text, const char *receipt,
			      const char *reply_to, bool ask_parent)
{
	bool parent = !strcmp(name, "parent");
	struct fyai_agents *a = agents_get(ctx);
	struct agent_record *r = parent ? NULL : agents_named(ctx, name);
	struct agent_message_ack *ack;
	const char *branch = NULL;
	const unsigned char *p;
	const char *from = ctx->bstate->agent_branch ? ctx->bstate->agent_branch :
		fyai_ctx_branch(ctx);

	if (parent) {
		if (!ctx->jobs->rpc || !ctx->astate->execution)
			return -1;
	} else if (!r || !r->route || !agent_active(r)) {
		branch = fyai_tool_agent_live_branch(ctx, name);
		if (!branch)
			return -1;
	}
	if (!a || fy_str_empty(text) || fy_str_empty(from) ||
	    fy_str_empty(receipt))
		return -1;
	if (strlen(receipt) > 32)
		return -1;
	for (p = (const unsigned char *)receipt; *p; p++)
		if (!(*p >= 'A' && *p <= 'Z') &&
		    !(*p >= 'a' && *p <= 'z') &&
		    !(*p >= '0' && *p <= '9') && *p != '-' && *p != '_')
			return -1;
	for (ack = a->messages; ack; ack = ack->next)
		if (!strcmp(ack->name, receipt))
			return -1;
	ack = calloc(1, sizeof(*ack));
	if (!ack)
		return -1;
	ack->name = strdup(receipt);
	ack->agent = strdup(name);
	ack->branch = branch ? strdup(branch) : NULL;
	ack->from = strdup(from);
	ack->text = strdup(text);
	ack->reply_to = strdup(reply_to ? reply_to : "");
	if (!ack->name || !ack->agent || (branch && !ack->branch) ||
	    !ack->from || !ack->text || !ack->reply_to)
		goto err_ack;
	ack->ctx = ctx;
	ack->state = AGENT_ACK_WAITING;
	ack->ask_parent = ask_parent;
	if (!branch && agents_message_submit(ack, r))
		goto err_ack;
	ack->next = a->messages;
	a->messages = ack;
	return 0;

err_ack:
	free(ack->name);
	free(ack->agent);
	free(ack->branch);
	free(ack->from);
	free(ack->text);
	free(ack->reply_to);
	free(ack);
	return -1;
}

int fyai_agents_message(struct fyai_ctx *ctx, const char *name,
			const char *text, const char *receipt,
			const char *reply_to)
{
	return agents_message_new(ctx, name, text, receipt, reply_to, false);
}

int fyai_agents_ask_parent(struct fyai_ctx *ctx, const char *name,
			   const char *question)
{
	struct fyai_agents *a = agents_get(ctx);
	struct agent_parent_ask *ask;
	const char *from = ctx->bstate->agent_branch ? ctx->bstate->agent_branch :
		fyai_ctx_branch(ctx);

	if (!a || !ctx->astate->execution || !ctx->jobs->rpc ||
	    fy_str_empty(name) || fy_str_empty(question) ||
	    agents_parent_ask_find(a, name))
		return -1;
	ask = calloc(1, sizeof(*ask));
	if (!ask)
		return -1;
	ask->name = strdup(name);
	ask->id = strdup(fy_sprintfa("%s:%s", from, name));
	if (!ask->name || !ask->id) {
		free(ask->name);
		free(ask->id);
		free(ask);
		return -1;
	}
	ask->next = a->parent_asks;
	a->parent_asks = ask;
	if (agents_message_new(ctx, "parent", question, name, NULL, true)) {
		agents_parent_ask_remove(a, ask);
		return -1;
	}
	return 0;
}

bool fyai_agents_parent_ask_pending(struct fyai_ctx *ctx, const char *name)
{
	return agents_parent_ask_find(ctx->astate->registry, name) != NULL;
}

bool fyai_agents_parent_ask_cancel(struct fyai_ctx *ctx, const char *name)
{
	struct agent_parent_ask *ask = agents_parent_ask_find(ctx->astate->registry, name);

	if (!ask)
		return false;
	agents_parent_ask_remove(ctx->astate->registry, ask);
	fyai_waiters_kick(ctx);
	return true;
}

fy_generic fyai_agents_parent_ask_rows(struct fyai_ctx *ctx,
				       struct fy_generic_builder *gb)
{
	struct agent_parent_ask *ask;
	fy_generic rows = fy_sequence(gb);

	for (ask = ctx->astate->registry ? ctx->astate->registry->parent_asks : NULL; ask;
	     ask = ask->next)
		rows = fy_append(gb, rows, fy_mapping(gb,
			"name", ask->name, "target", "parent"));
	return rows;
}

void fyai_agents_message_branch_closed(struct fyai_ctx *ctx, const char *branch)
{
	struct agent_message_ack *ack;

	agents_lines_flush(ctx, branch, NULL);
	for (ack = ctx->astate->registry ? ctx->astate->registry->messages : NULL; ack;
	     ack = ack->next)
		if (ack->state == AGENT_ACK_WAITING &&
		    !strcmp(ack->branch, branch))
			agents_message_settle(ack, false);
}

bool fyai_agents_surface(struct fyai_ctx *ctx, const struct fytim_surface *sf)
{
	return ctx->astate->registry && ctx->astate->registry->surface && ctx->astate->registry->surface == sf;
}

bool fyai_agents_keys(struct fyai_ctx *ctx, const char *data, size_t len)
{
	struct fyai_agents *a = ctx->astate->registry;
	size_t i;

	if (!fyai_agents_surface(ctx, fyai_workpane_focused(ctx->screen->workpane)))
		return false;
	for (i = 0; i < len; i++) {
		if (data[i] == 'j' || data[i] == 'k') {
			if (data[i] == 'j')
				a->offset++;
			else if (a->offset)
				a->offset--;
			agents_changed(a);
			fyai_ui_wake(ctx);
			continue;
		}
		/* The view is this program's, so the keys that leave a tool
		 * tile leave it too. The keys that move the focus are keys of
		 * the surface mode of the terminal library. */
		if (data[i] == FYAI_KEY_ESC || data[i] == FYAI_KEY_INTR) {
			fyai_agents_detach(ctx);
			if (i + 1 < len && fyai_ui_keys_return(ctx, data + i + 1,
							       len - i - 1))
				fyai_warning(ctx, "input typed after the leave key was lost");
			break;
		}
	}
	return true;
}

size_t fyai_agents_questions_waiting(struct fyai_ctx *ctx)
{
	struct fyai_agents *a = ctx ? ctx->astate->registry : NULL;
	struct agent_question *q;
	size_t n = 0;

	if (!a)
		return 0;
	for (q = a->questions; q; q = q->next)
		n++;
	return n && a->question_presented ? n - 1 : n;
}

/* The replies of the input area of the page to the questions of an agent, or
 * none. */
static void agents_ask_done(void *user, const struct fyai_ask_reply *replies,
			    size_t n)
{
	struct agent_question *q = user;
	struct fyai_ctx *ctx = agent_question_ctx(q);
	struct fyai_agents *a = ctx->astate->registry;

	if (!a || a->questions != q)
		return;
	agents_settle(ctx, a, replies, n);
}

/* Put the questions at the head of the queue to the user. */
static void agents_present_question(struct fyai_ctx *ctx, struct fyai_agents *a)
{
	fy_generic params = a->questions->params;

	/* The page renderer puts them in its input area. */
	if (fyai_ui_ask_available(ctx)) {
		a->question_presented = true;
		fyai_workpane_clear_focus(ctx->screen->workpane);
		if (!fyai_ask_open(ctx, fy_get(params, "questions", fy_invalid),
				 fy_get(params, "branch", "agent"),
				 agents_ask_done, a->questions))
			return;
		a->question_presented = false;
	}
	(void)fyai_browser_cancel_input(ctx);
	a->question_draft = fyai_ui_input_copy(ctx);
	a->question_presented = true;
	fyai_workpane_clear_focus(ctx->screen->workpane);
	fyai_ui_input_set(ctx, "");
	agents_report_question(ctx, a, 0);
}

/*
 * Give the view of an agent to the client that shows it, as the member
 * "agent_view" of the work store: the document, and whether the keys of the
 * client are the agent's. A NULL @branch takes the view away.
 */
static void agents_publish_view(struct fyai_ctx *ctx, const char *branch,
				const char *state, const char *md, bool attached)
{
	struct fy_generic_builder *gb = fyai_uimodel_begin(ctx);

	if (gb)
		(void)fyai_uimodel_set_member(ctx, FYAI_UI_WORK, "agent_view",
			branch ? fy_mapping(gb, "branch", branch, "state", state,
					    "md", md ? md : "",
					    "attached", attached) : fy_null);
	fyai_uimodel_end(ctx);
}

/*
 * Draw the selected agent in its tile: what it has stored, what it is
 * writing now, and a heading for each child an attached view subscribes to.
 */
static void agents_present_view(struct fyai_ctx *ctx, struct fyai_agents *a,
				struct agent_record *selected)
{
	struct agent_record *r;
	char *md = NULL, *name;
	size_t size = 0;
	FILE *fp;
	int rc;

	if (a->surface &&
	    fyai_ui_surface_set_title(a->surface, selected->branch,
				       agent_state_name(selected->state)))
		fyai_warning(ctx, "the agent view is not named");
	fp = open_memstream(&md, &size);
	fyai_error_check(ctx, fp, err_out, "cannot build the agent view");
	if (a->history)
		fprintf(fp, "%s\n\n", a->history);
	fprintf(fp, "%s\n\n", selected->source ? selected->source :
		"Waiting for agent output.");
	if (!agent_active(selected))
		fprintf(fp, "Agent %s. This view is read-only. Use /branch detach to return.\n\n",
			agent_state_name(selected->state));
	for (r = a->records; a->attached && r; r = r->next) {
		if (r->parent != selected->execution)
			continue;
		if (agent_active(r) && !r->subscribed)
			r->subscribed = !agents_control(ctx, r, "subscribe", NULL, true);
		name = fyai_prompt_literal(r->branch);
		fprintf(fp, "### %s · %s\n\n%s\n\n%zu active descendants\n\n",
			name ? name : "agent", agent_state_name(r->state), r->source ? r->source : "",
			agents_descendants(a, r));
		free(name);
		(void)agents_progress(fp, a, r->execution);
	}
	fclose(fp);
	if (a->remote) {
		agents_publish_view(ctx, selected->branch,
				    agent_state_name(selected->state), md,
				    a->attached);
		goto err_out;
	}
	rc = fyai_sink_page(ctx->out->sink, a->surface, md, a->offset);
	if (rc)
		fyai_warning(ctx, "the agent view did not render");
err_out:
	free(md);
}

/*
 * Report the children of this agent in one band. The band stands while there
 * is work in it and goes with the last of it, so an invocation whose agents
 * have all finished shows none.
 */
static void agents_present_progress(struct fyai_ctx *ctx, struct fyai_agents *a)
{
	char *md = NULL;
	size_t size = 0, count;
	FILE *fp;

	fp = open_memstream(&md, &size);
	fyai_error_check(ctx, fp, err_out, "cannot build the agent progress band");
	count = agents_progress(fp, a, ctx->astate->execution);
	fclose(fp);
	if (!count) {
		fyai_sink_band_destroy(a->progress);
		a->progress = NULL;
		goto err_out;
	}
	if (!a->progress)
		a->progress = fyai_sink_band_open(ctx->out->sink, false, "Agent progress", NULL);
	if (a->progress)
		fyai_sink_band_paint(a->progress, "Agent progress", NULL, md, size, NULL);
err_out:
	free(md);
}

void fyai_agents_present(struct fyai_ctx *ctx)
{
	struct fyai_agents *a = ctx->astate->registry;
	struct agent_record *selected;

	if (!a || a->painted == a->generation)
		return;
	a->painted = a->generation;
	if (a->questions && !a->question_presented)
		agents_present_question(ctx, a);
	selected = agents_record(a, a->selected);
	if ((a->surface || a->remote) && selected)
		agents_present_view(ctx, a, selected);
	if (ctx->astate->execution && fyai_sink_bands_available(ctx->out->sink))
		agents_present_progress(ctx, a);
}

void fyai_agents_cleanup(struct fyai_ctx *ctx)
{
	struct fyai_agents *a = ctx->astate->registry;
	struct agent_record *r, *next;
	struct agent_question *q;
	struct agent_message_ack *ack;
	struct agent_parent_ask *ask;

	if (!a)
		return;
	agents_lines_flush(ctx, NULL, NULL);
	a->closing = true;
	while ((ack = a->messages)) {
		a->messages = ack->next;
		if (ack->request)
			fyrpc_request_cancel(ack->request);
		free(ack->name);
		free(ack->agent);
		free(ack->branch);
		free(ack->from);
		free(ack->text);
		free(ack->reply_to);
		free(ack);
	}
	while ((ask = a->parent_asks))
		agents_parent_ask_remove(a, ask);
	fyai_agents_detach(ctx);
	fyai_event_source_remove(a->timer);
	while (a->forwards)
		agents_forward_free(a->forwards);
	while ((q = a->questions)) {
		a->questions = q->next;
		(void)fyrpc_conn_respond(q->from, q->id,
			fy_mapping(q->gb, "answer", ""), fy_invalid);
		fy_generic_builder_destroy(q->gb);
		free(q);
	}
	free(a->question_draft);
	fyai_sink_band_destroy(a->progress);
	for (r = a->records; r; r = next) {
		next = r->next;
		agent_record_destroy(r);
	}
	free(a);
	ctx->astate->registry = NULL;
}
