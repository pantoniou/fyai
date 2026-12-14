/*
 * fyai_turn.c - canonical turn construction and traversal
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_UNKNOWN

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdlib.h>

#include "fyai_provider.h"
#include "fyai_media.h"
#include "fyai_turn.h"

static fy_generic fyai_turn_meta_set(struct fyai_ctx *ctx, fy_generic turn,
				     const char *key, fy_generic value)
{
	struct fy_generic_builder *gb;
	fy_generic meta;
	fy_generic v;

	gb = fyai_ctx_transient_gb(ctx);
	meta = fyai_turn_meta(turn);
	if (fy_is_invalid(meta) || fy_is_null(meta))
		meta = fy_map_empty;

	meta = fy_assoc(gb, meta, key, value);
	v = fy_assoc(gb, turn, "metadata", meta);
	if (fy_is_invalid(v))
		fyai_error(ctx, "could not update the turn metadata");
	return v;
}

static fy_generic fyai_make_turn(struct fyai_ctx *ctx, fy_generic previous,
				 fy_generic messages)
{
	struct fy_generic_builder *gb;
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic meta;
	fy_generic turn;

	gb = fyai_ctx_transient_gb(ctx);
	/*
	 * Record how the turn was produced: provider/API identity and the
	 * sampling parameters. Pure provenance for dump/stats - continuations
	 * take their settings from the arena config published with the root.
	 */
	meta = fy_null_filtered_mapping(gb,
		"api", fyai_api_to_string(cfg->api_mode),
		"provider", cfg->provider ? cfg->provider : "",
		"model", cfg->model ? cfg->model : "",
		"temperature", cfg->temperature,
		"reasoning_effort", cfg->reasoning_effort && *cfg->reasoning_effort ?
				fy_value(cfg->reasoning_effort) : fy_null,
		"reasoning_summary", cfg->reasoning_summary && *cfg->reasoning_summary ?
				fy_value(cfg->reasoning_summary) : fy_null);

	turn = fy_mapping(gb,
		"previous", fy_is_valid(previous) ? previous : fy_null,
		"messages", messages,
		"metadata", meta);
	if (fy_is_invalid(turn))
		fyai_error(ctx, "could not build the turn");
	return turn;
}

fy_generic fyai_turn_append(struct fyai_ctx *ctx, fy_generic turn,
				   fy_generic messages)
{
	return fyai_make_turn(ctx, turn, messages);
}

fy_generic fyai_turn_event_meta(struct fyai_ctx *ctx, fy_generic turn,
				const char *lane, unsigned long long seq,
				const char *seen_source, const char *seen_id)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic v;

	if (fy_is_invalid(turn))
		return turn;
	if (lane && seq) {
		v = fy_assoc(gb, fy_map_empty, lane, (long long)seq);
		turn = fyai_turn_meta_set(ctx, turn, "fence", v);
	}
	if (seen_source && seen_id) {
		v = fy_assoc(gb, fy_map_empty, seen_source,
			     fy_sequence(gb, fy_value(gb, seen_id)));
		turn = fyai_turn_meta_set(ctx, turn, "seen", v);
	}
	return turn;
}

fy_generic fyai_turn_append_display_output(struct fyai_ctx *ctx,
					    fy_generic turn,
					    fy_generic output)
{
	struct fy_generic_builder *gb;
	fy_generic outputs;

	if (fy_is_invalid(turn) || fy_is_invalid(output))
		return turn;

	gb = fyai_ctx_transient_gb(ctx);
	outputs = fy_get(turn, "display_outputs", fy_seq_empty);
	outputs = fy_append(gb, outputs, output);
	fyai_error_check(ctx, fy_is_valid(outputs), err,
			 "could not append display output");
	turn = fy_assoc(gb, turn, "display_outputs", outputs);
	fyai_error_check(ctx, fy_is_valid(turn), err,
			 "could not retain display output");
	return turn;
err:
	return fy_invalid;
}

fy_generic fyai_turn_set_response_id(struct fyai_ctx *ctx,
					    fy_generic turn,
					    fy_generic response_id)
{
	if (fy_is_invalid(turn) || fy_is_null(turn))
		return turn;

	return fyai_turn_meta_set(ctx, turn, "response_id", response_id);
}

bool fyai_turn_has_user_message(fy_generic turn)
{
	fy_generic msgs, m;

	msgs = fy_get(turn, "messages", fy_seq_empty);
	fy_foreach(m, msgs)
		if (fy_any_equal(fy_get(m, "role"), "user", "agent"))
			return true;
	return false;
}

bool fyai_turn_continuable(fy_generic head)
{
	fy_generic cur, msgs, last;

	fyai_turn_foreach(cur, head) {
		msgs = fy_get(cur, "messages", fy_seq_empty);
		if (fy_empty(msgs))
			continue;
		last = fy_get_at(msgs, fy_len(msgs) - 1);
		return fy_any_equal(fy_get(last, "type"), "function_call_output",
				    "shell_call_output") ||
		       fy_any_equal(fy_get(last, "role"), "user", "agent");
	}
	return false;
}

bool fyai_turn_is_system_only(fy_generic turn)
{
	fy_generic msgs, m;
	bool any;

	any = false;
	msgs = fy_get(turn, "messages", fy_seq_empty);
	fy_foreach(m, msgs) {
		if (fy_not_equal(fy_get(m, "role"), "system"))
			return false;
		any = true;
	}
	return any;
}

int fyai_turn_stack_init(struct fyai_turn_stack *stack, fy_generic turn,
			 fy_generic previous)
{
	fy_generic cur;
	size_t i, count;

	stack->items = NULL;
	stack->count = 0;

	if (fy_is_invalid(turn) || fy_is_null(turn))
		return 0;

	count = 0;
	fyai_turn_foreach(cur, turn) {
		if (fy_is_valid(previous) && cur.v == previous.v)
			break;
		count++;
	}

	if (!count)
		return 0;

	stack->items = malloc(count * sizeof(*stack->items));
	if (!stack->items)
		return -1;
	stack->count = count;

	i = count;
	fyai_turn_foreach(cur, turn) {
		if (fy_is_valid(previous) && cur.v == previous.v)
			break;
		stack->items[--i] = cur;
	}

	return 0;
}

void fyai_turn_stack_cleanup(struct fyai_turn_stack *stack)
{
	free(stack->items);
	stack->items = NULL;
	stack->count = 0;
}

fy_generic fyai_turn_messages_since(struct fyai_ctx *ctx, fy_generic turn,
					   fy_generic previous)
{
	struct fy_generic_builder *gb;
	struct fyai_turn_stack stack;
	fy_generic stream;
	size_t i;

	gb = fyai_ctx_transient_gb(ctx);
	if (fyai_turn_stack_init(&stack, turn, previous)) {
		fyai_error(ctx, "could not allocate the turn stack");
		return fy_invalid;
	}

	stream = fy_seq_empty;
	for (i = 0; i < stack.count; i++)
		stream = fy_concat(gb, stream,
				      fy_get(stack.items[i], "messages", fy_seq_empty));

	fyai_turn_stack_cleanup(&stack);

	if (fy_is_invalid(stream))
		fyai_error(ctx, "could not collect the turn messages");
	return stream;
}

/*
 * Attach the provider's verbatim wire messages to @turn under a
 * provider-streams map keyed by provider identity. The canonical
 * `messages` remain the only thing replayed to a model; this parallel stream
 * is persisted for fidelity but never sent.
 */
static fy_generic fyai_turn_attach_provider(struct fyai_ctx *ctx,
					    fy_generic turn,
					    fy_generic provider_messages)
{
	struct fy_generic_builder *gb;
	struct fyai_cfg *cfg = ctx->cfg;
	const char *name = cfg->provider ? cfg->provider : cfg->model;
	fy_generic stream;

	gb = fyai_ctx_transient_gb(ctx);
	if (fy_is_invalid(turn) ||
	    fy_is_invalid(provider_messages)) {
		fyai_error(ctx, "could not attach the provider messages");
		return fy_invalid;
	}

	stream = fy_mapping(gb, name ? name : "", provider_messages);
	turn = fy_assoc(gb, turn, "provider_stream", stream);

	if (fy_is_invalid(turn)) {
		fyai_error(ctx, "could not attach the provider messages");
		return fy_invalid;
	}
	return turn;
}

/* Persist a turn's normalized token usage in the metadata layer. */
static fy_generic fyai_turn_attach_usage(struct fyai_ctx *ctx, fy_generic turn,
					 fy_generic usage)
{
	if (fy_is_invalid(usage))
		return turn;
	return fyai_turn_meta_set(ctx, turn, "usage", usage);
}

/*
 * Persist the token extents the streamed call collected ({text, pos, lp} per
 * logprob token, {text, pos} per chunk on the fallback paths) in the metadata
 * layer, consuming the ctx hand-off so a later call never inherits them.
 */
static fy_generic fyai_turn_attach_tokens(struct fyai_ctx *ctx,
					  fy_generic turn)
{
	fy_generic extents;

	extents = ctx->turn->last_token_extents;
	ctx->turn->last_token_extents = fy_invalid;
	if (fy_is_invalid(extents))
		return turn;
	return fyai_turn_meta_set(ctx, turn, "tokens", extents);
}

/*
 * Store a model reply: the canonical messages of the grammar, which a
 * conversation can continue on another grammar, and the wire record of the
 * reply as the provider stream, which is never sent.
 */
fy_generic fyai_append_assistant_response(struct fyai_ctx *ctx,
					  fy_generic turn,
					  fy_generic response)
{
	fy_generic usage;
	fy_generic wire;

	usage = fyai_extract_usage(ctx, response);
	turn = fyai_turn_append(ctx, turn,
				fy_get(response, "messages", fy_seq_empty));
	wire = fy_get(response, "wire", fy_invalid);
	if (fy_is_valid(wire) && !fy_is_null(wire))
		turn = fyai_turn_attach_provider(ctx, turn, wire);

	turn = fyai_turn_attach_usage(ctx, turn, usage);
	return fyai_turn_attach_tokens(ctx, turn);
}

/*
 * The user's own line, with the attachments it carries. The pending parts are
 * taken here, so an attachment travels with one message and not with every
 * message after it. A run of text is a part of the sequence only when it has
 * words: a provider rejects an empty text block beside an image.
 */
fy_generic fyai_make_user_message(struct fyai_ctx *ctx, const char *text)
{
	fy_generic images, content;

	fyai_media_apply_slots(ctx, text);
	images = fyai_media_take_pending(ctx);
	if (fy_empty(images))
		return fy_mapping(ctx->arena->gb, "role", "user", "content", text);

	content = fy_seq_empty;
	if (!fy_str_empty(text))
		content = fy_sequence(ctx->arena->gb,
			fy_mapping(ctx->arena->gb, "type", FYAI_MEDIA_PART_TEXT,
				   "text", text));
	content = fy_concat(ctx->arena->gb, content, images);
	return fy_mapping(ctx->arena->gb, "role", "user", "content", content);
}

/*
 * A user-role message that the program wrote: a sub-agent instruction, a
 * replayed prompt, a protocol message. It never carries an attachment of the
 * user's, which would otherwise leave with the next instruction to a
 * sub-agent.
 */
fy_generic fyai_make_instruction_message(struct fyai_ctx *ctx, const char *text)
{
	return fy_mapping(ctx->arena->gb, "role", "user", "content", text);
}

fy_generic fyai_make_agent_message(struct fyai_ctx *ctx, const char *text,
				   const char *from, long long execution,
				   const char *id, const char *reply_to)
{
	return fy_mapping(ctx->arena->gb,
		"role", "agent", "content", text,
		"origin", fy_mapping(ctx->arena->gb,
			"branch", from, "execution", execution,
			"id", id, "reply_to", reply_to ? reply_to : ""));
}

fy_generic fyai_make_system_message(struct fyai_ctx *ctx, const char *text)
{
	return fy_mapping(ctx->arena->gb,
		"role", "system",
		"content", text);
}

/*
 * What a client that has no arena needs of one stored turn: its display
 * records, its user message as the card shows it, and the outputs of its
 * calls, which the tool rows replay from. The provider stream, the
 * configuration and the credentials stay here.
 */
bool fyai_turn_compacted(fy_generic turn)
{
	return fy_is_valid(fy_get(fyai_turn_meta(turn), "compacted_from",
				  fy_invalid));
}

fy_generic fyai_turn_wire(struct fy_generic_builder *gb, fy_generic turn)
{
	fy_generic outputs, output, messages, message, type;
	const char *user = "";

	outputs = fy_get(turn, "display_outputs", fy_seq_empty);
	/* A compacted turn is its display records: it has no user line. */
	if (fyai_turn_compacted(turn))
		return fy_mapping(gb, "messages", fy_seq_empty,
				  "display_outputs", outputs);
	fy_foreach(output, outputs)
		if (fy_any_equal(fy_get(output, "tag", fy_invalid),
				 "user", "agent"))
			user = fy_get(output, "markdown", "");
	messages = fyai_turn_has_user_message(turn) ?
		fy_sequence(gb, fy_mapping(gb, "role", "user",
					   "content", user)) :
		fy_seq_empty;
	/*
	 * The calls go with their outputs: a replay counts the calls that
	 * store no result fragment. The replies of the model go too: an
	 * exchange whose display records do not cover it, such as one that
	 * a restart split, is rebuilt from its messages, and its answer is
	 * one of them.
	 */
	fy_foreach(message, fy_get(turn, "messages", fy_seq_empty)) {
		type = fy_get(message, "type", fy_invalid);
		if (fyai_item_type_is_call(type) ||
		    fyai_item_type_is_call_output(type) ||
		    fy_equal(fy_get(message, "role", fy_invalid), "assistant"))
			messages = fy_append(gb, messages, message);
	}
	return fy_mapping(gb, "messages", messages, "display_outputs", outputs);
}
