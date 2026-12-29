/*
 * fyai_session.c - session commands (/clear, /compact, /model, /context)
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 *
 * One backend per command, shared between the interactive slash dispatcher
 * and the CLI verb forms (fyai clear|compact|context). A second, data-driven
 * family handles simple session settings (/effort, /theme, ...): each entry
 * points at a fyai_cfg field, optionally with an enum value list used for
 * both validation and tab completion. Request-shaping switches (/model, /api,
 * the reasoning options, /temperature) persist into the arena config through
 * the one commit path, so a continuation resumes on them; display settings
 * stay session-only and `config set` / `--set` remain the durable forms.
 */

/*
 * Many verbs report from here (compact, api, list, history, secret), so each
 * message names its own rather than taking one module prefix for the file.
 */
#define FYAI_MODULE FYAIEM_UNKNOWN

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <assert.h>
#include <alloca.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>

#include <libfytimui.h>

#include "commands.h"
#include "fyai_sink.h"
#include "fyai_pstatus.h"
#include "fyai.h"
#include "fyai_auth.h"
#include "fyai_catalog.h"
#include "fyai_cost.h"
#include "fyai_config.h"
#include "fyai_grammar.h"
#include "fyai_display.h"
#include "fyai_event.h"
#include "fyai_render.h"
#include "fyai_log.h"
#include "fyai_host.h"
#include "fyai_markdown.h"
#include "fyai_media.h"
#include "fyai_output.h"
#include "fyai_provider.h"
#include "fyai_branch.h"
#include "fyai_browser.h"
#include "fyai_agent.h"
#include "fyai_agents.h"
#include "fyai_session.h"
#include "fyai_sub.h"
#include "fyai_cmd.h"
#include "fyai_stream.h"
#include "fyai_transport_boot.h"
#include "fyai_transport_cfg.h"
#include "fyai_transport_client.h"
#include "fyai_xfer.h"
#include "fyai_ui.h"
#include "fyai_uimodel.h"
#include "fyai_storage.h"
#include "fyai_terminal.h"
#include "fyai_tools.h"
#include "fyai_turn.h"
#include "fyai_view.h"
#include "utils.h"
#include "fyai_remote.h"

/*
 * The catalogue entry for the active model, tolerating the wire-id rewrite
 * done at resolution (look up by name, then via the canonical id of the
 * offering). fy_invalid when the catalogue does not know the model.
 */
static fy_generic session_model_entry(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic catalog;

	catalog = fyai_catalog_effective(cfg->catalog, cfg->gb);
	return fyai_catalog_resolved_model(catalog, cfg->model);
}

long long fyai_context_window(struct fyai_ctx *ctx)
{
	return fy_get(session_model_entry(ctx), "context_window", 0LL);
}

static void session_reset_usage(struct fyai_ctx *ctx)
{
	ctx->usage->input = 0;
	ctx->usage->cached = 0;
	ctx->usage->cache_write = 0;
	ctx->usage->output = 0;
	ctx->usage->reasoning = 0;
	ctx->usage->total = 0;
	ctx->usage->cost = 0.0;
	ctx->usage->cost_est = 0.0;
	ctx->usage->calls = 0;
	ctx->usage->last_call_input = 0;
	ctx->usage->last_call_output = 0;
	ctx->usage->last_call_total = 0;
	ctx->usage->head = ctx->turn->last_message;
}

static void usage_sum_add(struct fyai_usage_sum *s, fy_generic u)
{
	double cost = fy_get(u, "cost", 0.0);

	s->input += fy_get(u, "input", 0LL);
	s->cached += fy_get(u, "cached", 0LL);
	s->cache_write += fy_get(u, "cache_write", 0LL);
	s->output += fy_get(u, "output", 0LL);
	s->reasoning += fy_get(u, "reasoning", 0LL);
	s->total += fy_get(u, "total", 0LL);
	s->cost += cost;
	if (fy_get(u, "est", (_Bool)false))
		s->cost_est += cost;
	s->calls++;
}

static int usage_value_cmp(const void *a, const void *b)
{
	fy_generic_value x = *(const fy_generic_value *)a;
	fy_generic_value y = *(const fy_generic_value *)b;

	return x < y ? -1 : x > y ? 1 : 0;
}

/*
 * A sub-agent that forked from the conversation starts its branch with the
 * turns of its parent. Those turns carry the usage of the parent, which the
 * parent counts already, so the walk of an agent stops at the first turn that
 * the conversation holds.
 */
void fyai_usage_agents(struct fyai_ctx *ctx, struct fyai_usage_sum *sum,
		       int *nagents)
{
	struct fyai_turn_stack own = { 0 };
	fy_generic_value *seen = NULL, v;
	const char *branch = fyai_ctx_branch(ctx), *nm;
	struct fyai_branch b;
	fy_generic entry, cur;
	size_t i, blen;
	int rc;

	memset(sum, 0, sizeof(*sum));
	*nagents = 0;
	if (!branch || !*branch)
		return;
	blen = strlen(branch);
	rc = fyai_turn_stack_init(&own, ctx->turn->last_message, fy_invalid);
	fyai_error_check(ctx, !rc, out,
			 "cannot total the usage of the sub-agents");
	if (own.count) {
		seen = malloc(own.count * sizeof(*seen));
		fyai_error_check(ctx, seen, out,
				 "cannot total the usage of the sub-agents");
		for (i = 0; i < own.count; i++)
			seen[i] = own.items[i].v;
		qsort(seen, own.count, sizeof(*seen), usage_value_cmp);
	}
	fy_foreach_key_value(nm, entry, ctx->bstate->branches) {
		if (fy_str_empty(nm) || !fyai_branch_is_below(nm, branch) ||
		    strncmp(nm + blen, "/agent:", 7) ||
		    !fyai_branch_decode(entry, &b))
			continue;
		(*nagents)++;
		fyai_turn_foreach(cur, b.head) {
			v = cur.v;
			if (seen && bsearch(&v, seen, own.count, sizeof(v),
					    usage_value_cmp))
				break;
			if (fy_is_valid(fy_get(fyai_turn_meta(cur), "usage")))
				usage_sum_add(sum, fy_get(fyai_turn_meta(cur),
							  "usage"));
		}
	}
out:
	free(seen);
	if (own.items)
		fyai_turn_stack_cleanup(&own);
}

/*
 * The counters total the usage that the turns of the conversation carry,
 * and what its sub-agents used on their branches. A head that moved since the
 * last total, by a resume, a checkout, or a reset, makes the first again from
 * the stored turns, so a session that starts from stored turns shows what
 * they cost. A new branch table makes the second again. A sub-agent counts
 * its own calls only: its stored chain starts with the conversation of its
 * parent.
 */
void fyai_usage_sync(struct fyai_ctx *ctx)
{
	struct fyai_usage_sum own;
	fy_generic cur, u;
	bool moved;

	if (ctx->cfg->tool_child)
		return;
	moved = ctx->usage->head.v != ctx->turn->last_message.v;
	if (moved) {
		memset(&own, 0, sizeof(own));
		fyai_turn_foreach(cur, ctx->turn->last_message) {
			u = fy_get(fyai_turn_meta(cur), "usage");
			if (fy_is_valid(u))
				usage_sum_add(&own, u);
		}
		ctx->usage->input = own.input;
		ctx->usage->cached = own.cached;
		ctx->usage->cache_write = own.cache_write;
		ctx->usage->output = own.output;
		ctx->usage->reasoning = own.reasoning;
		ctx->usage->total = own.total;
		ctx->usage->cost = own.cost;
		ctx->usage->cost_est = own.cost_est;
		ctx->usage->calls = own.calls;
		ctx->usage->head = ctx->turn->last_message;
	}
	if (moved || ctx->usage->agents_root.v != ctx->bstate->branches.v) {
		fyai_usage_agents(ctx, &ctx->usage->agents,
				  &ctx->usage->agent_count);
		ctx->usage->agents_root = ctx->bstate->branches;
	}
}

int fyai_session_clear(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;

	ctx->turn->last_message = fy_invalid;
	fyai_background_reset(ctx);
	fyai_branch_op_set(ctx, FYAI_BRANCH_OP_CLEAR, NULL);
	session_reset_usage(ctx);

	/*
	 * In a live request session re-seed the system prompt so the next
	 * turn starts a well-formed chain; the verb form has no transient
	 * builder and leaves seeding to the next prompt run's setup.
	 */
	if (ctx->transient->gb && fyai_cfg_makes_requests(cfg)) {
		ctx->turn->last_message = fyai_turn_append(ctx, fy_invalid,
			fy_sequence(fyai_make_system_message(ctx,
							     cfg->system_prompt)));
		ctx->turn->last_message = fy_gb_internalize(ctx->arena->gb,
						      ctx->turn->last_message);
	}

	if (fyai_publish_state(ctx))
		return -1;
	return fyai_request_identity_sync(ctx);
}

/*
 * What a compacted turn shows: the card of the command and, when the model
 * wrote one, the summary. Replay draws these in place of the messages of the
 * turn, which are the input of the model and not a user line.
 */
static fy_generic session_compact_display(struct fyai_ctx *ctx, fy_generic turn,
					  const char *hint, const char *summary)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic record;
	const char *line;

	line = hint && *hint ? fy_sprintfa("/compact %s", hint) : "/compact";
	record = fy_mapping(gb, "tag", "command", "markdown", line,
			    "output", "conversation compacted");
	turn = fyai_turn_append_display_output(ctx, turn, record);
	if (fy_str_empty(summary))
		return turn;
	record = fy_mapping(gb, "tag", "assistant", "markdown", summary,
			    "state", "finalized", "fragments", fy_seq_empty);
	return fyai_turn_append_display_output(ctx, turn, record);
}

static int session_compact_responses(struct fyai_ctx *ctx, const char *hint)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_buffered_request *req;
	struct fyai_event_loop *el;
	fy_generic prev_head, messages, input, request, response, output;
	fy_generic turn, meta;
	const char *body;
	char url[1024];
	bool endpoint_valid;
	int rc;

	req = NULL;
	rc = -1;
	response = fy_invalid;
	prev_head = ctx->turn->last_message;
	messages = fyai_turn_messages_since(ctx, prev_head, fy_invalid);
	input = fyai_grammar_input(ctx, messages);
	fyai_error_check(ctx, fy_is_valid(input), out,
			 "compact: cannot build the Responses input");

	request = fy_mapping(ctx->transient->gb,
		"model", cfg->model,
		"instructions", hint && *hint ?
			fy_stringf("%s\n\nWhen compacting, preserve information "
				   "relevant to: %s", cfg->system_prompt, hint) :
			fy_value(cfg->system_prompt),
		"input", input);
	if (fy_is_valid(ctx->tools) && fy_len(ctx->tools))
		request = fy_assoc(request, "tools", ctx->tools);
	fyai_error_check(ctx, fy_is_valid(request), out,
			 "compact: cannot build the Responses request");

	endpoint_valid = fyai_transport_compact_url(cfg, url, sizeof(url));
	fyai_error_check(ctx, endpoint_valid, out,
			 "compact: cannot derive the Responses compact endpoint from %s",
			 cfg->api_url);
	body = fyut_emit_request_body(ctx->transient->gb, request);
	fyai_error_check(ctx, body, out,
			 "compact: cannot encode the Responses request");

	if (cfg->conversation_logging)
		(void)fyai_log_generic(ctx, "conversation",
			fy_mapping(ctx->transient->gb,
				"kind", "request",
				"api", "responses-compact",
				"url", url,
				"body", request));

	fyai_xfer_set_endpoint(ctx, url, "compact");
	fyai_xfer_set_body(ctx, body);
	/* The compact request carries no chain: a refusal of it is an error. */
	ctx->turn->response_chain = FYAI_CHAIN_UNLINKED;
	req = fyai_buffered_request_submit(ctx, NULL, NULL);
	fyai_error_check(ctx, req, err_restore,
			 "compact: cannot submit the Responses request");

	el = fyai_ctx_loop(ctx);
	assert(el);
	while (!fyai_buffered_request_done(req)) {
		if (fyai_loop_interrupted(ctx->loop)) {
			fyai_event_interrupt_ack(ctx->loop);
			fyai_buffered_request_cancel(req);
		}
		rc = fyai_event_loop_step(el, -1);
		fyai_error_check(ctx, rc >= 0, err_collect,
				 "compact: the event loop failed");
	}
	rc = 0;
collect:
	response = fyai_buffered_request_collect(req);
	fyai_buffered_request_destroy(req);
	req = NULL;
restore:
	fyai_xfer_set_endpoint(ctx, NULL, NULL);
	fyai_xfer_set_body(ctx, NULL);
	if (rc < 0)
		goto out;

	response = fyai_report_diag(ctx, response);
	fyai_error_check(ctx, fy_is_valid(response) &&
			 !fy_is_null(response), out,
			 "compact: Responses compact request failed");
	if (cfg->conversation_logging)
		(void)fyai_log_generic(ctx, "conversation",
			fy_mapping(ctx->transient->gb,
				"kind", "response",
				"api", "responses-compact",
				"body", response));

	output = fy_get(response, "output");
	fyai_error_check(ctx, fy_is_sequence(output) && fy_len(output), out,
			 "compact: Responses compact returned no output");

	turn = fyai_turn_append(ctx, fy_invalid,
		fy_sequence(fyai_make_system_message(ctx, cfg->system_prompt)));
	fyai_error_check(ctx, fy_is_valid(turn), out,
			 "compact: cannot build the system turn");
	turn = fyai_turn_append(ctx, turn, output);
	fyai_error_check(ctx, fy_is_valid(turn), out,
			 "compact: cannot build the compacted turn");

	meta = fyai_turn_meta(turn);
	if (fy_is_invalid(meta) || fy_is_null(meta))
		meta = fy_map_empty;
	meta = fy_assoc(meta, "compacted_from", prev_head);
	/* Store the instructions needed to repeat the compaction. */
	if (hint && *hint)
		meta = fy_assoc(meta, "compact_instructions", hint);
	fyai_branch_op_set(ctx, FYAI_BRANCH_OP_COMPACT, NULL);
	turn = fy_assoc(turn, "metadata", meta);
	turn = session_compact_display(ctx, turn, hint, NULL);
	turn = fy_gb_internalize(ctx->arena->gb, turn);
	fyai_error_check(ctx, fy_is_valid(turn), out,
			 "compact: cannot store the compacted turn");

	ctx->turn->last_message = turn;
	session_reset_usage(ctx);
	rc = fyai_publish_state(ctx);
	fyai_error_check(ctx, !rc, out,
			 "compact: cannot publish the compacted turn");
	fyai_result(ctx, "conversation compacted (Responses API)\n");
	return 0;
err_collect:
	rc = -1;
	goto collect;
err_restore:
	rc = -1;
	goto restore;
out:
	if (req)
		fyai_buffered_request_destroy(req);
	return -1;
}

bool fyai_session_compact_v2(const struct fyai_cfg *cfg)
{
	return fyai_grammar_compacts(cfg) &&
		cfg->response_compaction_supported && cfg->chatgpt_auth;
}

static int session_compact_responses_v2(struct fyai_ctx *ctx,
					const char *hint)
{
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic prev_head, messages, compact_messages, message;
	fy_generic turn, result, provider_stream, provider, output, item, meta;
	const char *provider_name;
	const char *instructions;
	int rc;

	prev_head = ctx->turn->last_message;
	messages = fyai_turn_messages_since(ctx, prev_head, fy_invalid);
	fyai_error_check(ctx, fy_is_valid(messages), out,
			 "compact: cannot collect the Responses input");

	instructions = hint && *hint ?
		fy_sprintfa("%s\n\nWhen compacting, preserve information "
			    "relevant to: %s", cfg->system_prompt, hint) :
		cfg->system_prompt;
	compact_messages = fy_sequence(
		fyai_make_system_message(ctx, instructions));
	fy_foreach(message, messages) {
		if (fy_equal(fy_get(message, "role"), "system"))
			continue;
		compact_messages = fy_append(ctx->transient->gb,
					     compact_messages, message);
	}
	compact_messages = fy_append(ctx->transient->gb, compact_messages,
				     fy_mapping("type", "compaction_trigger"));
	fyai_error_check(ctx, fy_is_valid(compact_messages), out,
			 "compact: cannot build the Responses input trigger");

	turn = fyai_turn_append(ctx, fy_invalid, compact_messages);
	fyai_error_check(ctx, fy_is_valid(turn), out,
			 "compact: cannot build the Responses compaction turn");
	ctx->turn->compacting = true;
	result = fyai_run_turn(ctx, turn);
	ctx->turn->compacting = false;
	result = fyai_report_diag(ctx, result);
	fyai_error_check(ctx, fy_is_valid(result) &&
			 !fy_is_null(result), out,
			 "compact: Responses compaction request failed");

	provider_stream = fy_get(result, "provider_stream");
	provider = fyai_turn_provider(result);
	provider_name = fy_castp(&provider, "");
	output = fy_get(provider_stream, provider_name);
	fyai_error_check(ctx, fy_is_sequence(output) &&
			 fy_len(output) == 1, out,
			 "compact: Responses compaction returned invalid output");
	item = fy_get_at(output, 0);
	fyai_error_check(ctx, fy_equal(fy_get(item, "type"), "compaction"), out,
			 "compact: Responses compaction returned no compaction item");

	turn = fyai_turn_append(ctx, fy_invalid,
		fy_sequence(fyai_make_system_message(ctx, cfg->system_prompt)));
	fyai_error_check(ctx, fy_is_valid(turn), out,
			 "compact: cannot build the system turn");
	turn = fyai_turn_append(ctx, turn, output);
	fyai_error_check(ctx, fy_is_valid(turn), out,
			 "compact: cannot build the compacted turn");

	meta = fyai_turn_meta(turn);
	if (fy_is_invalid(meta) || fy_is_null(meta))
		meta = fy_map_empty;
	meta = fy_assoc(meta, "compacted_from", prev_head);
	if (hint && *hint)
		meta = fy_assoc(meta, "compact_instructions", hint);
	fyai_branch_op_set(ctx, FYAI_BRANCH_OP_COMPACT, NULL);
	turn = fy_assoc(turn, "metadata", meta);
	turn = session_compact_display(ctx, turn, hint, NULL);
	turn = fy_gb_internalize(ctx->arena->gb, turn);
	fyai_error_check(ctx, fy_is_valid(turn), out,
			 "compact: cannot store the compacted turn");

	ctx->turn->last_message = turn;
	session_reset_usage(ctx);
	rc = fyai_publish_state(ctx);
	fyai_error_check(ctx, !rc, out,
			 "compact: cannot publish the compacted turn");
	fyai_result(ctx, "conversation compacted (Responses API)\n");
	return 0;
out:
	return -1;
}

static fy_generic session_compact_source(struct fyai_ctx *ctx,
					 fy_generic messages);

/* Compact when the prompt reaches compact/threshold percent of the window. */
int fyai_session_auto_compact(struct fyai_ctx *ctx)
{
	struct fyai_context_prompt p;
	long long window;

	if (ctx->cfg->compact_threshold <= 0 || ctx->turn->compacting)
		return 0;
	window = fyai_context_window(ctx);
	if (window <= 0 || fy_is_invalid(ctx->turn->last_message) ||
	    fy_is_null(ctx->turn->last_message))
		return 0;

	fyai_context_prompt_at(ctx, ctx->turn->last_message, &p);
	if (p.prompt * 100 < window * ctx->cfg->compact_threshold)
		return 0;

	fyai_result(ctx, "context at %lld%%: compacting automatically\n",
		    p.prompt * 100 / window);
	return fyai_session_compact(ctx, NULL);
}

int fyai_session_compact(struct fyai_ctx *ctx, const char *hint)
{
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic prev_head, turn, v, msgs, m, meta, content;
	fy_generic all, source, base;
	const char *summary;
	bool tools_save, shell_save;
	size_t n;

	if (!fyai_credential_available(ctx)) {
		fyai_error(ctx, "compact: no API key or ChatGPT login is available");
		return -1;
	}
	if (fy_is_invalid(ctx->turn->last_message) ||
	    fy_is_null(ctx->turn->last_message)) {
		fyai_result(ctx, "compact: nothing to compact\n");
		return 0;
	}
	assert(ctx->transient->gb);

	if (cfg->chatgpt_auth)
		cfg->response_compaction_supported = false;

	if (fyai_session_compact_v2(cfg))
		return session_compact_responses_v2(ctx, hint);

	if (fyai_grammar_compacts(cfg) &&
	    cfg->response_compaction_supported)
		return session_compact_responses(ctx, hint);

	prev_head = ctx->turn->last_message;

	/* Bound the history but retain the real head in compacted_from. */
	base = prev_head;
	all = fyai_turn_messages_since(ctx, prev_head, fy_invalid);
	if (fy_is_valid(all)) {
		source = session_compact_source(ctx, all);
		if (fy_not_equal(source, all)) {
			base = fyai_turn_append(ctx, fy_invalid, source);
			if (fy_is_invalid(base))
				base = prev_head;
		}
	}

	turn = fyai_turn_append(ctx, base,
		fy_sequence(fy_mapping(ctx->arena->gb,
			"role", "user",
			"content", fy_stringf(
				"Summarize this conversation for continuation: decisions "
				"made, current state, and open items. Be complete but "
				"concise; the summary will replace the conversation "
				"history.%s%s",
				hint && *hint ? " Focus on: " : "",
				hint ? hint : ""))));
	if (fy_is_invalid(turn))
		return -1;

	/* One-off summary call: no tools. */
	tools_save = cfg->enable_tools;
	shell_save = cfg->enable_builtin_shell;
	cfg->enable_tools = false;
	cfg->enable_builtin_shell = false;
	ctx->turn->compacting = true;
	v = fyai_run_turn(ctx, turn);
	ctx->turn->compacting = false;
	cfg->enable_tools = tools_save;
	cfg->enable_builtin_shell = shell_save;
	/* The loop carries why it failed on the result; without this a ^C here
	 * reported the generic failure below instead of "interrupted". */
	v = fyai_report_diag(ctx, v);
	if (fy_is_invalid(v) || fy_is_null(v)) {
		fyai_error(ctx, "compact: summary request failed");
		return -1;
	}

	/* The final assistant message of the final turn is the summary. */
	msgs = fy_get(v, "messages", fy_seq_empty);
	n = fy_len(msgs);
	m = n ? fy_get_at(msgs, n - 1) : fy_invalid;
	content = fy_get(m, "content");
	summary = fy_castp(&content, "");
	if (!*summary) {
		fyai_error(ctx, "compact: empty summary");
		return -1;
	}

	/*
	 * Restart the chain: system turn, then the summary as canonical user
	 * content (provider-agnostic, replays anywhere). The old head is kept
	 * reachable in the metadata-events layer for provenance.
	 */
	turn = fyai_turn_append(ctx, fy_invalid,
		fy_sequence(fyai_make_system_message(ctx, cfg->system_prompt)));
	turn = fyai_turn_append(ctx, turn,
		fy_sequence(fy_mapping(ctx->arena->gb,
			"role", "user",
			"content", fy_stringf(
				"Summary of prior conversation:\n\n%s", summary))));
	if (fy_is_invalid(turn))
		return -1;

	meta = fyai_turn_meta(turn);
	if (fy_is_invalid(meta) || fy_is_null(meta))
		meta = fy_map_empty;
	meta = fy_assoc(meta, "compacted_from", prev_head);
	/* Store the instructions needed to repeat the compaction. */
	if (hint && *hint)
		meta = fy_assoc(meta, "compact_instructions", hint);
	fyai_branch_op_set(ctx, FYAI_BRANCH_OP_COMPACT, NULL);
	turn = fy_assoc(turn, "metadata", meta);
	turn = session_compact_display(ctx, turn, hint, summary);

	turn = fy_gb_internalize(ctx->arena->gb, turn);
	if (fy_is_invalid(turn))
		return -1;
	ctx->turn->last_message = turn;
	ctx->usage->last_call_input = 0;
	ctx->usage->last_call_output = 0;
	ctx->usage->last_call_total = 0;

	if (fyai_publish_state(ctx))
		return -1;
	fyai_result(ctx, "conversation compacted\n");
	return 0;
}

#define SESSION_TITLE_PROMPT \
	"Write a short title for this conversation: what it is about, in the " \
	"language of the conversation. Answer with the title alone, on one " \
	"line, with no quotes and no final period."
#define SESSION_SUMMARY_PROMPT \
	"Summarize this conversation in a short paragraph: the goal, what was " \
	"done, and what is open. Answer with the summary alone."
#define SESSION_TITLE_MAX 60

/* Read non-empty string @key from config `title` section, or return @dflt. */
static const char *session_title_key(const struct fyai_cfg *cfg,
				     const char *key, const char *dflt)
{
	fy_generic g = fy_get(fy_get(cfg->config_doc, "title", fy_invalid),
			      key, fy_invalid);

	return fy_is_string(g) && !fy_empty(g) ?
	       fy_gb_intern_string(cfg->gb, fy_castp(&g, "")) : dflt;
}

/*
 * Run a side-channel model prompt @instruction over the current conversation
 * with tools and durable checkpointing disabled, leaving branch head intact.
 * Returns the response text interned in @gb, or NULL on error.
 */
static const char *session_ask(struct fyai_ctx *ctx,
			       struct fy_generic_builder *gb,
			       const char *instruction)
{
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic head = ctx->turn->last_message, all, source, base, turn, v;
	fy_generic msgs, m, content, text;
	bool tools_save = cfg->enable_tools;
	bool shell_save = cfg->enable_builtin_shell;
	bool durable_save = cfg->durable;
	size_t n;

	/* Truncate history to compaction budget before prompting. */
	base = head;
	all = fyai_turn_messages_since(ctx, head, fy_invalid);
	if (fy_is_valid(all)) {
		source = session_compact_source(ctx, all);
		if (fy_not_equal(source, all)) {
			base = fyai_turn_append(ctx, fy_invalid, source);
			if (fy_is_invalid(base))
				base = head;
		}
	}
	turn = fyai_turn_append(ctx, base,
		fy_sequence(fy_mapping(ctx->arena->gb, "role", "user",
				       "content", fy_value(ctx->arena->gb,
							   instruction))));
	fyai_error_check(ctx, fy_is_valid(turn), err,
			 "title: cannot build the request");
	cfg->enable_tools = false;
	cfg->enable_builtin_shell = false;
	/* Disable durable checkpointing to avoid publishing synthetic turn. */
	cfg->durable = false;
	ctx->turn->compacting = true;
	v = fyai_run_turn(ctx, turn);
	ctx->turn->compacting = false;
	cfg->enable_tools = tools_save;
	cfg->enable_builtin_shell = shell_save;
	cfg->durable = durable_save;
	/* Restore conversation head; discard synthetic title/summary turn. */
	ctx->turn->last_message = head;
	v = fyai_report_diag(ctx, v);
	fyai_error_check(ctx, fy_is_valid(v) && !fy_is_null(v), err,
			 "title: the request failed");
	msgs = fy_get(v, "messages", fy_seq_empty);
	n = fy_len(msgs);
	m = n ? fy_get_at(msgs, n - 1) : fy_invalid;
	content = fy_get(m, "content", fy_invalid);
	text = fyai_media_text(gb, content);
	fyai_error_check(ctx, fy_is_string(text) && !fy_empty(text), err,
			 "title: the model gave no text");
	return fy_gb_intern_string(gb, fy_castp(&text, ""));
err:
	return NULL;
}

/*
 * Normalize @text in place to a single-line title: truncate at first newline
 * and @max UTF-8 codepoints, stripping surrounding whitespace, quotes, and '.'.
 */
static void session_title_clean(char *text, size_t max)
{
	char *start = text, *end;
	size_t i, chars;

	text[strcspn(text, "\n")] = '\0';
	while (*start && (isspace((unsigned char)*start) || *start == '"' ||
			  *start == '\'' || *start == '`' || *start == '#'))
		start++;
	memmove(text, start, strlen(start) + 1);
	for (i = chars = 0; text[i]; i++)
		if (((unsigned char)text[i] & 0xc0) != 0x80 && ++chars > max)
			break;
	text[i] = '\0';
	end = text + strlen(text);
	while (end > text && (isspace((unsigned char)end[-1]) ||
			      end[-1] == '"' || end[-1] == '\'' ||
			      end[-1] == '`' || end[-1] == '.'))
		*--end = '\0';
}

int fyai_session_title(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		       const char *text, bool summary, const char **titlep,
		       const char **summaryp)
{
	long long max = fy_get(fy_get(ctx->cfg->config_doc, "title", fy_invalid),
			       "max_chars", (long long)SESSION_TITLE_MAX);
	const char *answer;
	char *title;
	int rc;

	*titlep = NULL;
	*summaryp = NULL;
	if (max < 8 || max > 200)
		max = SESSION_TITLE_MAX;
	if (text && *text) {
		title = strdup(text);
	} else {
		fyai_error_check(ctx, fyai_credential_available(ctx), err,
				 "title: no API key or ChatGPT login is available");
		fyai_error_check(ctx, fy_is_valid(ctx->turn->last_message) &&
				 !fy_is_null(ctx->turn->last_message), err,
				 "title: the conversation is empty; give the "
				 "title as text");
		answer = session_ask(ctx, gb, session_title_key(ctx->cfg,
				"prompt", SESSION_TITLE_PROMPT));
		if (!answer)
			return -1;
		title = strdup(answer);
	}
	fyai_error_check(ctx, title, err, "title: out of memory");
	session_title_clean(title, (size_t)max);
	fyai_error_check(ctx, *title, err_title, "title: the title is empty");

	if (ctx->bstate->session_unstored) {
		/* Defer persistence until the branch's first publish. */
		ctx->bstate->desc = fy_value(ctx->arena->gb, title);
		rc = 0;
	} else {
		rc = fyai_branch_describe(ctx, NULL, title);
	}
	if (rc)
		goto err_title;
	*titlep = fy_gb_intern_string(gb, title);
	free(title);

	if (summary && !text) {
		*summaryp = session_ask(ctx, gb, session_title_key(ctx->cfg,
				"summary_prompt", SESSION_SUMMARY_PROMPT));
		if (!*summaryp)
			return -1;
	}
	return 0;
err_title:
	free(title);
err:
	return -1;
}

/* Fixed child fd numbers for credential transport in the title subprocess. */
#define SESSION_TITLE_AGENT_FD	3
#define SESSION_TITLE_CTL_FD	4
#define SESSION_TITLE_SYNC_FD	5

/*
 * Child exec helper: dup credential transport fds to fixed slots, close all
 * other fds, attach transport, and exec self. Does not return.
 */
static void session_title_exec(struct fyai_ctx *ctx, const char *const *argv,
			       int agent, int ctl, int sync)
{
	int high = 64, null;

	if (ctx->transport->client) {
		agent = fcntl(agent, F_DUPFD, high);
		ctl = fcntl(ctl, F_DUPFD, high);
		sync = fcntl(sync, F_DUPFD, high);
		if (agent < 0 || ctl < 0 || sync < 0)
			_exit(126);
	}
	fyai_loop_restore_signal_mask(ctx->loop);
	null = open("/dev/null", O_RDWR);
	if (null >= 0) {
		dup2(null, 0);
		dup2(null, 1);
		dup2(null, 2);
	}
	if (ctx->transport->client &&
	    (dup2(agent, SESSION_TITLE_AGENT_FD) < 0 ||
	     dup2(ctl, SESSION_TITLE_CTL_FD) < 0 ||
	     dup2(sync, SESSION_TITLE_SYNC_FD) < 0))
		_exit(126);
	fyai_close_fds_from(ctx->transport->client ? SESSION_TITLE_SYNC_FD + 1 : 3);
	if (ctx->transport->client) {
		if (fyai_transport_worker_attach(SESSION_TITLE_SYNC_FD,
						 SESSION_TITLE_AGENT_FD,
						 SESSION_TITLE_CTL_FD))
			_exit(126);
		close(SESSION_TITLE_SYNC_FD);
	}
	(void)fyai_exec_self(argv);
	_exit(127);
}

void fyai_session_title_auto(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	const char *branch = fyai_ctx_branch(ctx);
	const char *argv[9] = { "fyai", "--color", "off", "-b", branch };
	int argc = 5, n;
	fy_generic tc = fy_get(cfg->config_doc, "title", fy_invalid);
	const size_t plen = sizeof(FYAI_BRANCH_SESSION_PREFIX);
	pid_t pid, grand = -1;
	int fds[2], agent[2] = { -1, -1 }, ctl[2] = { -1, -1 };
	int sync[2] = { -1, -1 }, i;
	/* Non-interactive runs tear down the credential supervisor on exit, so
	 * run the title child synchronously instead of double-forking. */
	bool direct = !cfg->interactive && ctx->transport->client;
	ssize_t got;

	if (ctx->turn->title_tried || cfg->agent_child || cfg->transient ||
	    !fy_get(tc, "auto", false) || ctx->bstate->session_unstored ||
	    (fy_is_valid(ctx->bstate->desc) && !fy_empty(ctx->bstate->desc)) ||
	    !branch || strncmp(branch, FYAI_BRANCH_SESSION_PREFIX "/", plen) ||
	    !fyai_exec_self_available())
		return;
	ctx->turn->title_tried = true;
	/* Forward active CLI/session model override in case branch omits it. */
	if (cfg->model && *cfg->model) {
		argv[argc++] = "-m";
		argv[argc++] = cfg->model;
	}
	argv[argc++] = "title";
	argv[argc] = NULL;
	fds[0] = fds[1] = -1;
	n = fyai_host_pipe(fds);
	/* Under credential isolation, allocate dedicated worker channels. */
	if (!n && ctx->transport->client)
		n = fyai_host_seqpacket_pair(agent) ||
		    fyai_host_seqpacket_pair(ctl) || fyai_host_pipe(sync);
	if (n) {
		fyai_diag_tracef(fyai_ctx_diag(ctx),
				 "title", "channels: %s", strerror(errno));
		goto out;
	}
	pid = fork();
	if (pid < 0) {
		fyai_diag_tracef(fyai_ctx_diag(ctx),
				 "title", "fork: %s", strerror(errno));
		goto out;
	}
	if (!pid) {
		/* Double-fork to detach grandchild and report PID via pipe. */
		if (!direct) {
			setsid();
			grand = fork();
			if (grand) {
				got = write(fds[1], &grand, sizeof(grand));
				_exit(got == (ssize_t)sizeof(grand) ? 0 : 1);
			}
		}
		session_title_exec(ctx, argv, agent[0], ctl[0], sync[0]);
	}
	if (direct) {
		grand = pid;
	} else {
		while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
			;
		got = read(fds[0], &grand, sizeof(grand));
		if (got != (ssize_t)sizeof(grand)) {
			fyai_diag_tracef(fyai_ctx_diag(ctx),
					"title", "'%s' not titled: no process", branch);
			goto out;
		}
	}
	if (ctx->transport->client &&
	    fyai_transport_worker_admit(ctx->transport, grand, agent[1], ctl[1],
					sync[1])) {
		fyai_diag_tracef(fyai_ctx_diag(ctx),
				"title", "'%s' not titled: the transport did not "
				 "admit process %d", branch, (int)grand);
		(void)kill(grand, SIGKILL);
		if (direct)
			(void)waitpid(grand, NULL, 0);
		goto out;
	}
	fyai_diag_tracef(fyai_ctx_diag(ctx),
			"title", "'%s' titled by process %d", branch, (int)grand);
	if (direct)
		while (waitpid(grand, NULL, 0) < 0 && errno == EINTR)
			;
out:
	for (i = 0; i < 2; i++) {
		if (fds[i] >= 0)
			close(fds[i]);
		if (agent[i] >= 0)
			close(agent[i]);
		if (ctl[i] >= 0)
			close(ctl[i]);
		if (sync[i] >= 0)
			close(sync[i]);
	}
}

/*
 * Persist a session switch into the arena config through the one commit
 * path (validate -> commit -> publish root); under --transient the publish
 * stays in the in-memory overlay. The session already runs on the new
 * value, so a failed persist only warns. @value is spliced verbatim into a
 * YAML flow document, so string values must arrive single-quoted.
 */
static void session_persist(struct fyai_ctx *ctx, const char *key,
			    const char *value)
{
	if (fyai_config_set(ctx, key, value))
		fyai_warning(ctx, "%s: could not persist to config", key);
}

/*
 * Persist the active model, pinned to the resolved provider (provider/model
 * form) when the catalogue knows it, so the continuation re-resolves onto
 * the same provider's offering. `api`/`api_url` are re-derived from the
 * catalogue as part of the same commit (config_doc_sync_derived_api, hooked
 * into catalog_sync_config_doc) whenever the model lands on a known
 * catalogue entry, so they need no persisting here.
 */
static void session_persist_model(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic catalog;
	bool pin;

	if (!cfg->model || !*cfg->model)
		return;
	catalog = fyai_catalog_effective(cfg->catalog, cfg->gb);
	/* The provider of a local program names it: claude-code/MODEL. */
	pin = cfg->provider && *cfg->provider &&
	      (fyai_api_local(cfg->api_mode) ||
	       fy_is_valid(fyai_catalog_provider(catalog, cfg->provider)));
	session_persist(ctx, "model", pin ?
			fy_sprintfa("'%s/%s'", cfg->provider, cfg->model) :
			fy_sprintfa("'%s'", cfg->model));
}

/*
 * ChatGPT subscription auth stands in for an API key, but only for a model that
 * it can serve. It is usable when the session runs on it, when the user pinned
 * it, or in auto mode when a login is stored.
 */
static bool session_chatgpt_capable(struct fyai_ctx *ctx,
				    const struct fyai_cfg *tmp)
{
	const struct fyai_cfg *cfg = ctx->cfg;
	const char *why;

	if (!tmp->provider || fy_not_equal(tmp->provider, "openai"))
		return false;
	if (!fyai_grammar(tmp)->chatgpt)
		return false;
	if (cfg->auth_mode == FYAI_AUTH_CHATGPT || cfg->chatgpt_auth)
		return true;
	if (cfg->auth_mode != FYAI_AUTH_AUTO ||
	    fyai_auth_chatgpt_eligible(tmp, &why))
		return false;
	if (ctx->transport->client)
		return fyai_transport_have_source(ctx->transport,
						  FYAI_AUTH_CHATGPT_REF);
	return fyai_auth_login_available(ctx->cred);
}

/*
 * The login that the transport holds serves only the models it can. Another
 * model goes back to the provider's own credential source.
 */
static void session_login_ref(struct fyai_cfg *tmp)
{
	const char *why;

	if (fyai_auth_uses_transport(tmp) &&
	    fyai_auth_chatgpt_eligible(tmp, &why))
		tmp->api_key_ref = NULL;
}

/*
 * A change of model leaves the prompt cache behind: the conversation goes to
 * the new model at the full input price, where the old model would have read
 * it from its cache. Keep what that costs until the next call ends.
 */
static void session_switch_estimate(struct fyai_ctx *ctx,
				    struct fyai_cfg *to)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_context_prompt prompt;
	struct fyai_switch_cost cost;
	struct fyai_pricing from_price, to_price;

	ctx->usage->switch_pending = false;
	if (fy_is_invalid(ctx->turn->last_message) || !cfg->model || !to->model ||
	    (!strcmp(cfg->model, to->model) &&
	     !strcmp(cfg->provider ? cfg->provider : "",
		     to->provider ? to->provider : "")))
		return;
	fyai_context_prompt_at(ctx, ctx->turn->last_message, &prompt);
	if (prompt.prompt <= 0 ||
	    !fyai_pricing_lookup(cfg, cfg->provider, cfg->model, &from_price) ||
	    !fyai_pricing_lookup(to, to->provider, to->model, &to_price))
		return;
	fyai_pricing_switch(&from_price, &to_price, prompt.prompt, &cost);
	ctx->usage->switch_prefix = prompt.prompt;
	ctx->usage->switch_fresh = cost.fresh;
	ctx->usage->switch_stay = cost.stay;
	ctx->usage->switch_pending = true;
}

static int session_model(struct fyai_ctx *ctx, const char *name, bool live,
			 bool persist)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_cfg tmp;
	const struct fyai_grammar *stored;
	const char *env_key;
	bool grammar_changed;

	/*
	 * Resolve into a scratch copy so a failed switch leaves the session
	 * untouched. Endpoint/provider/max_tokens are re-derived; the api key
	 * only when it was not explicitly supplied.
	 */
	tmp = *cfg;
	tmp.model = fy_gb_intern_string(cfg->gb, name);
	tmp.api_url = NULL;
	tmp.provider = NULL;
	tmp.max_tokens = DEFAULT_MAX_TOKENS;
	if (!tmp.api_key_explicit)
		tmp.api_key = NULL;

	if (fyai_config_resolve_model(&tmp))
		return -1;
	if (fyai_config_grammar_gate(&tmp))
		return -1;
	session_login_ref(&tmp);
	/* Only a live session sends the next request with it. */
	if (live && (!fyai_cfg_session_mode(cfg) || !persist) &&
	    !fyai_transport_have_credential(ctx->transport, &tmp) &&
	    !session_chatgpt_capable(ctx, &tmp)) {
		env_key = tmp.provider ?
			fyai_config_provider_env_key(tmp.gb, tmp.provider) :
			NULL;
		fyai_error(ctx, "model: no API key for provider '%s' "
			   "(set %s, --api-key, or the secret api-key/%s)",
			   tmp.provider ? tmp.provider : "?",
			   env_key ? env_key : "<PROVIDER>_API_KEY",
			   tmp.provider ? tmp.provider : "PROVIDER");
		return -1;
	}

	session_switch_estimate(ctx, &tmp);
	/*
	 * A switch to or from a local program changes the grammar with the
	 * model; the stored grammar follows, or the next run keeps the old one.
	 */
	stored = fyai_grammar_find(fy_get(cfg->config_doc, "api", ""));
	grammar_changed = (fyai_api_local(tmp.api_mode) ||
			   (stored && stored->cli)) &&
			  (!stored || stored->mode != tmp.api_mode);
	*cfg = tmp;

	/* Re-derive ChatGPT subscription routing (endpoint + token) for the
	 * new model; resolve returns early and harmlessly when an API key is
	 * in use. */
	cfg->chatgpt_auth = false;
	if (live && fyai_auth_resolve(ctx))
		return -1;

	/* Rebuild the derived request state when a live session exists. */
	if (fyai_request_state_apply(ctx))
		return -1;

	if (!persist)
		return 0;
	session_persist_model(ctx);
	if (grammar_changed)
		session_persist(ctx, "api", fyai_api_to_string(cfg->api_mode));
	return 0;
}

int fyai_session_model(struct fyai_ctx *ctx, const char *name, bool live)
{
	return session_model(ctx, name, live, true);
}

int fyai_session_model_use(struct fyai_ctx *ctx, const char *name)
{
	return session_model(ctx, name, true, false);
}

int fyai_session_api(struct fyai_ctx *ctx, const char *arg, bool live)
{
	struct fyai_cfg *cfg = ctx->cfg;
	const struct fyai_grammar *grammar;
	struct fyai_cfg tmp;
	enum fyai_api_mode mode;
	fy_generic catalog;
	fy_generic prov;
	const char *env_key;

	if (!arg || !*arg)
		return 0;

	grammar = fyai_grammar_find(arg);
	if (!grammar) {
		fyai_error(ctx, "api: unknown grammar '%s' (" FYAI_GRAMMAR_NAMES ")",
			   arg);
		return -1;
	}
	mode = grammar->mode;
	if (mode == cfg->api_mode)
		return 0;

	/*
	 * Resolve into a scratch copy so a failed switch leaves the session
	 * untouched. Pin the current provider (when the catalogue knows it) so
	 * the switch re-targets the same provider's endpoint for the new
	 * grammar instead of re-routing the model to its canonical provider;
	 * the key is re-derived only when it was not explicitly supplied.
	 */
	tmp = *cfg;
	tmp.api_mode = mode;
	tmp.api_url = NULL;
	if (!tmp.api_key_explicit)
		tmp.api_key = NULL;

	catalog = fyai_catalog_effective(cfg->catalog, cfg->gb);
	prov = fyai_catalog_provider(catalog,
				     cfg->provider ? cfg->provider : "");
	if (fy_is_valid(prov))
		tmp.model = fy_gb_intern_string(cfg->gb,
				fy_sprintfa("%s/%s", cfg->provider,
					    cfg->model));
	tmp.provider = NULL;

	if (fyai_config_resolve_model(&tmp))
		return -1;
	/* The resolver falls back to a grammar the provider does offer; an
	 * explicit switch must not silently land somewhere else. */
	if (tmp.api_mode != mode) {
		fyai_error(ctx, "api: provider '%s' does not offer %s",
			   cfg->provider ? cfg->provider : "?",
			   grammar->name);
		return -1;
	}
	if (fyai_config_grammar_gate(&tmp))
		return -1;
	session_login_ref(&tmp);
	/* Only a live session sends the next request with it. */
	if (live && !fyai_cfg_session_mode(cfg) &&
	    !fyai_transport_have_credential(ctx->transport, &tmp) &&
	    !session_chatgpt_capable(ctx, &tmp)) {
		env_key = tmp.provider ?
			fyai_config_provider_env_key(tmp.gb, tmp.provider) :
			NULL;
		fyai_error(ctx, "api: no API key for provider '%s' "
			   "(set %s, --api-key, or the secret api-key/%s)",
			   tmp.provider ? tmp.provider : "?",
			   env_key ? env_key : "<PROVIDER>_API_KEY",
			   tmp.provider ? tmp.provider : "PROVIDER");
		return -1;
	}

	*cfg = tmp;

	/* Re-derive ChatGPT subscription routing for the new grammar; resolve
	 * returns early and harmlessly when an API key is in use. */
	cfg->chatgpt_auth = false;
	if (live && fyai_auth_resolve(ctx))
		return -1;

	/* Rebuild the derived request state when a live session exists. */
	if (fyai_request_state_apply(ctx))
		return -1;

	/*
	 * Persist the provider-pinned model, then the grammar and its resolved
	 * endpoint, so the continuation stays on the provider this switch
	 * re-targeted. api_url is persisted explicitly here (rather than via
	 * the model-change catalogue sync, which only fires when the model
	 * itself changes) since an /api switch alone moves the endpoint.
	 *
	 * The model goes first because each persist is its own commit: pinning
	 * the model is a model change, and that re-derives the grammar and the
	 * endpoint from the provider. Persisted after it, this switch's own
	 * values are what remain.
	 */
	session_persist_model(ctx);
	session_persist(ctx, "api",
			fy_sprintfa("'%s'", fyai_api_to_string(cfg->api_mode)));
	if (cfg->api_url && *cfg->api_url)
		session_persist(ctx, "api_url",
				fy_sprintfa("'%s'", cfg->api_url));

	fyai_result(ctx, "api: %s (model %s, provider %s, url %s)\n",
	       fyai_api_to_string(cfg->api_mode),
	       cfg->model ? cfg->model : "",
	       cfg->provider ? cfg->provider : "?",
	       cfg->api_url ? cfg->api_url : "?");
	return 0;
}

/*
 * Cheap token estimate with no tokenizer: canonical bytes / 4, plus a small
 * per-message overhead. Good enough for a fill gauge.
 */
static long long session_est_bytes(fy_generic v)
{
	enum fy_generic_type t;
	const char *s;
	long long sum;
	size_t i, n;
	fy_generic item;
	fy_generic key;

	t = fy_generic_get_type(v);
	switch (t) {
	case FYGT_STRING:
		s = fy_castp(&v, "");
		return (long long)strlen(s);
	case FYGT_SEQUENCE:
		sum = 0;
		fy_foreach(item, v)
			sum += 2 + session_est_bytes(item);
		return sum;
	case FYGT_MAPPING:
		sum = 0;
		n = fy_generic_mapping_get_pair_count(v);
		for (i = 0; i < n; i++) {
			key = fy_generic_mapping_get_at_key(v, i);
			s = fy_castp(&key, "");
			/* An image counts as its reference, not its bytes. */
			if (fyai_media_part_is_image(v) && !strcmp(s, "data"))
				continue;
			sum += 4 + (long long)strlen(s) +
			       session_est_bytes(
					fy_generic_mapping_get_at_value(v, i));
		}
		return sum;
	default:
		return 8;
	}
}

static long long session_estimate_tokens_at(fy_generic head)
{
	fy_generic cur, msgs;
	long long bytes, nmsg;

	bytes = 0;
	nmsg = 0;
	fyai_turn_foreach(cur, head) {
		msgs = fy_get(cur, "messages", fy_seq_empty);
		nmsg += (long long)fy_len(msgs);
		bytes += session_est_bytes(msgs);
	}
	return bytes / 4 + nmsg * 4;
}

/*
 * Bound compaction input. Elide oversized content, then drop the oldest
 * messages. Preserve message roles and tool-call keys.
 */
static fy_generic session_compact_source(struct fyai_ctx *ctx,
					 fy_generic messages)
{
	struct fy_generic_builder *gb = ctx->transient->gb;
	fy_generic out, trimmed, m, role, marker;
	long long window, budget, cap, total, bytes;
	size_t i, count, first;
	bool has_system;

	window = fyai_context_window(ctx);
	if (window <= 0)
		return messages;

	/*
	 * Leave the output allowance plus a wide margin: the estimate is
	 * bytes/4, which understates a token-dense history.
	 */
	budget = window - (ctx->cfg->max_tokens > 0 ? ctx->cfg->max_tokens : 0);
	budget = budget * 3 / 4;
	if (budget <= 0)
		return messages;
	if (session_est_bytes(messages) / 4 <= budget)
		return messages;

	cap = budget / 8;
	out = fy_seq_empty;
	fy_foreach(m, messages) {
		bytes = session_est_bytes(m);
		if (bytes / 4 > cap) {
			role = fy_get(m, "role");
			marker = fy_stringf(
				"[fyai: %lld bytes of %s content were elided to "
				"compact an over-full conversation]",
				bytes, fy_castp(&role, "message"));
			m = fy_assoc(gb, m, "content", marker);
		}
		out = fy_append(gb, out, m);
	}

	count = fy_len(out);
	has_system = count &&
		     fy_equal(fy_get(fy_get_at(out, 0), "role"), "system");
	first = has_system ? 1 : 0;

	total = session_est_bytes(out) / 4;
	i = first;
	while (i < count && total > budget) {
		total -= session_est_bytes(fy_get_at(out, i)) / 4;
		i++;
	}
	/* Never start the remainder on a tool result whose call was dropped. */
	while (i < count &&
	       fy_equal(fy_get(fy_get_at(out, i), "role"), "tool"))
		i++;

	if (i > first) {
		trimmed = fy_seq_empty;
		if (has_system)
			trimmed = fy_append(gb, trimmed, fy_get_at(out, 0));
		trimmed = fy_append(gb, trimmed, fy_mapping(gb,
			"role", "user",
			"content", fy_stringf(
				"[fyai: %zu earlier messages were dropped to "
				"compact an over-full conversation]",
				i - first)));
		for (; i < count; i++)
			trimmed = fy_append(gb, trimmed, fy_get_at(out, i));
		out = trimmed;
	}

	out = fy_gb_internalize(gb, out);
	return fy_is_invalid(out) ? messages : out;
}

/* Return the latest measured input-token count, and where it came from. */
static long long session_last_usage(struct fyai_ctx *ctx,
				    enum fyai_context_source *srcp)
{
	enum fyai_context_source source;
	fy_generic cur, usage;
	long long input;

	source = FYAICS_NONE;
	input = 0;
	if (ctx->usage->last_call_input) {
		source = FYAICS_LAST_CALL;
		input = ctx->usage->last_call_input;
		goto out;
	}
	fyai_turn_foreach(cur, ctx->turn->last_message) {
		usage = fy_get(fyai_turn_meta(cur), "usage");
		input = fy_get(usage, "input", 0LL);
		if (input) {
			source = FYAICS_STORED;
			goto out;
		}
	}
	input = 0;
out:
	if (srcp)
		*srcp = source;
	return input;
}

const char *fyai_context_source_name(enum fyai_context_source source)
{
	switch (source) {
	case FYAICS_LAST_CALL:
		return "last call";
	case FYAICS_STORED:
		return "stored";
	default:
		return "none";
	}
}

long long fyai_context_output_tokens(struct fyai_ctx *ctx, long long prompt,
				     long long window)
{
	long long room, max;

	max = ctx->cfg->max_tokens > 0 ? ctx->cfg->max_tokens : 0;
	if (window <= 0 || max <= 0)
		return max;

	/* Keep the configured allowance when the prompt does not fit. */
	room = window - prompt;
	if (room > 0 && max > room)
		return room;
	return max;
}

void fyai_context_prompt_at(struct fyai_ctx *ctx, fy_generic head,
			    struct fyai_context_prompt *out)
{
	out->measured = session_last_usage(ctx, &out->source);
	out->estimated = session_estimate_tokens_at(head);
	/* Prefer a measured value on ties; the estimate overshoots it. */
	out->from_estimate = out->source == FYAICS_NONE ||
			     out->estimated > out->measured;
	out->prompt = out->from_estimate ? out->estimated : out->measured;
}

/* Render the measured and estimated prompt sizes. */
static fy_generic session_prompt_text(struct fyai_ctx *ctx,
				      const struct fyai_context_prompt *p)
{
	fy_generic text;

	if (p->source == FYAICS_NONE)
		text = fy_stringf("~%lld tokens (estimate; none measured yet)",
				  p->estimated);
	else if (p->from_estimate)
		text = fy_stringf("~%lld tokens (estimate; %lld measured %s)",
				  p->estimated, p->measured,
				  fyai_context_source_name(p->source));
	else
		text = fy_stringf("%lld tokens (measured %s; ~%lld estimated)",
				  p->measured,
				  fyai_context_source_name(p->source), p->estimated);
	return fy_gb_internalize(ctx->transient->gb, text);
}

/* The output allowance; the window, not the configuration, can set it. */
static fy_generic session_allowance(struct fy_generic_builder *gb,
				    struct fyai_cfg *cfg, long long out_tokens)
{
	return out_tokens < cfg->max_tokens ?
	       fy_stringf(gb, "%lld tokens (reduced from %d to fit)",
			  out_tokens, cfg->max_tokens) :
	       fy_stringf(gb, "%lld tokens", out_tokens);
}

fy_generic fyai_session_status_data(struct fyai_ctx *ctx,
				    struct fy_generic_builder *gb)
{
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic context, reasoning;
	struct fyai_context_prompt p;
	long long window, shown, out_tokens;

	char iso[160];

	fyai_transport_status_text(ctx->transport, iso, sizeof(iso));
	window = fyai_context_window(ctx);
	fyai_context_prompt_at(ctx, ctx->turn->last_message, &p);
	shown = p.prompt;
	out_tokens = fyai_context_output_tokens(ctx, p.prompt, window);
	if (cfg->reasoning_effort && *cfg->reasoning_effort)
		reasoning = fy_stringf(gb, "%s%s%s", cfg->reasoning_effort,
			cfg->reasoning_summary && *cfg->reasoning_summary ?
			" / " : "", cfg->reasoning_summary ?
			cfg->reasoning_summary : "");
	else
		reasoning = fy_value(gb, "off");
	if (window)
		context = fy_stringf(gb, "~%lld / %lld (%.1f%%)", shown, window,
				     (double)shown * 100.0 / (double)window);
	else
		context = fy_stringf(gb, "~%lld / unknown", shown);
	return fy_mapping(gb,
		"model", cfg->model ? cfg->model : "",
		"provider", cfg->provider ? cfg->provider : "?",
		"api", fyai_api_to_string(cfg->api_mode),
		"endpoint", cfg->api_url ? cfg->api_url : "(derived)",
		"reasoning", reasoning,
		"temperature", cfg->temperature,
		"context", context,
		"prompt", fy_gb_internalize(gb, session_prompt_text(ctx, &p)),
		"output_allowance", session_allowance(gb, cfg, out_tokens),
		"auth", fyai_auth_status_data(ctx, gb, false),
		"isolation", fy_value(gb, iso),
		"view", fy_value(gb, fyai_view_session_name(ctx) ? fyai_view_session_name(ctx) : "none"),
		"usage", fyai_stats_data(ctx, gb));
}

fy_generic fyai_session_context_data(struct fyai_ctx *ctx,
				     struct fy_generic_builder *gb)
{
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic context, estimated, measured;
	struct fyai_context_prompt p;
	long long window, projected, out_tokens;

	window = fyai_context_window(ctx);
	fyai_context_prompt_at(ctx, ctx->turn->last_message, &p);
	projected = p.prompt;
	out_tokens = fyai_context_output_tokens(ctx, p.prompt, window);

	/* Report both token sources and mark the source used. */
	estimated = fy_stringf(gb, "~%lld tokens%s", p.estimated,
			       p.from_estimate ? "  <- used" : "");
	measured = p.source == FYAICS_NONE ?
		fy_value(gb, "none yet") :
		fy_stringf(gb, "%lld tokens, %s%s", p.measured,
			   fyai_context_source_name(p.source),
			   p.from_estimate ? "" : "  <- used");
	if (window)
		context = fy_stringf(gb, "~%lld / %lld (%.1f%%)", projected,
			window, (double)projected * 100.0 / (double)window);
	else
		context = fy_value(gb, "unknown");
	return fy_mapping(gb,
		"model", cfg->model ? cfg->model : "",
		"provider", cfg->provider ? cfg->provider : "?",
		"api", fyai_api_to_string(cfg->api_mode),
		"context", context,
		"prompt_estimated", estimated,
		"prompt_measured", measured,
		"output_max", session_allowance(gb, cfg, out_tokens));
}

char *fyai_prompt_literal(const char *text)
{
	struct fyai_buf out = {};
	const unsigned char *p;
	int rc;

	for (p = (const unsigned char *)(text ? text : ""); *p; p++) {
		if (*p < 32 || *p == 127)
			continue;
		if (*p < 128 && ispunct(*p)) {
			rc = fyai_buf_append_data(&out, "\\", 1);
			if (rc)
				goto fail;
		}
		rc = fyai_buf_append_data(&out, (const char *)p, 1);
		if (rc)
			goto fail;
	}
	return out.data ? out.data : strdup("");
fail:
	free(out.data);
	return NULL;
}

/* Escaped braces are literal; unknown variables expand to an empty string. */
char *fyai_prompt_expand(const char *tmpl, const struct fyai_tmpl_var *vars,
			size_t nvars)
{
	struct fyai_buf out = {};
	const char *p;
	const char *e;
	const char *val;
	size_t klen;
	size_t i;
	int rc;

	for (p = tmpl ? tmpl : ""; *p; ) {
		if ((p[0] == '{' && p[1] == '{') ||
		    (p[0] == '}' && p[1] == '}')) {
			rc = fyai_buf_append_data(&out, p, 1);
			if (rc)
				goto fail;
			p += 2;
			continue;
		}
		if (*p == '{' && (e = strchr(p, '}')) != NULL) {
			klen = (size_t)(e - p - 1);
			val = "";
			for (i = 0; i < nvars; i++)
				if (!strncmp(vars[i].key, p + 1, klen) &&
				    vars[i].key[klen] == '\0') {
					val = vars[i].val ? vars[i].val : "";
					break;
				}
			rc = fyai_buf_append_data(&out, val, strlen(val));
			if (rc)
				goto fail;
			p = e + 1;
			continue;
		}
		rc = fyai_buf_append_data(&out, p++, 1);
		if (rc)
			goto fail;
	}
	return out.data ? out.data : strdup("");
fail:
	free(out.data);
	return NULL;
}

/*
 * prompt_top/prompt_bottom are configured as Markdown, and each occupies one
 * row of the input pane clipped at the edge by the page canvas. Render through
 * libfymd4c without wrapping, then fold newlines into spaces so block elements
 * do not corrupt prompt-block accounting. Return a heap-owned string, or NULL
 * to fall back to the unrendered template expansion.
 */
char *fyai_prompt_row_markdown(struct fyai_cfg *cfg, const char *text)
{
	struct fyai_buf out = {0};
	const char *start;
	const char *end;
	char *row;
	size_t len;
	size_t i;
	int rc;

	if (!text || !*text)
		return strdup("");

	/* Wrapping would pad each line to terminal width before folding newlines. */
	rc = markdown_render_row(cfg, text, strlen(text), &out,
				 markdown_color_enabled(cfg->color),
				 cfg->theme_variant);
	if (rc || !out.data)
		goto err;

	start = out.data;
	end = out.data + out.len;
	while (start < end && (*start == '\n' || *start == '\r'))
		start++;
	while (end > start && (end[-1] == '\n' || end[-1] == '\r'))
		end--;

	len = (size_t)(end - start);
	row = malloc(len + 1);
	if (!row)
		goto err;
	memcpy(row, start, len);
	row[len] = '\0';
	for (i = 0; i < len; i++)
		if (row[i] == '\n' || row[i] == '\r')
			row[i] = ' ';
	free(out.data);
	return row;

err:
	free(out.data);
	return NULL;
}

/*
 * The REPL prompt bubble decorations: a top row (display/prompt_top), and a
 * bottom status row (display/prompt_bottom) that replaces the built-in banner.
 * Both are {key} templates over the session variables built below (the default
 * bottom template reproduces the classic "model · provider · api · ..." banner),
 * then rendered as markdown into linenoise's top/bottom info rows. Linenoise
 * rows are single-line, so block markdown is folded to one row after rendering.
 */
/*
 * @text in the colour of series @n of the palette theme, as the series of a
 * diagram cycle. @escape escapes @text as Markdown first; pass false for text
 * that is escaped already. Without a palette the text has no colour. Returns
 * a string the caller owns, or NULL.
 */
static char *session_series_text(struct fyai_cfg *cfg, unsigned int n,
				 const char *text, bool escape)
{
	char role[32];
	const char *on, *off;
	char *lit, *out;

	lit = escape ? fyai_prompt_literal(text ? text : "") :
		       strdup(text ? text : "");
	if (!lit || !*lit)
		return lit;
	snprintf(role, sizeof(role), "mermaid.series.%u", n % 8);
	on = markdown_role_on(cfg, role, "");
	off = markdown_role_off(cfg, role, "");
	if (!*on)
		return lit;
	if (asprintf(&out, "%s%s%s", on, lit, off) < 0)
		out = NULL;
	free(lit);
	return out;
}

/* Abbreviate a token count so that the status row stays short. */
/*
 * @path under @home as "~/...", else NULL. A home of "/" abbreviates nothing.
 * The caller owns the result.
 */
static char *session_home_relative(const char *path, const char *home)
{
	size_t n;
	char *out;

	if (!path || !home || *home != '/')
		return NULL;
	n = strlen(home);
	while (n > 1 && home[n - 1] == '/')
		n--;
	if (n <= 1 || strncmp(path, home, n) || (path[n] && path[n] != '/'))
		return NULL;
	if (asprintf(&out, "~%s", path + n) < 0)
		return NULL;
	return out;
}

static void session_token_count(char *buf, size_t size, long long tokens)
{
	if (tokens >= 1000000)
		snprintf(buf, size, "%.1fM", (double)tokens / 1000000.0);
	else if (tokens >= 1000)
		snprintf(buf, size, "%.1fk", (double)tokens / 1000.0);
	else
		snprintf(buf, size, "%lld", tokens);
}

#define SESSION_HEADER_VARS	22

static const char *session_status_role(const struct fyai_cfg *cfg,
				       enum fyai_pstatus_state s);
static int session_status_part(struct fyai_cfg *cfg, struct fyai_buf *b,
			       const char *role, const char *text);

/* The mark of a running recording in the red of a failure; NULL if none. */
static char *session_recording_mark(struct fyai_cfg *cfg)
{
	struct fyai_buf rb = {0};
	int rc;

	rc = fyai_buf_append(&rb, " \u00b7 ") ||
	     session_status_part(cfg, &rb, session_status_role(cfg,
				FYAI_PSTATUS_ERROR), "\u25cf rec");
	if (rc || !rb.data) {
		free(rb.data);
		return NULL;
	}
	return rb.data;
}

/*
 * Colour and expand the header and the status from @vars, the
 * SESSION_HEADER_VARS values of the templates. @attached says that the header
 * names an attached agent; @profile is the sandbox profile, or NULL. The
 * caller frees @topp and @bottomp.
 */
static int session_header_expand(struct fyai_ctx *ctx,
				 const struct fyai_tmpl_var *vars,
				 bool attached, const char *profile,
				 char **topp, char **bottomp)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_tmpl_var top_vars[SESSION_HEADER_VARS];
	const struct fyai_tmpl_var *header_vars;
	char *coloured[14], *name_c = NULL, *sandbox_c = NULL, *rec_c = NULL;
	const char *tmpl;
	bool colour_ok;
	size_t i;

	/*
	 * Each value of the header and of the status takes a colour of the
	 * palette series in turn: the branch and the directory first, so the two
	 * parts of the location differ. The values are escaped as Markdown, so
	 * the same source is the Markdown of the band stack and the UI Markdown
	 * of the page.
	 */
	memset(coloured, 0, sizeof(coloured));
	colour_ok = true;
	for (i = 0; i < 12 && colour_ok; i++) {
		coloured[i] = session_series_text(cfg, i == 10 ? 0 :
						  i == 11 ? 1 : (unsigned int)i + 2,
						  vars[i].val, i < 10);
		colour_ok = coloured[i] != NULL;
		top_vars[i].key = vars[i].key;
		top_vars[i].val = coloured[i];
	}
	if (colour_ok)
		colour_ok = asprintf(&coloured[12], "%s%s · %s",
				     attached ? "attached: " : "",
				     coloured[10], coloured[11]) >= 0;
	if (!colour_ok) {
		coloured[12] = NULL;
		fyai_warning(ctx, "cannot colour the prompt header");
	}
	top_vars[12] = (struct fyai_tmpl_var){ "location", coloured[12] };
	if (colour_ok) {
		coloured[13] = session_series_text(cfg, 12, vars[13].val, true);
		colour_ok = coloured[13] != NULL;
		if (!colour_ok)
			fyai_warning(ctx, "cannot colour the layout of the "
				     "prompt header");
	}
	top_vars[13] = (struct fyai_tmpl_var){ "layout", coloured[13] };
	top_vars[14] = vars[14];
	top_vars[15] = vars[15];
	/* The name of the profile takes a colour, and is escaped, as the layout does. */
	top_vars[16] = vars[16];
	top_vars[17] = vars[17];
	top_vars[18] = vars[18];
	top_vars[19] = vars[19];
	top_vars[20] = vars[20];
	top_vars[21] = vars[21];
	/* The recording mark is red, as a failure is. */
	if (colour_ok && *vars[20].val) {
		rec_c = session_recording_mark(cfg);
		if (rec_c)
			top_vars[20].val = rec_c;
	}
	if (colour_ok && profile) {
		name_c = session_series_text(cfg, 13, profile, true);
		colour_ok = name_c && asprintf(&sandbox_c, " · sandbox %s", name_c) >= 0;
		if (!colour_ok)
			fyai_warning(ctx, "cannot colour the sandbox of the prompt header");
		top_vars[16].val = sandbox_c;
	}
	header_vars = colour_ok ? top_vars : vars;

	tmpl = cfg->prompt_bottom && *cfg->prompt_bottom ?
		cfg->prompt_bottom : DEFAULT_PROMPT_BOTTOM;
	*bottomp = fyai_prompt_expand(tmpl, header_vars, SESSION_HEADER_VARS);
	*topp = fyai_prompt_expand(fy_str_empty(cfg->prompt_top) ?
				   DEFAULT_PROMPT_TOP : cfg->prompt_top,
				   header_vars, SESSION_HEADER_VARS);
	for (i = 0; i < 14; i++)
		free(coloured[i]);
	free(name_c);
	free(sandbox_c);
	free(rec_c);
	return *topp && *bottomp ? 0 : -1;
}

/*
 * The current directory as the header names it: the name the shell used for
 * it, and under ~ when it is in the home directory. The caller frees it.
 */
static char *session_display_cwd(void)
{
	char *cwd, *tilde, *home_real, *cwd_real;
	const char *home, *pwd;
	struct stat pwd_st, cwd_st;

	cwd = getcwd(NULL, 0);
	/*
	 * The shell names a directory that it reached through a symbolic link
	 * as the user typed it. Use that name when it is the same directory, so
	 * that a home directory behind a link still reads as ~.
	 */
	pwd = getenv("PWD");
	if (cwd && pwd && *pwd == '/' && strcmp(pwd, cwd) &&
	    !stat(pwd, &pwd_st) && !stat(cwd, &cwd_st) &&
	    pwd_st.st_dev == cwd_st.st_dev && pwd_st.st_ino == cwd_st.st_ino) {
		free(cwd);
		cwd = strdup(pwd);
	}
	home = getenv("HOME");
	tilde = session_home_relative(cwd, home);
	if (!tilde) {
		/*
		 * $HOME can name the home directory through a symbolic link
		 * while getcwd() answers with the canonical path. Compare the
		 * canonical form of both, so the two name the same directory.
		 */
		home_real = home ? realpath(home, NULL) : NULL;
		cwd_real = cwd ? realpath(cwd, NULL) : NULL;
		tilde = session_home_relative(cwd_real ? cwd_real : cwd,
					      home_real ? home_real : home);
		if (!tilde)
			tilde = fyai_path_home_link(cwd_real ? cwd_real : cwd,
						    home);
		free(home_real);
		free(cwd_real);
	}
	if (tilde) {
		free(cwd);
		cwd = tilde;
	}
	return cwd;
}

/* @v with @key set to @value; @v itself when it holds @value already. */
static fy_generic session_put(struct fy_generic_builder *gb, fy_generic v,
			      const char *key, fy_generic value)
{
	if (fy_equal(fy_get(v, key, fy_invalid), value))
		return v;
	return fy_assoc(gb, v, key, value);
}

/* @v without @key; @v itself when it holds none. */
static fy_generic session_drop(struct fy_generic_builder *gb, fy_generic v,
			       const char *key)
{
	if (fy_is_invalid(fy_get(v, key, fy_invalid)))
		return v;
	return fy_disassoc(gb, v, key);
}

/* @v with @key set to @str, or without it when @str is NULL. */
static fy_generic session_put_str(struct fy_generic_builder *gb, fy_generic v,
				  const char *key, const char *str)
{
	if (!str)
		return session_drop(gb, v, key);
	return session_put(gb, v, key, fy_value(gb, str));
}

/* @v with the status that the program reports set as "status". */
static fy_generic session_put_status(struct fyai_ctx *ctx,
				     struct fy_generic_builder *gb,
				     fy_generic v)
{
	struct fyai_pstatus st;
	fy_generic status;

	fyai_session_pstatus_current(ctx, &st);
	status = fyai_pstatus_to_generic(gb, &st);
	return session_put(gb, v, "status", status);
}

fy_generic fyai_session_values(struct fyai_ctx *ctx,
			       struct fy_generic_builder *gb)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_context_prompt prompt;
	const char *attached = fyai_agents_attached(ctx);
	const char *model, *state, *profile;
	fy_generic v;
	char *cwd;
	long long window;
	double cost;

	/*
	 * Most values stay the same from one call to the next. Start from the
	 * stored ones and touch only what changed, so a call with no change
	 * returns the stored mapping.
	 */
	v = fy_get(fyai_uimodel_get(ctx, FYAI_UI_SESSION), "header", fy_invalid);
	if (!fy_is_mapping(v))
		v = fy_map_empty;
	v = session_put_str(gb, v, "branch", fyai_ctx_branch(ctx));
	v = session_put(gb, v, "api",
			fy_value(gb, fyai_api_to_string(cfg->api_mode)));
	cwd = session_display_cwd();
	v = session_put_str(gb, v, "cwd", cwd);
	free(cwd);
	v = session_put_status(ctx, gb, v);
	model = fyai_agents_model(ctx) ? fyai_agents_model(ctx) : cfg->model;
	v = session_put_str(gb, v, "model", model);
	v = session_put_str(gb, v, "provider", cfg->provider);
	v = session_put(gb, v, "available",
			fy_value(gb, fyai_credential_available(ctx)));
	v = session_put_str(gb, v, "effort",
			    fy_str_empty(cfg->reasoning_effort) ? NULL :
			    cfg->reasoning_effort);
	v = session_put_str(gb, v, "summary",
			    fy_str_empty(cfg->reasoning_summary) ? NULL :
			    cfg->reasoning_summary);
	if (fyai_model_supports_temperature(session_model_entry(ctx)))
		v = session_put(gb, v, "temperature",
				fy_value(gb, cfg->temperature));
	else
		v = session_drop(gb, v, "temperature");
	window = fyai_context_window(ctx);
	if (window > 0) {
		fyai_context_prompt_at(ctx, ctx->turn->last_message, &prompt);
		/* Streamed bytes are already in the estimate; do not add them twice. */
		v = session_put(gb, v, "context", fy_mapping(gb,
			"used", prompt.prompt,
			"window", window));
	} else {
		v = session_drop(gb, v, "context");
	}
	fyai_usage_sync(ctx);
	/* What the sub-agents used is a part of the cost of the session. */
	cost = ctx->usage->cost + ctx->usage->agents.cost;
	if (cost > 0.0)
		v = session_put(gb, v, "cost", fy_mapping(gb, "amount", cost,
			"estimated", (_Bool)(ctx->usage->cost_est +
					     ctx->usage->agents.cost_est > 0.0)));
	else
		v = session_drop(gb, v, "cost");
	/* The next request has no cache on the model just chosen. */
	if (ctx->usage->switch_pending)
		v = session_put(gb, v, "switch_delta", fy_value(gb,
				ctx->usage->switch_fresh - ctx->usage->switch_stay));
	else
		v = session_drop(gb, v, "switch_delta");
	if (ctx->usage->input > 0)
		v = session_put(gb, v, "cache", fy_mapping(gb,
			"input", ctx->usage->input, "cached", ctx->usage->cached));
	else
		v = session_drop(gb, v, "cache");
	/*
	 * The owner of the model asks; a mirror keeps the field that it got, so
	 * a terminal process never reads a credential.
	 */
	if (!fyai_uimodel_mirrored(ctx))
		v = session_put_str(gb, v, "subscription", fyai_sub_footer(ctx));
	v = session_put_str(gb, v, "attached", attached);
	state = attached ? fyai_agents_state(ctx, attached) : NULL;
	v = session_put_str(gb, v, "attached_state", state);
	if (ctx->transport->client)
		v = session_put(gb, v, "isolation", fy_mapping(gb,
			"level", fyai_transport_effective_level(ctx->transport),
			"alive", fyai_tclient_alive(ctx->transport->client)));
	else
		v = session_drop(gb, v, "isolation");
	v = session_put_str(gb, v, "view", fyai_view_session_name(ctx));
	profile = cfg->enable_sandbox ? cfg->sandbox_profile : NULL;
	v = session_put_str(gb, v, "sandbox", profile);
	return v;
}

#define SESSION_DIR_MIN_COLS 8

/* Longest message the header shows; the header is cut at its end anyway. */
/* The columns of the status message when the width of the header is unknown. */
#define SESSION_STATUS_MSG_COLS 40
/* A message gets no less than this much room, else the header omits it. */
#define SESSION_STATUS_MSG_MIN_COLS 8

/* The first of @names that the palette defines, else the last. */
static const char *session_role_first(const struct fyai_cfg *cfg,
				      const char *const *names)
{
	const char *on;
	size_t i;

	for (i = 0; names[i + 1]; i++) {
		on = cfg->palette ? fypal_ctx_on(cfg->palette, names[i]) : NULL;
		if (on && *on)
			return names[i];
	}
	return names[i];
}

/* The palette role that colours a state of the program status. */
static const char *session_status_role(const struct fyai_cfg *cfg,
				       enum fyai_pstatus_state s)
{
	static const char *const working[] = { "tool.pending", "text.dim", NULL };
	static const char *const blocked[] = { "status.blocked", "tool.pending",
					       "text.dim", NULL };
	static const char *const done[] = { "tool.ok", "text.dim", NULL };
	static const char *const error[] = { "tool.fail", "text.dim", NULL };

	switch (s) {
	case FYAI_PSTATUS_DONE:
		return session_role_first(cfg, done);
	case FYAI_PSTATUS_ERROR:
		return session_role_first(cfg, error);
	case FYAI_PSTATUS_BLOCKED:
		return session_role_first(cfg, blocked);
	default:
		return session_role_first(cfg, working);
	}
}

/* Append @text, escaped as Markdown, in the SGR of @role. */
static int session_status_part(struct fyai_cfg *cfg, struct fyai_buf *b,
			       const char *role, const char *text)
{
	char *lit = fyai_prompt_literal(text);
	int rc;

	if (!lit)
		return -1;
	rc = fyai_buf_append(b, markdown_role_on(cfg, role, "")) ||
	     fyai_buf_append(b, lit) ||
	     fyai_buf_append(b, markdown_role_off(cfg, role, ""));
	free(lit);
	return rc;
}

/*
 * Copy the text @msg to @out of @size bytes as it fits in @cols columns: when
 * it is longer, the last column is "…". Every character takes one column.
 */
static void session_clip_cols(const char *msg, int cols, char *out, size_t size)
{
	size_t len = strlen(msg), i = 0, keep = 0;
	int col = 0;
	ssize_t n;

	if (fyai_utf8_length(msg) <= (size_t)cols) {
		snprintf(out, size, "%s", msg);
		return;
	}
	/* Walk to the end of the first cols - 1 characters. */
	while (i < len && col < cols - 1) {
		n = fyai_utf8_scan((const unsigned char *)msg + i, len - i);
		if (n <= 0)
			break;
		i += (size_t)n;
		col++;
	}
	keep = i;
	snprintf(out, size, "%.*s\u2026", (int)keep, msg);
}

/*
 * The columns that the text @s takes: a character counts one, an SGR sequence
 * and the backslash of a Markdown escape none.
 */
static int session_visible_cols(const char *s)
{
	int cols = 0;

	for (; *s; s++) {
		if (*s == '\033' && s[1] == '[') {
			for (s += 2; *s && (*s < '@' || *s > '~'); s++)
				;
			if (!*s)
				break;
			continue;
		}
		if (*s == '\\' && s[1])
			s++;
		if (((unsigned char)*s & 0xc0) != 0x80)
			cols++;
	}
	return cols;
}

/*
 * The {status} of the header: " · " and the state in its colour, the kind,
 * the meter bar of the progress and the message, from the member "status" of
 * @values. The message is clipped to @msg_cols columns, with "…" for the rest;
 * 0 leaves it out. Empty when the status says nothing. The caller frees the
 * result.
 */
static char *session_status_text(struct fyai_cfg *cfg, fy_generic values,
				 int msg_cols)
{
	struct fyai_buf b = {0};
	struct fyai_pstatus st;
	char word[64], pct[16], clipped[FYAI_PSTATUS_MSG_MAX + 4];
	int rc;

	fyai_pstatus_from_generic(fy_get(values, "status", fy_null), &st);
	if (st.state == FYAI_PSTATUS_NONE || st.state == FYAI_PSTATUS_IDLE)
		return strdup("");
	snprintf(word, sizeof(word), "%s%s%s%s", fyai_pstatus_state_name(st.state),
		 st.kind ? " (" : "", st.kind ? fyai_pstatus_kind_name(st.kind) : "",
		 st.kind ? ")" : "");
	rc = fyai_buf_append(&b, " \u00b7 ") ||
	     session_status_part(cfg, &b, session_status_role(cfg, st.state), word);
	if (!rc && st.progress >= 0) {
		snprintf(pct, sizeof(pct), " %d%%", st.progress);
		rc = fyai_buf_append(&b, " ") ||
		     markdown_progress_bar(cfg, st.progress, &b) ||
		     session_status_part(cfg, &b, "tool.meter.label", pct);
	}
	if (!rc && st.msg[0] && msg_cols > 0) {
		session_clip_cols(st.msg, msg_cols, clipped, sizeof(clipped));
		rc = fyai_buf_append(&b, "  ") ||
		     session_status_part(cfg, &b, "text.dim", clipped);
	}
	if (rc) {
		free(b.data);
		return NULL;
	}
	return b.data ? b.data : strdup("");
}

/*
 * The directory @cwd as it fits in @room columns: the last components, with
 * "…" for those that are left out. @room <= 0 keeps it whole. The caller
 * frees the result.
 */
static char *session_clip_dir(const char *cwd, int room)
{
	const char *tail, *slash;
	size_t len = strlen(cwd);
	char *clip;

	if (room <= 0 || len <= (size_t)room)
		return strdup(cwd);
	/* One column goes to the "…". */
	tail = cwd + len - (room > 1 ? room - 1 : 1);
	while ((*tail & 0xc0) == 0x80)
		tail++;
	/* Start at a component when the tail holds one. */
	slash = strchr(tail, '/');
	if (slash && slash[1])
		tail = slash;
	return asprintf(&clip, "\u2026%s", tail) < 0 ? NULL : clip;
}

int fyai_session_header_format(struct fyai_ctx *ctx, fy_generic values,
			       const char *layout, char **topp,
			       char **bottomp)
{
	struct fyai_tmpl_var vars[SESSION_HEADER_VARS];
	const char *isolation, *view, *sandbox, *recording;
	const char *effort = "", *summary = "", *temp = "", *ctxpct = "";
	const char *tokens = "", *cost = "", *cache = "";
	char amount[32];
	/* Wide enough for any long long, so the abbreviation never truncates. */
	char used_str[24], window_str[24], cached_str[24];
	const char *attached, *profile, *text;
	fy_generic item;
	long long used, window, input, cached;
	double delta;
	char *directory, *branch, *location = NULL, *back, *clipped, *status;
	size_t i, fixed;
	int rc, room, total;

	*topp = *bottomp = NULL;
	attached = fy_get(values, "attached", (const char *)NULL);
	/* The directory gives way to the rest of the location, which the
	 * header cuts at its end: the branch and " · " stay. */
	text = attached ? attached : fy_get(values, "branch", "");
	room = fyai_ui_header_room(ctx);
	if (room > 0) {
		fixed = (attached ? strlen("attached: ") : 0) + 3 +
			strlen(text);
		room -= (int)fixed;
		/* A directory is never clipped below a few columns. */
		if (room < SESSION_DIR_MIN_COLS)
			room = SESSION_DIR_MIN_COLS;
	}
	clipped = session_clip_dir(fy_get(values, "cwd", "?"), room);
	directory = clipped ? fyai_prompt_literal(clipped) : NULL;
	free(clipped);
	branch = fyai_prompt_literal(attached ? attached :
				     fy_get(values, "branch", ""));
	if (!directory || !branch ||
	    asprintf(&location, "%s%s · %s", attached ? "attached: " : "",
		     branch, directory) < 0) {
		fyai_warning(ctx, "cannot build the prompt location");
		free(directory);
		free(branch);
		return -1;
	}

	/* Each optional field carries its own " · label" so a template can place
	 * it unconditionally; empty when the field does not apply. */
	text = fy_get(values, "effort", (const char *)NULL);
	if (text)
		effort = fy_sprintfa(" · effort %s", text);
	text = fy_get(values, "summary", (const char *)NULL);
	if (text)
		summary = fy_sprintfa(" · summary %s", text);
	item = fy_get(values, "temperature", fy_invalid);
	if (fy_is_valid(item) && !*effort && !*summary)
		temp = fy_sprintfa(" · temp %g", fy_number(item, 0.0));
	item = fy_get(values, "context", fy_invalid);
	if (fy_is_mapping(item)) {
		used = fy_get(item, "used", 0LL);
		window = fy_get(item, "window", 1LL);
		ctxpct = fy_sprintfa(" · ctx ~%.0f%%",
				     (double)used * 100.0 / (double)window);
		session_token_count(used_str, sizeof(used_str), used);
		session_token_count(window_str, sizeof(window_str), window);
		if (ctx->cfg->compact_threshold > 0)
			tokens = fy_sprintfa(" · ctx %s/%s (%.0f%% ac %d%%)",
				     used_str, window_str,
				     (double)used * 100.0 / (double)window,
				     ctx->cfg->compact_threshold);
		else
			tokens = fy_sprintfa(" · ctx %s/%s (%.0f%%)", used_str,
				     window_str,
				     (double)used * 100.0 / (double)window);
	}
	item = fy_get(values, "cost", fy_invalid);
	if (fy_is_mapping(item)) {
		fyai_cost_format(amount, sizeof(amount),
				 fy_get(item, "amount", 0.0),
				 fy_get(item, "estimated", false));
		cost = fy_sprintfa(" · %s", amount);
	}
	item = fy_get(values, "switch_delta", fy_invalid);
	if (fy_is_valid(item)) {
		delta = fy_number(item, 0.0);
		cost = fy_sprintfa("%s · cache miss ~%s$%.4f", cost,
				   delta < 0.0 ? "-" : "+",
				   delta < 0.0 ? -delta : delta);
	}
	item = fy_get(values, "cache", fy_invalid);
	if (fy_is_mapping(item)) {
		input = fy_get(item, "input", 1LL);
		cached = fy_get(item, "cached", 0LL);
		session_token_count(cached_str, sizeof(cached_str), cached);
		cache = fy_sprintfa(" · cache %s (%.0f%%)", cached_str,
				    (double)cached * 100.0 / (double)input);
	}

	vars[0] = (struct fyai_tmpl_var){ "model", fy_get(values, "model", "?") };
	vars[1] = (struct fyai_tmpl_var){ "provider",
					  fy_get(values, "provider", "?") };
	vars[2] = (struct fyai_tmpl_var){ "api", fy_get(values, "api", "") };
	vars[3] = (struct fyai_tmpl_var){ "effort", effort };
	vars[4] = (struct fyai_tmpl_var){ "summary", summary };
	vars[5] = (struct fyai_tmpl_var){ "temp", temp };
	vars[6] = (struct fyai_tmpl_var){ "ctx", ctxpct };
	vars[7] = (struct fyai_tmpl_var){ "tokens", tokens };
	vars[8] = (struct fyai_tmpl_var){ "cost", cost };
	vars[9] = (struct fyai_tmpl_var){ "cache", cache };
	vars[10] = (struct fyai_tmpl_var){ "branch", branch };
	vars[11] = (struct fyai_tmpl_var){ "cwd", directory };
	vars[12] = (struct fyai_tmpl_var){ "location", location };
	vars[13] = (struct fyai_tmpl_var){ "layout", layout };
	/* Empty unless credentials are isolated, like the other optional fields. */
	isolation = "";
	item = fy_get(values, "isolation", fy_invalid);
	if (fy_is_mapping(item))
		isolation = fy_sprintfa(" · isolated %s%s",
					fy_get(item, "level", ""),
					fy_get(item, "alive", false) ? "" :
					" (down)");
	vars[14] = (struct fyai_tmpl_var){ "isolation", isolation };
	/* Empty unless the session itself runs in a view. */
	view = "";
	text = fy_get(values, "view", (const char *)NULL);
	if (text)
		view = fy_sprintfa(" · view %s", text);
	vars[15] = (struct fyai_tmpl_var){ "view", view };
	/* The sandbox of the tools: the profile in use, or that there is none. */
	profile = fy_get(values, "sandbox", (const char *)NULL);
	sandbox = fy_sprintfa(" · %s%s", profile ? "sandbox " : "no sandbox",
			      profile ? profile : "");
	vars[16] = (struct fyai_tmpl_var){ "sandbox", sandbox };
	/* Non-empty only when attached via /jump (FYAI_FLEET_RETURN_ENV). */
	text = getenv(FYAI_FLEET_RETURN_ENV);
	back = fy_str_empty(text) ? NULL : fyai_prompt_literal(text);
	vars[17] = (struct fyai_tmpl_var){ "fleet", back ?
		fy_sprintfa("jumped from %s · /root returns · ", back) : "" };
	vars[18] = (struct fyai_tmpl_var){ "credential",
		attached || fy_get(values, "available", false) ?
		"" : " (no credentials)" };
	/* The width is known: the header says the rest first, and the message
	 * of the status takes the room that is left. */
	total = fyai_ui_header_room(ctx);
	status = attached ? strdup("") :
		 session_status_text(ctx->cfg, values, total > 0 ? 0 :
				     SESSION_STATUS_MSG_COLS);
	vars[19] = (struct fyai_tmpl_var){ "status", status ? status : "" };
	recording = !attached && fyai_ui_cast_path(ctx) ? " \u00b7 \u25cf rec" : "";
	vars[20] = (struct fyai_tmpl_var){ "recording", recording };
	vars[21] = (struct fyai_tmpl_var){ "subscription",
		attached ? "" : fy_get(values, "subscription", "") };
	if (attached) {
		vars[1].val = "agent";
		vars[2].val = fy_get(values, "attached_state", (const char *)NULL);
		for (i = 3; i < 10; i++)
			vars[i].val = "";
		/* The default row has no {api}: {summary} carries the state. */
		text = vars[2].val;
		if (text)
			vars[4].val = fy_sprintfa(" · %s", text);
	}
	rc = session_header_expand(ctx, vars, attached != NULL, profile,
				   topp, bottomp);
	if (!rc && total > 0 && !attached && status && *status) {
		/* Two columns of the gap before the message. */
		room = total - session_visible_cols(*topp) - 2;
		if (room >= SESSION_STATUS_MSG_MIN_COLS) {
			free(status);
			status = session_status_text(ctx->cfg, values, room);
			vars[19].val = status ? status : "";
			free(*topp);
			free(*bottomp);
			rc = session_header_expand(ctx, vars, false, profile,
						   topp, bottomp);
		}
	}
	free(status);
	free(back);
	free(location);
	free(directory);
	free(branch);
	return rc;
}

void fyai_session_pstatus_current(struct fyai_ctx *ctx, struct fyai_pstatus *st)
{
	fy_generic sess = fyai_uimodel_get(ctx, FYAI_UI_SESSION);
	bool busy = fy_get(fy_get(sess, "turn", fy_invalid), "busy", false);

	fyai_pstatus_from_generic(fy_get(sess, "pstatus", fy_null), st);
	/*
	 * Work that the model set ends with a turn that ended in a reply: the
	 * model waits for the user. A turn that stopped before its reply was
	 * cut short, and the status stays, also after a resume.
	 */
	if (st->state == FYAI_PSTATUS_WORKING && !busy &&
	    !fyai_turn_continuable(ctx->turn->last_message))
		st->state = FYAI_PSTATUS_NONE;
	if (st->state == FYAI_PSTATUS_NONE) {
		memset(st, 0, sizeof(*st));
		st->progress = -1;
		st->state = busy ? FYAI_PSTATUS_WORKING : FYAI_PSTATUS_IDLE;
		if (!fy_empty(fy_get(fyai_uimodel_get(ctx, FYAI_UI_QUESTIONS),
				     "open", fy_seq_empty))) {
			st->state = FYAI_PSTATUS_BLOCKED;
			st->kind = FYAI_PSTATUS_QUESTION;
			snprintf(st->msg, sizeof(st->msg), "waiting for your answer");
		}
	}
	fyai_pstatus_normalize(st);
}

void fyai_session_turn_set(struct fyai_ctx *ctx, bool busy)
{
	struct fy_generic_builder *gb;
	struct timespec now;
	long long started = 0;

	if (busy && !clock_gettime(CLOCK_REALTIME, &now))
		started = (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
	gb = fyai_uimodel_begin(ctx);
	if (gb)
		(void)fyai_uimodel_set_member(ctx, FYAI_UI_SESSION, "turn",
			fy_mapping(gb, "busy", busy, "started", started));
	fyai_uimodel_end(ctx);
	/* The status the model set belongs to the turn that set it. */
	if (busy) {
		fyai_session_pstatus_set(ctx, NULL);
		fyai_agents_pstatus_set(ctx, NULL);
	}
	fyai_ui_set_busy(ctx, busy);
	/* A turn working or idle is part of the status in the header. */
	fyai_session_banner_update(ctx);
}

/*
 * The status that the arguments @text of a program_status call set, in @st.
 * False when they do not parse or set none. The arguments are read in a
 * builder of their own: the transient one lives only during a turn.
 */
static bool session_pstatus_from_call(const char *text, struct fyai_pstatus *st)
{
	struct fy_generic_builder *gb;
	bool ok;

	gb = fy_generic_builder_create(NULL);
	if (!gb)
		return false;
	ok = fyai_pstatus_from_args(fyut_parse_json_string(gb, text), st) &&
	     st->state != FYAI_PSTATUS_NONE;
	fy_generic_builder_destroy(gb);
	return ok;
}

void fyai_session_pstatus_restore(struct fyai_ctx *ctx)
{
	fy_generic cur, msgs, m;
	struct fyai_pstatus st;
	size_t i;

	/* A status that is set already is newer than the transcript. */
	if (fy_is_mapping(fy_get(fyai_uimodel_get(ctx, FYAI_UI_SESSION),
				 "pstatus", fy_null)))
		return;
	/* The status belongs to the exchange that set it: look no further
	 * back than the last message of the user. */
	fyai_turn_foreach(cur, ctx->turn->last_message) {
		msgs = fy_get(cur, "messages", fy_seq_empty);
		for (i = fy_len(msgs); i-- > 0; ) {
			m = fy_get_at(msgs, i);
			if (fy_any_equal(fy_get(m, "role"), "user", "agent"))
				return;
			if (!fy_equal(fy_get(m, "type"), "function_call") ||
			    !fy_equal(fy_get(m, "name"), "program_status"))
				continue;
			if (session_pstatus_from_call(fy_get(m, "arguments", ""),
						      &st))
				fyai_session_pstatus_set(ctx, &st);
			return;
		}
	}
}

/* Whether @st holds a status to show, and not a removal. */
static bool pstatus_present(const struct fyai_pstatus *st)
{
	return st && st->state != FYAI_PSTATUS_NONE;
}

void fyai_session_pstatus_set(struct fyai_ctx *ctx, const struct fyai_pstatus *st)
{
	struct fy_generic_builder *gb;

	gb = fyai_uimodel_begin(ctx);
	if (gb)
		(void)fyai_uimodel_set_member(ctx, FYAI_UI_SESSION, "pstatus",
			pstatus_present(st) ? fyai_pstatus_to_generic(gb, st) :
					      fy_null);
	fyai_uimodel_end(ctx);
	/* The header carries the status. */
	fyai_session_banner_update(ctx);
}

void fyai_session_pstatus_child(struct fyai_ctx *ctx, const char *id,
				const struct fyai_pstatus *st)
{
	struct fy_generic_builder *gb;
	fy_generic old, out = fy_seq_empty, item;

	gb = fyai_uimodel_begin(ctx);
	if (!gb) {
		fyai_uimodel_end(ctx);
		return;
	}
	old = fy_get(fyai_uimodel_get(ctx, FYAI_UI_SESSION), "pstatus_children",
		     fy_seq_empty);
	/* The list holds one record for each id: the others stay as they are. */
	fy_foreach(item, old)
		if (!fy_equal(fy_get(item, "id", fy_invalid), id))
			out = fy_append(gb, out, item);
	if (pstatus_present(st))
		out = fy_append(gb, out, fyai_pstatus_to_generic(gb, st));
	(void)fyai_uimodel_set_member(ctx, FYAI_UI_SESSION, "pstatus_children",
				      fy_empty(out) ? fy_null : out);
	fyai_uimodel_end(ctx);
}

void fyai_session_queued_set(struct fyai_ctx *ctx, long long taken)
{
	struct fy_generic_builder *gb;

	gb = fyai_uimodel_begin(ctx);
	if (gb)
		(void)fyai_uimodel_set_member(ctx, FYAI_UI_SESSION, "queued",
					      fy_value(gb, taken));
	fyai_uimodel_end(ctx);
}

void fyai_session_input_set(struct fyai_ctx *ctx, bool input)
{
	struct fy_generic_builder *gb;

	gb = fyai_uimodel_begin(ctx);
	if (gb)
		(void)fyai_uimodel_set_member(ctx, FYAI_UI_SESSION, "input",
					      fy_value(gb, input));
	fyai_uimodel_end(ctx);
}

void fyai_session_head_set(struct fyai_ctx *ctx, fy_generic entry)
{
	struct fy_generic_builder *gb;

	gb = fyai_uimodel_begin(ctx);
	if (gb)
		(void)fyai_uimodel_set_member(ctx, FYAI_UI_SESSION, "head",
			fy_is_mapping(entry) ? fy_mapping(gb,
				"updated", fy_get(entry, "updated", 0LL),
				"op", fy_get(entry, "op", "")) : fy_null);
	fyai_uimodel_end(ctx);
	/* A new head is a stored exchange or a branch change. */
	fyai_session_resume_publish(ctx);
}

void fyai_session_banner_update(struct fyai_ctx *ctx)
{
	struct fy_generic_builder *gb;
	int rc;

	/* A remote consumer reads the header of a process with no display. */
	if (!fyai_uimodel_consumed(ctx) &&
	    (!ctx->cfg->interactive || !ctx->cfg->markdown ||
	     !ctx->tty->stdout_tty))
		return;
	/* A delegated sub-agent has no header: the head of its tile in the
	 * parent names it. */
	if (fyai_agent_delegated(ctx))
		return;
	/* Called for each chunk of a stream: the scratch builder is reset by
	 * each write, where the transient builder would grow until the turn
	 * ends. */
	gb = fyai_uimodel_begin(ctx);
	rc = gb ? fyai_uimodel_set_member(ctx, FYAI_UI_SESSION, "header",
					  fyai_session_values(ctx, gb)) : -1;
	fyai_uimodel_end(ctx);
	if (rc < 0)
		return;
	if (!fyai_ui_active(ctx))
		return;
	fyai_ui_header_refresh(ctx);
}

/* ---- slash dispatch ------------------------------------------------------ */

/*
 * Return true if the session has active work that exit would interrupt
 * (in-flight turn, live tool session, attached sub-agent, or open question).
 */
bool fyai_session_working(struct fyai_ctx *ctx)
{
	if (fyai_ui_busy(ctx) || fyai_tools_active(ctx) || fyai_agents_attached(ctx))
		return true;
	if (ctx->turn->working && ctx->turn->working(ctx, ctx->turn->background_data))
		return true;
	return !fy_empty(fy_get(fyai_uimodel_get(ctx, FYAI_UI_QUESTIONS), "open",
				fy_seq_empty));
}

/*
 * Hand off this split-worker session to the project server and schedule @next
 * in this terminal ("" for a new session, or a branch/command string).
 * Returns 0 on success, -1 with diagnostic if handoff is unavailable.
 */
int fyai_session_leave(struct fyai_ctx *ctx, const char *next)
{
	int rc;

	fyai_error_check(ctx, ctx->turn->background, err,
			 "this session runs in the terminal process: end its work "
			 "first, or run it split to leave it running");
	fyai_error_check(ctx, !ctx->cfg->transient && !ctx->cfg->root_pinned, err,
			 "a server cannot read a transient or pinned session");
	fyai_error_check(ctx, !ctx->bstate->session_unstored, err,
			 "the session has no stored exchange yet");
	ctx->turn->background_next = next;
	rc = ctx->turn->background(ctx, ctx->turn->background_data);
	ctx->turn->background_next = NULL;
	return rc;
err:
	return -1;
}

void fyai_session_resume_publish(struct fyai_ctx *ctx)
{
	struct fy_generic_builder *gb;
	struct fyai_branch b;
	const char *cwd = NULL, *name;
	fy_generic value = fy_null;

	if (!fyai_uimodel_consumed(ctx) || fyai_agent_delegated(ctx))
		return;
	name = fyai_ctx_branch(ctx);
	/* A session that is not stored, or cannot be read by a server, has no
	 * command that brings it back. */
	if (name && *name && !ctx->bstate->session_unstored &&
	    !ctx->cfg->transient && !ctx->cfg->root_pinned &&
	    fyai_branch_lookup(ctx->bstate->branches, name, &b)) {
		if (fy_generic_is_string(b.cwd))
			cwd = fy_castp(&b.cwd, "");
		if (cwd && *cwd != '/')
			cwd = NULL;
	} else {
		name = NULL;
	}
	gb = fyai_uimodel_begin(ctx);
	if (gb && name)
		value = fy_mapping(gb, "branch", name, "cwd", cwd ? cwd : "");
	if (gb)
		(void)fyai_uimodel_set_member(ctx, FYAI_UI_SESSION, "resume",
					      value);
	fyai_uimodel_end(ctx);
}

/*
 * Switch branch inside a live session. The conversation and the configuration
 * both belong to the branch, so this re-points the head *and* re-applies the
 * new branch's config, re-resolving the model, api and key the way /model
 * does. A failure leaves the session on the branch it was on.
 */
int fyai_session_branch_switch(struct fyai_ctx *ctx, const char *name,
				 bool create, bool keep_head)
{
	struct fyai_branch b;
	const char *test_fail;
	char *old;
	size_t old_len;
	bool found;
	int rc;

	if (fyai_session_working(ctx)) {
		/* /resume hands off active work to server; others fail. */
		if (keep_head && !create)
			return fyai_session_leave(ctx, name);
		fyai_error(ctx, "branch changes require idle model and tool work");
		return -1;
	}
	/* Live server session: request UI exit and exec-attach in main(). */
	if (keep_head && !create && fyai_ui_active(ctx) &&
	    !fyai_uimodel_mirrored(ctx) && fyai_remote_session_live(ctx, name)) {
		ctx->cfg->attach_branch = strdup(name);
		fyai_error_check(ctx, ctx->cfg->attach_branch, err_out,
				 "branch: cannot keep the name '%s'", name);
		fyai_ui_quit_request(ctx);
		return 0;
	}
	old_len = strlen(fyai_ctx_branch(ctx));
	old = alloca(old_len + 1);
	memcpy(old, fyai_ctx_branch(ctx), old_len + 1);
	found = fyai_branch_lookup(ctx->bstate->branches, name, &b);
	fyai_error_check(ctx, found || create, err_out,
			 "branch: no such branch '%s'", name);
	if (!found) {
		rc = fyai_branch_create(ctx, name, NULL, NULL, false);
		fyai_error_check(ctx, !rc, err_out,
				 "branch: could not create '%s'", name);
	}
	rc = fyai_branch_adopt(ctx, name, keep_head);
	fyai_error_check(ctx, !rc, rollback,
			 "branch: could not stage '%s'", name);
	/* Test hook for the rollback path. */
	test_fail = getenv("FYAI_TEST_BRANCH_SWITCH_FAIL");
	fyai_error_check(ctx, !test_fail || strcmp(test_fail, name), rollback,
			 "branch: injected switch failure for '%s'", name);

	/* Rebuild the derived cache from the branch configuration. */
	rc = fyai_config_rederive(ctx);
	fyai_error_check(ctx, !rc, rollback,
			 "branch: could not apply '%s' configuration", name);
	rc = fyai_auth_resolve(ctx);
	fyai_error_check(ctx, !rc, rollback,
			 "branch: could not resolve '%s' authentication", name);
	rc = fyai_request_state_apply(ctx);
	fyai_error_check(ctx, !rc, rollback,
			 "branch: could not apply '%s' request state", name);

	/* Selecting a session for this invocation changes nothing durable, so
	 * there is nothing to publish and nothing to lose if it is left. */
	if (!keep_head) {
		fyai_branch_op_set(ctx, FYAI_BRANCH_OP_CHECKOUT, NULL);
		rc = fyai_publish_state(ctx);
		fyai_error_check(ctx, !rc, rollback,
				 "branch: could not publish checkout of '%s'",
				 name);
	}

	fyai_session_banner_update(ctx);
	fyai_session_resume_publish(ctx);
	fyai_ui_repaint(ctx);
	return 0;

rollback:
	/* Restore the branch and its derived request state. */
	rc = fyai_branch_adopt(ctx, old, keep_head);
	if (!rc)
		rc = fyai_config_rederive(ctx);
	if (!rc)
		rc = fyai_auth_resolve(ctx);
	if (!rc)
		rc = fyai_request_state_apply(ctx);
	fyai_session_banner_update(ctx);
	return -1;

err_out:
	return -1;
}

int fyai_session_refresh_credentials(struct fyai_ctx *ctx)
{
	int rc;

	if (ctx->cfg->api_key_auto)
		ctx->cfg->api_key = NULL;
	rc = fyai_config_rederive(ctx);
	if (!rc)
		rc = fyai_auth_resolve(ctx);
	if (!rc)
		rc = fyai_request_state_apply(ctx);
	fyai_session_banner_update(ctx);
	return rc;
}

int fyai_session_follow(struct fyai_ctx *ctx)
{
	unsigned int changed;
	int rc;

	rc = fyai_branch_follow(ctx, &changed);
	fyai_error_check(ctx, !rc, err_out,
			 "could not follow branch '%s'", fyai_ctx_branch(ctx));
	if (changed & FYAI_FOLLOW_CONFIG) {
		rc = fyai_config_rederive(ctx);
		if (!rc)
			rc = fyai_auth_resolve(ctx);
		if (!rc)
			rc = fyai_request_state_apply(ctx);
		fyai_error_check(ctx, !rc, err_out,
				 "could not apply the configuration that "
				 "branch '%s' took", fyai_ctx_branch(ctx));
	}
	/* Newly queued inbox deliveries wake the session via the wait queue. */
	if (!(changed & ~FYAI_FOLLOW_INBOX))
		return 0;
	rc = fyai_request_identity_sync(ctx);
	fyai_error_check(ctx, !rc, err_out,
			 "could not apply the conversation identity of branch '%s'",
			 fyai_ctx_branch(ctx));
	/* The transcript view takes the new head on its next frame. */
	fyai_session_banner_update(ctx);
	fyai_ui_repaint(ctx);
	return 0;

err_out:
	return -1;
}

/* /diff [from [to]]: the exports of two ref-log entries, compared. */
struct fyai_btw_run {
	struct fyai_btw_run *next;
	struct fyai_ctx *ctx;
	struct fyai_tool_job_group *group;
	const char *branch;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *fyai_btw_run_ctx(const struct fyai_btw_run *o)
{
	return o->ctx;
}

static void session_btw_finish(void *userdata)
{
	struct fyai_btw_run *run = userdata;
	struct fyai_btw_run **link = &fyai_btw_run_ctx(run)->jobs->btw;
	struct fy_generic_builder *gb;
	fy_generic result = fy_invalid;
	bool ok = false;

	gb = fyai_ctx_transient_gb(fyai_btw_run_ctx(run));
	fyai_error_check(fyai_btw_run_ctx(run), gb, release,
			 "btw: could not collect the side answer");
	if (fyai_tool_job_group_collect(run->group, 0, &result, &ok) || !ok) {
		if (fy_is_string(result))
			fyai_warning(fyai_btw_run_ctx(run), "btw: %s", fy_castp(&result, "failed"));
		else
			fyai_warning(fyai_btw_run_ctx(run), "btw: side question failed");
	}
	(void)fyai_tools_zoom(fyai_btw_run_ctx(run), run->branch);
release:
	fyai_ui_diag_drain(fyai_btw_run_ctx(run), "btw");
	while (*link && *link != run)
		link = &(*link)->next;
	if (*link)
		*link = run->next;
	fyai_tool_job_group_destroy(run->group);
	free(run);
}

static void session_btw_complete(struct fyai_tool_job_group *group,
				 void *userdata)
{
	struct fyai_btw_run *run = userdata;

	(void)group;
	(void)fyai_event_defer(fyai_ctx_loop(fyai_btw_run_ctx(run)), session_btw_finish, run);
}

void fyai_session_btw_close(struct fyai_ctx *ctx)
{
	struct fyai_btw_run *run, *next;

	for (run = ctx->jobs->btw; run; run = next) {
		next = run->next;
		fyai_event_defer_cancel(fyai_ctx_loop(ctx), session_btw_finish,
					 run);
		fyai_tool_job_group_destroy(run->group);
			free(run);
	}
	ctx->jobs->btw = NULL;
	fyai_tools_btw_panels_close(ctx);
}

/*
 * A forked child drops the side questions of its parent. The groups run the
 * jobs of the parent, and their timers are sources of a loop that the child
 * abandoned, so the child does not destroy them.
 */
void fyai_session_btw_abandon(struct fyai_ctx *ctx)
{
	struct fyai_btw_run *run, *next;

	for (run = ctx->jobs->btw; run; run = next) {
		next = run->next;
			free(run);
	}
	ctx->jobs->btw = NULL;
}

/* Reserve a name absent from stored branches and running side questions. */
static int session_btw_branch_name(struct fyai_ctx *ctx, char *name,
				   size_t name_size, char *branch,
				   size_t branch_size)
{
	struct fyai_btw_run *live;
	unsigned int serial;
	bool taken;
	int rc;

	rc = fyai_branches_refresh(ctx);
	fyai_error_check(ctx, !rc, err,
			 "btw: could not refresh branches");
	for (serial = 1; serial < 1000000; serial++) {
		snprintf(name, name_size, "btw-%u", serial);
		rc = fyai_branch_alloc_child(ctx, fyai_ctx_branch(ctx), name,
			(unsigned int)ctx->cfg->agent_max_branch_depth,
			branch, branch_size, &taken);
		fyai_error_check(ctx, !rc, err,
				 "btw: could not allocate a side branch");
		for (live = ctx->jobs->btw; live; live = live->next)
			if (!strcmp(live->branch, branch))
				break;
		if (!taken && !live)
			return 0;
	}
	fyai_error(ctx, "btw: no side branch name is available");
err:
	return -1;
}

int fyai_session_btw(struct fyai_ctx *ctx, const char *arg)
{
	struct fyai_btw_run *run;
	fy_generic args, call;
	const char *json;
	char name[32], branch[FYAI_BRANCH_NAME_MAX + 1];
	int rc;

	fyai_error_check(ctx, arg && *arg, err,
			 "btw: give a question");
	rc = fyai_setup_transient_builder(ctx);
	fyai_error_check(ctx, !rc, err,
			 "btw: could not create side question storage");
	rc = session_btw_branch_name(ctx, name, sizeof(name),
				     branch, sizeof(branch));
	fyai_error_check(ctx, !rc, err,
			 "btw: could not name the side branch");
	args = fy_mapping(ctx->transient->gb,
		"task", fy_value(ctx->transient->gb, arg),
		"name", fy_value(ctx->transient->gb, name),
		"description", "side question",
		"context", "fork",
		"_fyai_btw", true);
	json = fyut_emit_json_string(ctx->transient->gb, args);
	fyai_error_check(ctx, json, err,
			 "btw: could not encode the question");
	call = fy_mapping(ctx->transient->gb, "type", "function_call",
			  "name", "agent", "arguments", json);
	run = calloc(1, sizeof(*run));
	fyai_error_check(ctx, run, err,
			 "btw: could not allocate the side question");
	run->ctx = ctx;
	run->branch = fyai_ctx_keep_str(ctx, branch);
	fyai_error_check(ctx, run->branch, err_run,
			 "btw: could not retain the branch name");
	run->group = fyai_tool_job_group_create_notify(ctx,
			session_btw_complete, run);
	fyai_error_check(ctx, run->group, err_run,
			 "btw: could not create the side question group");
	rc = fyai_tool_job_group_add(run->group, call);
	fyai_error_check(ctx, !rc, err_group,
			 "btw: could not add the side question");
	rc = fyai_tool_job_group_submit(run->group);
	fyai_error_check(ctx, !rc, err_group,
			 "btw: could not start the side question");
	run->next = ctx->jobs->btw;
	ctx->jobs->btw = run;
	fyai_result(ctx, "btw: %s", branch);
	return 0;
err_group:
	fyai_tool_job_group_destroy(run->group);
err_run:
	free(run);
err:
	return -1;
}

int fyai_session_slash(struct fyai_ctx *ctx, const char *line)
{
	const char *name;
	char title[64];
	size_t len;
	bool own_transient;
	bool error;
	bool pane_output;
	bool view;
	int rc;

	name = line + 1;	/* skip '/' */
	len = strcspn(name, " \t");
	if (!len) {
		fyai_error(ctx, "unknown command '%s' (try /help)", line);
		goto out_report;
	}
	/* The registry takes an exact name, else a unique prefix. */
	if (!fyai_cmd_session_exact(name, len) &&
	    fyai_cmd_session_prefix(name, len) != 1) {
		fyai_error(ctx, "unknown or ambiguous command '%.*s' (try /help)",
			   (int)(len + 1), line);
		goto out_report;
	}
	/* /exit and /quit end the session; they present nothing. */
	if (fyai_cmd_session_ends(name))
		return 1;

	snprintf(title, sizeof(title), "%.*s", (int)len, name);
	fyai_ui_pane_begin(ctx);

	/* Backends build turns/generics; give them a transient builder. */
	own_transient = !ctx->transient->gb;
	if (own_transient && fyai_setup_transient_builder(ctx)) {
		fyai_ui_pane_end(ctx, title, true, true);
		return 0;
	}

	view = false;
	rc = fyai_cmd_session_run(ctx, name, &view);
	if (own_transient)
		fyai_cleanup_transient_builder(ctx);
	if (!rc && ctx->cfg->reload_branch) {
		fyai_diag_drain(fyai_ctx_diag(ctx));
		fyai_ui_pane_end(ctx, title, false, true);
		return 1;
	}

	/*
	 * A backend collects rather than prints, so report here - before the
	 * banner repaints the footer - or the command would fail silently.
	 */
	error = rc || fyai_diag_got_error(fyai_ctx_diag(ctx));
	fyai_diag_drain(fyai_ctx_diag(ctx));
	/*
	 * A view is a record the user reads and scrolls back to, not a
	 * transient status: commit it to the scrollback instead of a pane.
	 */
	pane_output = !view;
	fyai_ui_pane_end(ctx, title, error, pane_output);

	/* Settings/model/context may have changed; reflect it in the footer. */
	fyai_session_banner_update(ctx);
	return 0;

out_report:
	/*
	 * Nothing ran, so the footer is still good; report and go straight back
	 * to the prompt rather than leaving the complaint until the next drain.
	 */
	fyai_ui_pane_begin(ctx);
	fyai_diag_drain(fyai_ctx_diag(ctx));
	fyai_ui_pane_end(ctx, "error", true, true);
	return 0;
}

/*
 * A slash line typed while a model turn is in flight runs now only when it
 * cannot disturb that turn. Anything else stays queued behind it: the line
 * waits in the input queue and the prompt runs it once the turn is done.
 * Reads of stored state and the work-pane controls are immediate; a mutation
 * of the session, the configuration, or live work waits. A bare setting
 * prints its value (immediate); a value changes it (waits). Return true
 * when @line may run while @busy.
 */
bool fyai_session_slash_immediate(struct fyai_ctx *ctx, const char *line,
				  bool busy)
{
	if (!busy)
		return true;
	if (!ctx || !line || line[0] != '/' || line[1] == '/')
		return false;
	return fyai_cmd_session_immediate(line + 1);
}

/* ---- tab completion ------------------------------------------------------ */

char *fyai_readline(struct fyai_ctx *ctx, const char *prompt)
{
	char *line = NULL;
	size_t cap = 0;
	ssize_t len;

	assert(ctx);
	if (fyai_ui_active(ctx))
		return fyai_ui_readline(ctx);
	if (isatty(STDIN_FILENO) && prompt) {
		fputs(prompt, stderr);
		fflush(stderr);
	}
	len = getline(&line, &cap, stdin);
	if (len < 0) { free(line); return NULL; }
	while (len && (line[len - 1] == '\n' || line[len - 1] == '\r'))
		line[--len] = '\0';
	return line;
}

struct session_complete {
	struct fytim_completions *lc;
	size_t word;
};

/* The popup shows the word a candidate puts in the line, and its title. */
static void session_complete_add(void *arg, const char *value,
				 const char *description)
{
	struct session_complete *sc = arg;
	const char *word = value + sc->word;
	size_t len = strlen(word);

	while (len && word[len - 1] == ' ')
		len--;
	(void)fytim_completion_add_item(sc->lc, value,
					fy_sprintfa("%.*s", (int)len, word),
					description);
}

/*
 * Complete the @PATH that ends @buf: each entry of its directory that starts
 * with what is typed, e.g. "see @no" gives "see @notes.txt ". Only the word
 * that ends the line is completed, and only when it starts with "@". A path
 * is read from the working directory of the process, as the mention parser
 * reads it, and ~/ is the home directory and stays in the line.
 *
 * A name is escaped for the parser: blank, backslash and both quotes get a
 * backslash. The parser needs only the blank and the backslash outside of a
 * quote; the set is wider on purpose, so that a name is also safe inside a
 * quote that the user types later. A file takes a trailing blank, which ends
 * the mention. A directory ends with "/" and takes none, so a second Tab goes
 * on inside it. A candidate that does not fit the buffers is left out.
 */
static void session_complete_mention(const char *buf,
				     struct fytim_completions *lc)
{
	char path[PATH_MAX], label[PATH_MAX + 2], esc[2 * PATH_MAX];
	char *typed, *line, *full;
	struct dirent **names, *de;
	struct stat st;
	const char *s, *base;
	char dir[PATH_MAX], entry[PATH_MAX];
	size_t at, n, i, blen, dlen, cap;
	bool isdir;
	int len, count, k;

	/* the word at the end of the line, after its last blank */
	at = 0;
	for (s = buf; *s; s++) {
		if (*s == '\\' && s[1]) {
			s++;
			continue;
		}
		if (isspace((unsigned char)*s))
			at = (size_t)(s - buf) + 1;
	}
	if (buf[at] != '@' || buf[at + 1] == '@')
		return;
	/* what is typed of the path, unescaped */
	n = strlen(buf + at + 1);
	typed = malloc(n + 1);
	if (!typed)
		return;
	for (i = 0, s = buf + at + 1; *s; s++) {
		if ((*s == '"' || *s == '\'') && s == buf + at + 1)
			continue;
		if (*s == '\\' && s[1])
			s++;
		typed[i++] = *s;
	}
	typed[i] = '\0';
	base = strrchr(typed, '/');
	base = base ? base + 1 : typed;
	dlen = (size_t)(base - typed);
	blen = strlen(base);
	len = snprintf(dir, sizeof(dir), "%.*s", (int)dlen, typed);
	if (len < 0 || (size_t)len >= sizeof(dir))
		goto out_typed;
	full = fyai_media_path(*dir ? dir : ".");
	/* in the order of the names, so that the popup is the same each time */
	count = full ? scandir(full, &names, NULL, alphasort) : -1;
	if (count < 0)
		goto out_full;
	cap = at + sizeof(esc) + 3;
	line = malloc(cap);
	if (!line)
		goto out_names;
	(void)fytim_completion_set_anchor(lc, at);
	for (k = 0; k < count; k++) {
		de = names[k];
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
			continue;
		if (de->d_name[0] == '.' && base[0] != '.')
			continue;
		if (strncmp(de->d_name, base, blen))
			continue;
		len = snprintf(entry, sizeof(entry), "%s/%s", full, de->d_name);
		if (len < 0 || (size_t)len >= sizeof(entry))
			continue;
		isdir = !stat(entry, &st) && S_ISDIR(st.st_mode);
		len = snprintf(path, sizeof(path), "%s%s%s", dir, de->d_name,
			       isdir ? "/" : "");
		if (len < 0 || (size_t)len >= sizeof(path))
			continue;
		for (i = 0, s = path; *s; s++) {
			if (isspace((unsigned char)*s) || *s == '\\' ||
			    *s == '"' || *s == '\'')
				esc[i++] = '\\';
			esc[i++] = *s;
		}
		esc[i] = '\0';
		len = snprintf(line, cap, "%.*s@%s%s", (int)at, buf, esc,
			       isdir ? "" : " ");
		if (len < 0 || (size_t)len >= cap)
			continue;
		snprintf(label, sizeof(label), "@%s", path);
		(void)fytim_completion_add_item(lc, line, label,
						isdir ? "directory" : NULL);
	}
	free(line);
out_names:
	for (k = 0; k < count; k++)
		free(names[k]);
	free(names);
out_full:
	free(full);
out_typed:
	free(typed);
}

void fyai_session_completion(struct fyai_ctx *ctx, const char *buf,
				     struct fytim_completions *lc)
{
	struct session_complete sc;

	if (!ctx)
		return;
	/* A "!" line is a command of the shell: its "@" names no fyai path. */
	if (buf[0] == '!')
		return;
	if (buf[0] != '/') {
		session_complete_mention(buf, lc);
		return;
	}
	sc.lc = lc;
	sc.word = fyai_cmd_session_word(buf);
	(void)fytim_completion_set_anchor(lc, sc.word);
	fyai_cmd_session_complete(ctx, buf, session_complete_add, &sc);
}
