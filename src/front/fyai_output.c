/*
 * fyai_output.c - context-owned tagged transcript documents
 *
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_DISPLAY

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai_mdimage.h"
#include "fyai_media.h"
#include "fyai_output.h"
#include "fyai_tool_meter.h"
#include "fyai_uidraw.h"
#include "fyai_uitranscript.h"
#include "fyai_acp.h"
#include "fyai_agents.h"
#include "fyai_session.h"
#include "fyai_sink.h"
#include "fyai_turn.h"

/* Durable Markdown source and fragment markers for one transcript document. */
struct fyai_display_output {
	enum fyai_output_tag tag;
	struct fyai_buf markdown;
	fy_generic fragments;
	/* The builder the fragments live in: a later call with another builder
	 * (a scratch line beside the turn) must not append to them. */
	struct fy_generic_builder *gb;
	size_t banner_len;
	bool reasoning;
	bool paused;		/* the live render stopped at a checkpoint */
	bool ended;		/* the transcript store has its end */
};

const char *fyai_output_tag_name(enum fyai_output_tag tag)
{
	switch (tag) {
	case FYAI_OUTPUT_SYSTEM:
		return "system";
	case FYAI_OUTPUT_USER:
		return "user";
	case FYAI_OUTPUT_AGENT:
		return "agent";
	case FYAI_OUTPUT_ASSISTANT:
		return "assistant";
	}
	return "assistant";
}

void fyai_output_cleanup(struct fyai_ctx *ctx)
{
	if (!ctx || !ctx->out->display_output)
		return;
	/* A document that ends unrecorded is discarded. The renderer of the
	 * UI model draws the live document from the transcript store. */
	if (!ctx->out->display_output->ended) {
		fyai_uitranscript_end(ctx, "discarded");
	}
	free(ctx->out->display_output->markdown.data);
	free(ctx->out->display_output);
	ctx->out->display_output = NULL;
}

int fyai_output_begin(struct fyai_ctx *ctx, enum fyai_output_tag tag)
{
	struct fyai_display_output *output;

	if (!ctx)
		return -1;
	fyai_output_cleanup(ctx);
	output = calloc(1, sizeof(*output));
	fyai_error_check(ctx, output, err,
			 "could not allocate display output");
	output->tag = tag;
	output->fragments = fy_seq_empty;
	output->gb = ctx->transient->gb;
	ctx->out->display_output = output;
	fyai_uitranscript_begin(ctx, fyai_output_tag_name(tag));
	return 0;
err:
	return -1;
}

static int fyai_output_record_source(struct fyai_ctx *ctx, const char *text,
				     size_t len)
{
	struct fyai_display_output *output = ctx->out->display_output;
	int rc;

	rc = fyai_buf_reserve(&output->markdown,
				     output->markdown.len + len + 1);
	fyai_error_check(ctx, !rc, err,
		"could not grow display output");
	memcpy(output->markdown.data + output->markdown.len, text, len);
	output->markdown.len += len;
	output->markdown.data[output->markdown.len] = '\0';
	return 0;
err:
	return -1;
}

int fyai_output_append(struct fyai_ctx *ctx, const char *text, size_t len)
{
	int rc;

	if (!ctx || !ctx->out->display_output || (!text && len))
		return -1;
	if (!len)
		return 0;
	rc = fyai_output_record_source(ctx, text, len);
	fyai_error_check(ctx, !rc, err,
			 "could not grow display output");
	fyai_uitranscript_append(ctx, text, len, true);
	if (ctx->out->display_output->tag == FYAI_OUTPUT_ASSISTANT &&
	    ctx->out->display_output->markdown.len -
	    ctx->out->display_output->banner_len >= 256) {
		ctx->out->display_output->banner_len =
			ctx->out->display_output->markdown.len;
		fyai_session_banner_update(ctx);
	}
	return 0;
err:
	return -1;
}

int fyai_output_append_recorded(struct fyai_ctx *ctx, const char *text,
				size_t len)
{
	if (!ctx || !ctx->out->display_output || (!text && len))
		return -1;
	if (!len)
		return 0;
	if (fyai_output_record_source(ctx, text, len))
		return -1;
	fyai_uitranscript_append(ctx, text, len, false);
	return 0;
}

int fyai_output_append_string(struct fyai_ctx *ctx, const char *text)
{
	return fyai_output_append(ctx, text ? text : "",
				  text ? strlen(text) : 0);
}

int fyai_output_printf(struct fyai_ctx *ctx, const char *fmt, ...)
{
	va_list ap;
	char *text;
	int len;
	int rc;

	va_start(ap, fmt);
	len = vasprintf(&text, fmt, ap);
	va_end(ap);
	fyai_error_check(ctx, len >= 0, err,
			 "could not format display output");
	rc = fyai_output_append(ctx, text, (size_t)len);
	free(text);
	fyai_error_check(ctx, !rc, err,
			 "could not append display output");
	return 0;
err:
	return -1;
}

int fyai_output_start_block(struct fyai_ctx *ctx)
{
	struct fyai_display_output *output;
	size_t len;

	if (!ctx || !ctx->out->display_output)
		return -1;
	output = ctx->out->display_output;
	len = output->markdown.len;

	if (!len)
		return 0;
	if (output->markdown.data[len - 1] != '\n')
		return fyai_output_append_string(ctx, "\n\n");
	if (len < 2 || output->markdown.data[len - 2] != '\n')
		return fyai_output_append_string(ctx, "\n");
	return 0;
}

/*
 * Reasoning is ordinary Markdown inside the assistant document. A blockquote
 * is deliberately used instead of per-line emphasis: it remains well-formed
 * while arbitrary provider chunks split in the middle of a line.
 */
int fyai_output_reasoning_append(struct fyai_ctx *ctx, const char *text)
{
	struct fyai_display_output *output;
	const char *p, *nl;
	size_t len;

	if (!ctx || !ctx->out->display_output || !text || !*text)
		return 0;
	output = ctx->out->display_output;
	if (!output->reasoning) {
		if (fyai_output_start_block(ctx))
			return -1;
		if (fyai_output_printf(ctx, "%s> ", FYAI_REASONING_HEAD))
			return -1;
		output->reasoning = true;
	}
	p = text;
	while (*p) {
		nl = strchr(p, '\n');
		len = nl ? (size_t)(nl - p) : strlen(p);
		if (len && fyai_output_append(ctx, p, len))
			return -1;
		if (!nl)
			break;
		if (fyai_output_append_string(ctx, "\n> "))
			return -1;
		p = nl + 1;
	}
	return 0;
}

bool fyai_output_reasoning_open(const struct fyai_ctx *ctx)
{
	return ctx && ctx->out->display_output &&
	       ctx->out->display_output->reasoning;
}

int fyai_output_reasoning_finish(struct fyai_ctx *ctx)
{
	struct fyai_display_output *output;

	if (!ctx || !ctx->out->display_output)
		return 0;
	output = ctx->out->display_output;
	if (!output->reasoning)
		return 0;
	output->reasoning = false;
	return fyai_output_append_string(ctx, "\n\n");
}

const char *fyai_output_markdown(const struct fyai_ctx *ctx, size_t *len)
{
	if (len)
		*len = ctx && ctx->out->display_output ?
			ctx->out->display_output->markdown.len : 0;
	return ctx && ctx->out->display_output &&
	       ctx->out->display_output->markdown.data ?
		ctx->out->display_output->markdown.data : "";
}

long long fyai_output_estimated_tokens(const struct fyai_ctx *ctx)
{
	const struct fyai_display_output *output;

	output = ctx ? ctx->out->display_output : NULL;
	if (!output || output->tag != FYAI_OUTPUT_ASSISTANT)
		return 0;
	return (long long)(output->markdown.len + 3) / 4;
}

bool fyai_output_renders_live(const struct fyai_ctx *ctx)
{
	return ctx && ctx->out->display_output && fyai_sink_doc_is_live(ctx->out->sink);
}

int fyai_output_add_fragment(struct fyai_ctx *ctx, const char *kind,
			     size_t start, size_t end, const char *lang,
			     const char *tool)
{
	struct fyai_display_output *output;
	fy_generic fragment;

	if (!ctx || !ctx->out->display_output || end < start)
		return -1;
	output = ctx->out->display_output;
	fragment = fy_null_filtered_mapping(
		"kind", kind,
		"start", (long long)start,
		"end", (long long)end,
		"lang", lang && *lang ? fy_value(lang) : fy_null,
		"tool", tool && *tool ? fy_value(tool) : fy_null);
	fyai_uitranscript_fragment(ctx, fragment);
	output->fragments = fy_append(ctx->transient->gb, output->fragments,
				      fragment);
	fyai_error_check(ctx, fy_is_valid(output->fragments), err,
			 "could not append display fragment");
	return 0;
err:
	return -1;
}

int fyai_output_add_diff_fragment(struct fyai_ctx *ctx, size_t start, size_t end,
				  const char *digest, const char *storage,
				  const char *before, const char *after,
				  fy_generic calls)
{
	struct fyai_display_output *output;
	fy_generic fragment;

	if (!ctx || !ctx->out->display_output || end < start)
		return -1;
	output = ctx->out->display_output;
	fragment = fy_null_filtered_mapping(
		"kind", "tool_text",
		"start", (long long)start,
		"end", (long long)end,
		"lang", "diff",
		"tool", "diff",
		"calls", fy_is_sequence(calls) ? calls : fy_null,
		"digest", !fy_str_empty(digest) ? fy_value(digest) : fy_null,
		"storage", !fy_str_empty(storage) ? fy_value(storage) : fy_null,
		"before", !fy_str_empty(before) ? fy_value(before) : fy_null,
		"after", !fy_str_empty(after) ? fy_value(after) : fy_null);
	fyai_uitranscript_fragment(ctx, fragment);
	output->fragments = fy_append(ctx->transient->gb, output->fragments,
				      fragment);
	fyai_error_check(ctx, fy_is_valid(output->fragments), err,
			 "could not append display fragment");
	return 0;
err:
	return -1;
}

/* Store a tool title fragment and its outcome. */
bool fyai_output_owns_builder(struct fyai_ctx *ctx, struct fy_generic_builder *gb)
{
	return ctx && ctx->out->display_output &&
	       ctx->out->display_output->gb == gb;
}

int fyai_output_add_tool_head_fragment(struct fyai_ctx *ctx, size_t start,
				       size_t end, const char *tool,
				       const char *call, bool ok,
				       const char *cause,
				       const struct fyai_tool_meter *meter,
				       bool shown)
{
	struct fyai_display_output *output;
	fy_generic fragment, mirrored, gmeter;
	int rc;

	if (!ctx || !ctx->out->display_output || end < start)
		return -1;
	output = ctx->out->display_output;
	gmeter = fyai_tool_meter_generic(ctx->transient->gb, meter);
	fragment = fy_null_filtered_mapping(
		"kind", "tool_head",
		"start", (long long)start,
		"end", (long long)end,
		"tool", !fy_str_empty(tool) ? fy_value(tool) : fy_null,
		"call", !fy_str_empty(call) ? fy_value(call) : fy_null,
		"ok", ok ? fy_true : fy_false,
		"cause", !fy_str_empty(cause) ? fy_value(cause) : fy_null,
		"meter", gmeter);
	/* How the call was presented is not part of the record. */
	mirrored = shown ? fy_assoc(ctx->transient->gb, fragment, "shown",
				    fy_true) : fragment;
	fyai_error_check(ctx, fy_is_valid(mirrored), err,
			 "could not make the tool head fragment of the display");
	fyai_uitranscript_fragment(ctx, mirrored);
	output->fragments = fy_append(ctx->transient->gb, output->fragments,
				      fragment);
	fyai_error_check(ctx, fy_is_valid(output->fragments), err,
			 "could not append tool head fragment");
	rc = fyai_acp_worker_tool(ctx, tool, ok, cause);
	fyai_error_check(ctx, !rc, err,
			 "could not send ACP tool update");
	return 0;
err:
	return -1;
}

/*
 * The display that follows the transcript store pauses the document. That
 * display can be in another process: the sink of a worker is not live, but
 * the page of its client is.
 */
int fyai_output_checkpoint(struct fyai_ctx *ctx)
{
	if (!ctx || !ctx->out->display_output)
		return 0;
	ctx->out->display_output->paused = true;
	fyai_uitranscript_pause(ctx, true);
	return 0;
}

int fyai_output_resume(struct fyai_ctx *ctx)
{
	if (!ctx || !ctx->out->display_output)
		return 0;
	if (!ctx->out->display_output->paused)
		return 0;
	ctx->out->display_output->paused = false;
	fyai_uitranscript_pause(ctx, false);
	return 0;
}

/*
 * Build a display fragment for @ref. Persisted fragments store only the
 * target path and BLAKE3 digest so replay can verify the file without storing
 * bytes the model never sees. Set @bytes to include raw data for live UI
 * mirrors.
 */
static fy_generic fyai_output_image_fragment(struct fy_generic_builder *gb,
					     const struct fyai_mdimage_ref *ref,
					     bool bytes)
{
	fy_generic f;

	f = fy_mapping(gb, "kind", "image",
		       "start", (long long)ref->start,
		       "end", (long long)ref->end,
		       "digest", ref->digest,
		       "target", ref->target,
		       "media_type", fyai_media_type_name(ref->type),
		       "width", (long long)ref->width,
		       "height", (long long)ref->height);
	return bytes ? fy_assoc(gb, f, "data", ref->data) : f;
}

/* Maximum inline images rendered per assistant answer. */
#define OUTPUT_IMAGES 8

/* Return true if @ref overlaps any existing entry in @fragments. */
static bool output_range_taken(fy_generic fragments,
			       const struct fyai_mdimage_ref *ref)
{
	fy_generic f;

	fy_foreach(f, fragments)
		if (ref->start < fy_get(f, "end", (size_t)0) &&
		    fy_get(f, "start", (size_t)0) < ref->end)
			return true;
	return false;
}

/*
 * Merge standalone local image fragments into @output in source order without
 * raw bytes, and publish copies with bytes to live UI mirrors.
 */
static void fyai_output_images(struct fyai_ctx *ctx,
			       struct fyai_display_output *output)
{
	struct fyai_mdimage_ref refs[OUTPUT_IMAGES];
	struct fy_generic_builder *gb = ctx->transient->gb;
	fy_generic merged = fy_seq_empty, f;
	size_t n, i, next = 0;

	if (output->tag != FYAI_OUTPUT_ASSISTANT || !ctx->cfg->markdown ||
	    !output->markdown.data)
		return;
	n = fyai_mdimage_refs(ctx, output->markdown.data, refs, OUTPUT_IMAGES);
	fy_foreach(f, output->fragments) {
		for (; next < n && refs[next].start <= fy_get(f, "start", (size_t)0);
		     next++)
			if (!output_range_taken(output->fragments, &refs[next]))
				merged = fy_append(gb, merged,
					fyai_output_image_fragment(gb, &refs[next], false));
		merged = fy_append(gb, merged, f);
	}
	for (; next < n; next++)
		if (!output_range_taken(output->fragments, &refs[next]))
			merged = fy_append(gb, merged,
				fyai_output_image_fragment(gb, &refs[next], false));
	if (fy_is_valid(merged)) {
		for (i = 0; i < n; i++)
			if (!output_range_taken(output->fragments, &refs[i]))
				fyai_uitranscript_fragment(ctx,
					fyai_output_image_fragment(gb, &refs[i], true));
		output->fragments = merged;
	}
	fyai_mdimage_refs_free(refs, n);
}

fy_generic fyai_output_finalize(struct fyai_ctx *ctx, fy_generic turn,
				bool aborted)
{
	struct fyai_display_output *output;
	const char *state = aborted ? "aborted" : "finalized";
	fy_generic record;

	if (!ctx || !ctx->out->display_output || fy_is_invalid(turn))
		return turn;
	if (fy_is_null(turn)) {
		fyai_output_cleanup(ctx);
		return turn;
	}
	output = ctx->out->display_output;
	(void)fyai_output_reasoning_finish(ctx);
	if (!aborted)
		fyai_output_images(ctx, output);
	fyai_uitranscript_end(ctx, state);
	output->ended = true;
	record = fy_mapping(
		"tag", fyai_output_tag_name(output->tag),
		"markdown", output->markdown.data ? output->markdown.data : "",
		"state", state,
		"fragments", output->fragments);
	turn = fyai_turn_append_display_output(ctx, turn, record);
	fyai_agents_output(ctx);
	fyai_output_cleanup(ctx);
	return turn;
}

/*
 * Give a mirror the image attachments that the user message took, with their
 * bytes. The fragment is for the mirrored document only: the stored output
 * keeps the reference rows, and the bytes are in the message. A terminal
 * draws PNG only, and the mirror, which knows its terminal, converts.
 */
static void fyai_output_send_images(struct fyai_ctx *ctx)
{
	fy_generic part, fragment;

	fy_foreach(part, ctx->turn->media_taken) {
		if (!fyai_media_part_is_image(part) ||
		    !fyai_media_part_has_bytes(part))
			continue;
		fragment = fy_null_filtered_mapping(
			"kind", "image",
			"start", 0LL,
			"end", 0LL,
			"digest", fy_get(part, "digest", ""),
			"media_type", fy_get(part, "media_type", ""),
			"width", fy_get(part, "width", 0LL),
			"height", fy_get(part, "height", 0LL),
			"data", fy_get(part, "data", fy_invalid));
		fyai_uitranscript_fragment(ctx, fragment);
	}
	ctx->turn->media_taken = fy_seq_empty;
}

fy_generic fyai_output_record(struct fyai_ctx *ctx, fy_generic turn,
			      enum fyai_output_tag tag, const char *markdown)
{
	if (fyai_output_begin(ctx, tag) ||
	    fyai_output_append_string(ctx, markdown)) {
		fyai_error(ctx, "could not build display output");
		fyai_output_abort(ctx);
		return fy_invalid;
	}
	if (tag == FYAI_OUTPUT_USER)
		fyai_output_send_images(ctx);
	return fyai_output_finalize(ctx, turn, false);
}

void fyai_output_abort(struct fyai_ctx *ctx)
{
	fyai_output_cleanup(ctx);
}
