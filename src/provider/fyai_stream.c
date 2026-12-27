/*
 * fyai_stream.c - HTTP response transport and SSE assembly
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_STREAM

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "fyai_host.h"
#include "fyai_sink.h"
#include "fyai_markdown.h"
#include "fyai_output.h"
#include "fyai_display.h"
#include "fyai_tools.h"
#include "fyai_log.h"
#include "fyai_grammar.h"
#include "fyai_provider.h"
#include "fyai_provider_error.h"
#include "fyai_curl.h"
#include "fyai_xfer.h"
#include "fyai_event.h"
#include "fyai_agent.h"
#include "fyai_acp.h"
#include "fyai_agents.h"
#include "fyai_stream.h"
#include "fyai_terminal.h"
#include "fyai_tool_intake.h"
#include "fyai_ui.h"

struct stream_spinner {
	size_t frame;
	bool active;
};

/*
 * What a request waits on between two transfers: the timer in BACKOFF. The
 * login is not a phase of the request: the transfer renews it (fyai_xfer.c).
 */
enum fyai_retry_phase {
	FYAI_RETRY_IDLE,	/* a transfer runs, or the request settled */
	FYAI_RETRY_BACKOFF,	/* the timer waits out the retry delay */
};

/*
 * The retry state that the stream and the buffered request share. It
 * survives a resubmit of the request.
 *
 * band is not a phase: it is open from the first retry report to the settle of
 * the request, across the phases.
 */
struct fyai_retry {
	enum fyai_retry_phase phase;
	struct fyai_event_source *timer;
	int attempt;			/* attempts made */
	bool band;			/* the shared band is ours */
};

struct stream_response {
	struct fyai_ctx *ctx;
	struct fyai_xfer *transfer;
	struct fyai_retry retry;
	/* A transient provider error received inside an HTTP 200 stream. */
	bool retry_hint;
	char *retry_cause;
	struct fyai_stream_callbacks callbacks;
	fy_generic result;
	enum fyai_stream_state state;
	struct fy_generic_builder *gb;
	struct stream_spinner spinner;
	struct fyai_buf raw;
	struct fyai_buf line;
	struct fyai_buf reasoning_text;
	size_t reasoning_active_rows;
	/* What the grammar parses the reply into. */
	struct fyai_stream_parse parse;
	fy_generic emitted_tools;
	/* Live indicator for streamed tool calls, created on first partial bytes. */
	struct fyai_tool_intake *intake;
	bool printed_content;
	bool printed_reasoning;
	bool cancel_requested;
	size_t received_bytes;
	size_t content_bytes;
	size_t content_chunks_count;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *stream_response_ctx(const struct stream_response *o)
{
	return o->ctx;
}

static struct stream_response *parse_stream(struct fyai_stream_parse *p)
{
	return (struct stream_response *)
		((char *)p - offsetof(struct stream_response, parse));
}

static bool stream_state_terminal(enum fyai_stream_state state)
{
	return state == FYAISS_COMPLETED ||
	       state == FYAISS_CANCELLED ||
	       state == FYAISS_FAILED;
}

static const char *stream_state_name(enum fyai_stream_state state)
{
	static const char * const names[] = {
		[FYAISS_NEW] = "new",
		[FYAISS_SUBMITTED] = "submitted",
		[FYAISS_STREAMING] = "streaming",
		[FYAISS_RETRYING] = "retrying",
		[FYAISS_CANCELLING] = "cancelling",
		[FYAISS_COMPLETED] = "completed",
		[FYAISS_CANCELLED] = "cancelled",
		[FYAISS_FAILED] = "failed",
	};

	if ((unsigned int)state >= ARRAY_SIZE(names) ||
	    !names[state])
		return "unknown";
	return names[state];
}

static bool stream_state_transition_valid(enum fyai_stream_state from,
					  enum fyai_stream_state to)
{
	switch (from) {
	case FYAISS_NEW:
		return to == FYAISS_SUBMITTED || to == FYAISS_FAILED;
	case FYAISS_SUBMITTED:
	case FYAISS_STREAMING:
		return to == FYAISS_STREAMING ||
		       to == FYAISS_RETRYING ||
		       to == FYAISS_CANCELLING ||
		       to == FYAISS_COMPLETED ||
		       to == FYAISS_CANCELLED ||
		       to == FYAISS_FAILED;
	case FYAISS_RETRYING:
		return to == FYAISS_SUBMITTED ||
		       to == FYAISS_CANCELLING ||
		       to == FYAISS_FAILED;
	case FYAISS_CANCELLING:
		return to == FYAISS_CANCELLED || to == FYAISS_FAILED;
	case FYAISS_COMPLETED:
	case FYAISS_CANCELLED:
	case FYAISS_FAILED:
		return false;
	}
	return false;
}

static void stream_state_transition(struct stream_response *stream,
				    enum fyai_stream_state state)
{
	if (!stream_state_transition_valid(stream->state, state)) {
		fyai_error(stream_response_ctx(stream), "invalid response stream transition "
			   "from %s to %s",
			   stream_state_name(stream->state),
			   stream_state_name(state));
		if (!stream_state_terminal(stream->state))
			stream->state = FYAISS_FAILED;
		return;
	}
	if (stream_response_ctx(stream)->cfg->debug)
		fyai_debug(stream_response_ctx(stream), "response stream state %s -> %s",
			   stream_state_name(stream->state),
			   stream_state_name(state));
	stream->state = state;
	/* Close any active tool-intake indicator on terminal state or retry. */
	if (stream_state_terminal(state) || state == FYAISS_RETRYING)
		fyai_tool_intake_stop(stream->intake);
}

static int append_mem(struct fyai_buf *buf, const char *data, size_t len)
{
	if (fyai_buf_reserve(buf, buf->len + len + 1))
		return -1;

	memcpy(buf->data + buf->len, data, len);
	buf->len += len;
	buf->data[buf->len] = '\0';
	return 0;
}

static void stream_spinner_clear(struct fyai_ctx *ctx,
				 struct stream_spinner *spinner)
{
	if (!spinner->active)
		return;

	(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_STATUS,
			      FYAI_ANSI_ERASE_LINE,
			      sizeof(FYAI_ANSI_ERASE_LINE) - 1);
	spinner->active = false;
}

static void stream_response_cleanup(struct stream_response *stream)
{
	stream_spinner_clear(stream_response_ctx(stream), &stream->spinner);
	fyai_tool_intake_destroy(stream->intake);
	stream->intake = NULL;
	free(stream->retry_cause);
	free(stream->raw.data);
	free(stream->line.data);
	free(stream->reasoning_text.data);
	fyai_grammar_stream_close(&stream->parse);
	if (stream->gb)
		fy_generic_builder_destroy(stream->gb);
}

static int stream_response_init(struct stream_response *stream,
				struct fyai_ctx *ctx)
{
	struct fy_generic_builder_cfg gb_cfg;

	memset(&gb_cfg, 0, sizeof(gb_cfg));
	gb_cfg.flags = FYGBCF_CREATE_ALLOCATOR |
		       FYGBCF_SCOPE_LEADER |
		       FYGBCF_DEDUP_ENABLED;
	gb_cfg.parent = ctx->arena->gb;

	stream->ctx = ctx;
	stream->parse.ctx = ctx;
	stream->parse.content_chunks = fy_seq_empty;
	stream->parse.tool_calls = fy_seq_empty;
	stream->emitted_tools = fy_seq_empty;
	stream->parse.metadata = fy_map_empty;
	stream->parse.finish_reason = fy_invalid;
	stream->parse.usage = fy_invalid;
	stream->parse.token_extents = fy_seq_empty;
	stream->result = fy_invalid;
	stream->gb = fy_generic_builder_create(&gb_cfg);
	if (!stream->gb)
		return -1;
	stream->parse.gb = stream->gb;
	return fyai_grammar_stream_open(ctx, &stream->parse);
}

static size_t count_newlines(const char *s, size_t len)
{
	size_t i;
	size_t count;

	count = 0;
	for (i = 0; i < len; i++)
		if (s[i] == '\n')
			count++;
	return count;
}

static void stream_write_content(struct stream_response *stream,
				 const char *text)
{
	struct fyai_ctx *ctx = stream_response_ctx(stream);
	size_t len;

	len = strlen(text);
	/* Record and present the response through the active output document. */
	if (fyai_output_append(ctx, text, len))
		stream->parse.failed = true;
	fyai_acp_worker_text(ctx, text, len);
	fyai_text_observe(ctx, text, len);
	/* Send sub-agent prose to the parent tool band through JSON-RPC. */
	fyai_tool_progress_emit(ctx, text, len);
	stream->content_bytes += len;
	stream->content_chunks_count++;
	stream->printed_content = true;
}

static int stream_reasoning_markdown(struct stream_response *stream,
				     struct fyai_buf *md)
{
	const char *nl;
	const char *p;
	bool quoted;
	int len;

	quoted = markdown_reasoning_quoted(stream_response_ctx(stream)->cfg);
	if (!quoted && fyai_buf_append(md, "**💭 reasoning**\n\n"))
		return -1;

	p = stream->reasoning_text.data ? stream->reasoning_text.data : "";
	do {
		nl = strchr(p, '\n');
		len = nl ? (int)(nl - p) : (int)strlen(p);
		if (len) {
			if (fyai_buf_append(md, quoted ? "> " : "*") ||
			    append_mem(md, p, (size_t)len) ||
			    fyai_buf_append(md, quoted ? "\n" : "*\n"))
				return -1;
		} else if (fyai_buf_append(md, quoted ? ">\n" : "\n")) {
			return -1;
		}
		p = nl ? nl + 1 : NULL;
	} while (p && *p);
	return fyai_buf_append(md, "\n");
}

static int stream_write_reasoning_md(struct stream_response *stream)
{
	struct fyai_ctx *ctx = stream_response_ctx(stream);
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_buf md = {0};
	struct fyai_buf out = {0};
	size_t rows;
	int rc;

	rc = stream_reasoning_markdown(stream, &md);
	if (!rc)
		rc = markdown_render(cfg, md.data, md.len, &out,
				     ansi_color_on(cfg->color, STDERR_FILENO),
				     cfg->theme_variant);
	free(md.data);
	if (rc) {
		free(out.data);
		return -1;
	}
	if (stream->reasoning_active_rows) {
		(void)fyai_sink_printf(ctx->out->sink, FYAI_SINK_STATUS,
				       FYAI_ANSI_CURSOR_UP_FMT,
				       stream->reasoning_active_rows);
		(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_STATUS,
				      FYAI_ANSI_ERASE_DOWN,
				      sizeof(FYAI_ANSI_ERASE_DOWN) - 1);
	}
	rows = count_newlines(out.data, out.len);
	(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_STATUS, out.data, out.len);
	stream->reasoning_active_rows = rows;
	free(out.data);
	return 0;
}

/*
 * Stream reasoning-summary text live. Reasoning is meta, not the answer, so it
 * goes to stderr, keeping stdout the clean deliverable. Encrypted reasoning
 * blobs are never text and never reach here. No-op when there is no summary
 * text to show.
 */
static void stream_write_reasoning(struct stream_response *stream,
				   const char *text)
{
	struct fyai_ctx *ctx = stream_response_ctx(stream);
	struct fyai_cfg *cfg = ctx->cfg;
	char mark[FYAI_GLYPH_MAX];
	const char *prefix;
	bool color;

	if (!cfg->thinking)
		return;

	color = ansi_color_on(cfg->color, STDERR_FILENO);
	if (!*text)
		return;
	if (fyai_output_reasoning_append(ctx, text))
		stream->parse.failed = true;
	/* Record delegated reasoning, but do not write it to the terminal. */
	if (fyai_agent_delegated(ctx)) {
		stream->printed_reasoning = true;
		return;
	}
	if (fyai_output_renders_live(ctx)) {
		stream->printed_reasoning = true;
		return;
	}
	if (!stream->printed_reasoning) {
		if (cfg->markdown && markdown_available(cfg) &&
		    terminal_is_tty(STDERR_FILENO)) {
			stream->printed_reasoning = true;
		} else {
			prefix = color ? markdown_role_on(cfg, "reasoning",
							  FYAI_ANSI_DIM) : "";
			(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_STATUS,
					      prefix, strlen(prefix));
			/* A palette theme marks reasoning with its gutter
			 * glyph, not a label. */
			if (markdown_reasoning_quoted(cfg)) {
				markdown_gutter_mark("",
					markdown_glyph(cfg, "gutter.reasoning",
						       ":"),
					"", markdown_gutter_cols(cfg),
					mark, sizeof(mark));
				prefix = mark;
			} else {
				prefix = color ? "reasoning \xe2\x96\xb8 " :
						 "reasoning > ";
			}
			(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_STATUS,
					      prefix, strlen(prefix));
			stream->printed_reasoning = true;
		}
	}
	if (cfg->markdown && markdown_available(cfg) &&
	    terminal_is_tty(STDERR_FILENO)) {
		if (fyai_buf_append(&stream->reasoning_text, text) ||
		    stream_write_reasoning_md(stream))
			stream->parse.failed = true;
	} else {
		(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_STATUS, text,
				      strlen(text));
	}
}

/* Close the reasoning section: reset any colour, then the separator. */
static void stream_reasoning_trailer(struct stream_response *stream, bool color)
{
	struct fyai_ctx *ctx = stream_response_ctx(stream);
	const char *sep = ctx->cfg->section_separator;

	if (color)
		(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_STATUS,
				      FYAI_ANSI_RESET,
				      sizeof(FYAI_ANSI_RESET) - 1);
	if (*sep)
		(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_STATUS, sep,
				      strlen(sep));
	(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_STATUS, "\n\n", 2);
}

static void stream_finish_reasoning(struct stream_response *stream)
{
	struct fyai_ctx *ctx = stream_response_ctx(stream);
	struct fyai_cfg *cfg = ctx->cfg;
	bool color;

	color = ansi_color_on(cfg->color, STDERR_FILENO);
	if (fyai_output_reasoning_finish(ctx))
		stream->parse.failed = true;
	/* Nothing was printed, so there is no trailer to close. */
	if (fyai_agent_delegated(ctx)) {
		stream->reasoning_active_rows = 0;
		stream->printed_reasoning = false;
		return;
	}
	if (fyai_output_renders_live(ctx)) {
		stream->reasoning_active_rows = 0;
		stream->printed_reasoning = false;
		return;
	}
	if (stream->reasoning_active_rows) {
		stream_reasoning_trailer(stream, false);
		stream->reasoning_active_rows = 0;
		stream->printed_reasoning = false;
		return;
	}
	if (stream->printed_reasoning) {
		stream_reasoning_trailer(stream, color);
		stream->printed_reasoning = false;
	}
}

/* Retire the spinner after the output document receives the content. */
static void stream_finish_content(struct stream_response *stream)
{
	stream_finish_reasoning(stream);
	if (!stream->printed_content)
		return;
	stream_spinner_clear(stream_response_ctx(stream), &stream->spinner);
	stream->printed_content = false;
}

int fyai_stream_tool_slot(struct fyai_stream_parse *p, size_t index)
{
	fy_generic tool_call;

	while (fy_len(p->tool_calls) <= index) {
		tool_call = fy_mapping(
			"function", fy_mapping(
				"name_chunks", fy_seq_empty,
				"argument_chunks", fy_seq_empty));
		p->tool_calls = fy_append(p->gb, p->tool_calls, tool_call);
		if (fy_is_invalid(p->tool_calls))
			return -1;
	}

	return 0;
}

int fyai_stream_content(struct fyai_stream_parse *p, const char *text)
{
	struct stream_response *stream = parse_stream(p);
	struct fyai_ctx *ctx = stream_response_ctx(stream);
	bool blank;

	/*
	 * Some models send blank content between the chunks of their
	 * reasoning. The answer keeps it, but it does not end the reasoning:
	 * a reasoning section that opened again would stand apart from the
	 * first, with a row without its gutter between them.
	 */
	blank = !text[strspn(text, " \t\r\n")];
	p->content_chunks = fy_append(p->gb, p->content_chunks, text);
	if (fy_is_invalid(p->content_chunks))
		return -1;
	if (blank && (stream->printed_reasoning ||
		      fyai_output_reasoning_open(ctx)))
		return 0;
	stream_finish_reasoning(stream);
	stream_write_content(stream, text);
	return 0;
}

void fyai_stream_reasoning(struct fyai_stream_parse *p, const char *text)
{
	stream_write_reasoning(parse_stream(p), text);
}

void fyai_stream_done(struct fyai_stream_parse *p)
{
	p->done = true;
	stream_finish_content(parse_stream(p));
}

int fyai_stream_hosted(struct fyai_stream_parse *p, const char *name,
		       fy_generic args, bool ok, const char *cause)
{
	stream_finish_reasoning(parse_stream(p));
	return fyai_present_hosted_call(fyai_stream_parse_ctx(p), name, args, ok, cause);
}

int fyai_stream_tool_emit(struct fyai_stream_parse *p, size_t index,
			  fy_generic tool_call)
{
	struct stream_response *stream = parse_stream(p);
	struct fy_generic_builder *gb;
	struct fyai_sink_band *pending;
	fy_generic emitted;
	fy_generic slot;
	const char *key;

	if (!stream->callbacks.tool) {
		fyai_sink_band_discard(fyai_tool_intake_take(stream->intake, index));
		return 0;
	}
	key = fy_get(tool_call, "call_id", "");
	fy_foreach(emitted, stream->emitted_tools)
		if (*key && fy_equal(emitted, key))
			return 0;
	if (index < fy_len(stream->parse.tool_calls)) {
		slot = fy_get(stream->parse.tool_calls, index);
		if (fy_get(slot, "_emitted", false))
			return 0;
		slot = fy_assoc(stream->gb, slot, "_emitted", true);
		stream->parse.tool_calls = fy_replace(stream->gb, stream->parse.tool_calls,
						index, slot);
		if (fy_is_invalid(stream->parse.tool_calls))
			return -1;
	}
	gb = stream->gb;
	tool_call = fy_gb_internalize(gb, tool_call);
	if (fy_is_invalid(tool_call))
		return -1;
	if (*key)
		stream->emitted_tools = fy_append(gb, stream->emitted_tools,
						  key);
	if (fy_is_invalid(stream->emitted_tools))
		return -1;
	pending = fyai_tool_intake_take(stream->intake, index);
	stream->callbacks.tool(stream, tool_call, &pending,
			       stream->callbacks.userdata);
	fyai_sink_band_discard(pending);
	return 0;
}

void fyai_stream_tool_partial(struct fyai_stream_parse *p, size_t index,
			      const char *name, const char *text, size_t len)
{
	struct stream_response *stream = parse_stream(p);

	if (!len && (!name || !*name))
		return;
	/* Reasoning has ended once the model begins streaming a tool call. */
	stream_finish_reasoning(stream);
	if (!stream->intake)
		stream->intake = fyai_tool_intake_create(stream_response_ctx(stream));
	fyai_tool_intake_grow(stream->intake, index, name, text, len);
}

/*
 * Report a provider failure event. The reason sits in one of a few places
 * depending on the grammar and the kind of failure:
 *
 *	{ type: error, message }                          - a stream error
 *	{ type: error, error: { message } }               - the Messages form
 *	{ response: { error: { message } } }              - response.failed
 *	{ response: { incomplete_details: { reason } } }  - response.incomplete
 *
 * None of them is guaranteed, so fall back to naming the event: even that
 * beats the bare "request failed" the engine reports when the result carries
 * nothing.
 */
static void stream_report_failure(struct stream_response *stream,
				  fy_generic type, fy_generic event)
{
	struct fyai_ctx *ctx = stream_response_ctx(stream);
	struct fyai_provider_error perr;
	fy_generic err, msg, resp;
	const char *what;
	char *text;
	char textbuf[512];
	bool have_err;

	msg = fy_get(event, "message", fy_invalid);
	err = fy_get(event, "error", fy_invalid);
	if (fy_is_invalid(msg))
		msg = fy_get(err, "message", fy_invalid);
	if (fy_is_invalid(msg)) {
		resp = fy_get(event, "response", fy_invalid);
		err = fy_get(resp, "error", fy_invalid);
		msg = fy_get(err, "message", fy_invalid);
		if (fy_is_invalid(msg))
			msg = fy_get(fy_get(resp, "incomplete_details",
					    fy_invalid), "reason", fy_invalid);
	}

	what = fy_castp(&type, "error");
	if (fy_is_valid(msg) && !fy_is_null(msg))
		text = fy_sprintfa("%s: %s", what, fy_castp(&msg, ""));
	else
		text = fy_sprintfa("provider sent %s and no reason", what);
	have_err = fyai_provider_error_decode(ctx->transient->gb, err, 0,
					      &perr);
	if (!have_err && fy_is_mapping(event))
		have_err = fyai_provider_error_decode(ctx->transient->gb,
						      event, 0, &perr);
	if (have_err &&
	    ctx->cfg->access_policy == FYAI_ACCESS_OPENCODE_GO &&
	    (perr.message || perr.type || perr.code)) {
		fyai_provider_error_describe(&perr, ctx->cfg->access_policy,
					     textbuf, sizeof(textbuf));
		text = textbuf;
	}
	/* Keep the cause until all retry attempts fail. */
	if (have_err ? perr.retryable :
	    (fyai_provider_error_transient(err) ||
	     fyai_provider_error_transient(event))) {
		free(stream->retry_cause);
		stream->retry_cause = strdup(text);
		stream->retry_hint = true;
		return;
	}
	if (fy_equal(fy_get(err, "code", ""), "subscription_sharing_usage_limit_exceeded"))
		fyai_error(ctx, "%s; review app limits at https://chatgpt.com/settings/usage", text);
	else
		fyai_error(ctx, "%s", text);
}

void fyai_stream_fail(struct fyai_stream_parse *p, fy_generic type,
		      fy_generic event)
{
	stream_report_failure(parse_stream(p), type, event);
	p->failed = true;
}

static int stream_handle_data(struct stream_response *stream,
			      const char *data)
{
	struct fyai_ctx *ctx = stream_response_ctx(stream);
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic chunk;

	while (*data == ' ')
		data++;

	if (!strcmp(data, "[DONE]")) {
		stream->parse.done = true;
		stream_finish_content(stream);
		return 0;
	}

	chunk = parse_response(stream->gb, data);
	if (fy_is_invalid(chunk)) {
		parse_diag_report(ctx, chunk, "malformed JSON",
				  "could not read a stream event");
		return -1;
	}

	if (cfg->debug > 1)
		emit_generic_to_sink(stream_response_ctx(stream), "stream", chunk, true);

	if (cfg->stream_logging) {
		(void)fyai_log_generic(ctx, "stream",
				fy_mapping(stream->gb,
					"kind", "event",
					"api", stream->parse.grammar->name,
					"data", chunk));
	}

	return fyai_grammar_stream_event(&stream->parse, chunk);
}

static int stream_handle_line(struct stream_response *stream,
			      const char *line, size_t len)
{
	char *data;
	int ret;

	if (len && line[len - 1] == '\r')
		len--;

	if (len > 5 && !memcmp(line, "data:", 5)) {
		data = malloc(len - 5 + 1);
		if (!data)
			return -1;
		memcpy(data, line + 5, len - 5);
		data[len - 5] = '\0';
		ret = stream_handle_data(stream, data);
		free(data);
		return ret;
	}

	return 0;
}

static size_t write_stream_response(void *ptr, size_t size, size_t nmemb,
				    void *userdata)
{
	struct stream_response *stream = userdata;
	const char *data = ptr;
	size_t bytes = size * nmemb;
	size_t pos = 0;
	const char *newline;
	size_t len;

	if (stream->state == FYAISS_SUBMITTED)
		stream_state_transition(stream, FYAISS_STREAMING);
	if (stream->state == FYAISS_FAILED)
		return 0;
	if (!bytes)
		return 0;

	stream->received_bytes += bytes;

	if (append_mem(&stream->raw, data, bytes))
		return 0;

	while (pos < bytes) {
		newline = memchr(data + pos, '\n', bytes - pos);
		if (!newline) {
			if (append_mem(&stream->line, data + pos, bytes - pos))
				return 0;
			return bytes;
		}

		len = newline - (data + pos);
		if (append_mem(&stream->line, data + pos, len))
			return 0;
		if (stream_handle_line(stream, stream->line.data,
				       stream->line.len)) {
			stream->parse.failed = true;
			return 0;
		}
		stream->line.len = 0;
		if (stream->line.data)
			stream->line.data[0] = '\0';
		pos += len + 1;
	}

	return bytes;
}

/*
 * Hand the collected token extents to the engine for the turn-metadata
 * attach. Fail-soft by design: an offset that drifts from the final text
 * drops the extents - the call, canonical content and usage are never
 * affected. Extents that logprobs do not delimit are the content chunks,
 * whose offsets are consistent with the join by construction.
 */
static void stream_store_token_extents(struct stream_response *stream,
				       fy_generic response)
{
	struct fyai_ctx *ctx = stream_response_ctx(stream);
	struct fy_generic_builder *gb = stream->gb;
	fy_generic extents;
	fy_generic text;

	if (!ctx->cfg->token_extents)
		return;

	if (stream->parse.extents_lp) {
		extents = stream->parse.token_extents;
		text = fy_get(response, "text");
		if (stream->parse.extents_pos != strlen(fy_castp(&text, "")))
			extents = fy_invalid;
	} else {
		extents = fyai_chunk_extents(gb, stream->parse.content_chunks);
	}

	if (fy_is_invalid(extents) || !fy_len(extents))
		return;

	ctx->turn->last_token_extents = fy_gb_internalize(ctx->transient->gb, extents);
}

/* Read jitter from the operating system entropy source. */
static uint64_t stream_jitter_next(void)
{
	uint64_t value;

	fyai_random(&value, sizeof(value));
	return value;
}

/* Apply exponential backoff, jitter, and the configured delay limit. */
fyai_event_ms_t fyai_retry_delay_ms(struct fyai_cfg *cfg, int attempt,
				    long retry_after_s)
{
	fyai_event_ms_t base, cap;
	int shift;

	cap = cfg->retry_max_delay_ms > 0 ? cfg->retry_max_delay_ms : 0;
	if (retry_after_s > 0) {
		base = (fyai_event_ms_t)retry_after_s * 1000;
		return cap && base > cap ? cap : base;
	}
	base = cfg->retry_initial_delay_ms > 0 ?
		cfg->retry_initial_delay_ms : 0;
	/* Bound the shift: an attempt count cannot overflow the delay. */
	shift = attempt > 0 ? attempt - 1 : 0;
	if (shift > 20)
		shift = 20;
	base <<= shift;
	if (cap && base > cap)
		base = cap;
	if (base <= 1)
		return base;
	return base / 2 + (fyai_event_ms_t)(stream_jitter_next() %
					    (uint64_t)(base / 2 + 1));
}

static const char *xfer_error_text(struct fyai_ctx *ctx, CURLcode res);

/* Present a retry in the shared work band or as plain status output. */
static void stream_retry_report(struct fyai_ctx *ctx, long status,
				CURLcode res, const char *cause, int attempt,
				int max_attempts, fyai_event_ms_t delay_ms,
				bool *bandp)
{
	struct fyai_sink_band *band;
	const char *reason;
	char *body;

	if (!fy_str_empty(cause))
		reason = cause;
	else if (status)
		reason = fy_sprintfa("HTTP %ld", status);
	else
		reason = xfer_error_text(ctx, res);

	/* Route delegated waits to the parent work band. */
	if (fyai_agent_delegated(ctx)) {
		body = fy_sprintfa("retrying in %.1f s (attempt %d of %d): "
				   "%s\n", (double)delay_ms / 1000.0,
				   attempt + 1, max_attempts, reason);
		fyai_tool_progress_emit(ctx, body, strlen(body));
		fyai_agents_activity(ctx, "retrying");
		return;
	}
	if (!bandp || !fyai_sink_bands_available(ctx->out->sink)) {
		/* Keep the reason last: a provider message can be long. */
		fyai_report(ctx, "retrying in %.1f s (attempt %d of %d): %s\n",
			    (double)delay_ms / 1000.0, attempt + 1,
			    max_attempts, reason);
		return;
	}
	/*
	 * Never take a band another producer is drawing in. A model request
	 * runs with no tool band open, so this is a guard, not the usual path.
	 */
	if (!*bandp && fyai_sink_band_shared(ctx->out->sink))
		return;
	if (!*bandp) {
		if (!fyai_sink_band_open(ctx->out->sink, true, "**provider**", NULL))
			return;
		*bandp = true;
	}
	band = fyai_sink_band_shared(ctx->out->sink);
	if (!band)
		return;
	body = fy_sprintfa("%s\n\nretrying in %.1f s (attempt %d of %d)\n",
			   reason, (double)delay_ms / 1000.0, attempt + 1,
			   max_attempts);
	fyai_sink_band_paint(band, NULL, NULL, body, strlen(body), NULL);
}

/* Drop the wait of a request that is destroyed while it backs off. */
static void retry_release(struct fyai_retry *retry)
{
	if (retry->phase == FYAI_RETRY_BACKOFF)
		fyai_event_source_remove(retry->timer);
	retry->timer = NULL;
	retry->phase = FYAI_RETRY_IDLE;
}

/* Settle the retry band with the final request outcome. */
static void stream_retry_band_close(struct fyai_ctx *ctx, bool *bandp, bool ok,
				    const char *cause)
{
	if (!bandp || !*bandp)
		return;
	*bandp = false;
	fyai_sink_band_close(ctx->out->sink, ok, cause, NULL);
}

/* The text of a transfer error: the transport's own, else curl's. */
static const char *xfer_error_text(struct fyai_ctx *ctx, CURLcode res)
{
	const char *text = fyai_xfer_last_error(ctx);

	return *text ? text : curl_easy_strerror(res);
}

/* Return the Retry-After delay in seconds. */
static long stream_retry_after(struct fyai_ctx *ctx)
{
	return fyai_xfer_last_retry_after(ctx);
}

static void stream_retry_band_close(struct fyai_ctx *ctx, bool *bandp, bool ok,
				    const char *cause);

static void stream_request_notify(struct stream_response *stream)
{
	fyai_stream_complete_fn complete;
	void *userdata;

	/*
	 * Every terminal path arrives here, so the band the retries opened is
	 * settled once, with the outcome the turn actually reached.
	 */
	stream_retry_band_close(stream_response_ctx(stream), &stream->retry.band,
				stream->state == FYAISS_COMPLETED, NULL);
	complete = stream->callbacks.complete;
	userdata = stream->callbacks.userdata;
	if (complete)
		complete(stream, userdata);
}

static void stream_request_complete(struct fyai_xfer *transfer, void *userdata);
static int stream_request_resubmit(struct stream_response *stream)
{
	struct fyai_ctx *ctx;
	struct fyai_stream_callbacks callbacks;
	struct fyai_retry retry;
	int rc;

	ctx = stream_response_ctx(stream);
	callbacks = stream->callbacks;
	retry = stream->retry;
	if (stream->state != FYAISS_RETRYING)
		return -1;
	stream_response_cleanup(stream);
	memset(stream, 0, sizeof(*stream));
	stream->callbacks = callbacks;
	stream->retry = retry;
	stream->retry.phase = FYAI_RETRY_IDLE;
	rc = stream_response_init(stream, ctx);
	if (rc)
		return -1;
	stream->state = FYAISS_RETRYING;
	stream_state_transition(stream, FYAISS_SUBMITTED);
	if (stream->state != FYAISS_SUBMITTED)
		return -1;
	stream->transfer = fyai_xfer_submit(ctx, write_stream_response, stream,
					    stream_request_complete, stream);
	return stream->transfer ? 0 : -1;
}

/* Arm the timer that resubmits the request. */
static enum fyai_event_action stream_retry_fire(const struct fyai_event *ev);

static int stream_retry_arm(struct stream_response *stream, long status,
			    CURLcode res, bool retryable)
{
	struct fyai_ctx *ctx = stream_response_ctx(stream);
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_event_loop *el;
	fyai_event_ms_t delay;
	int rc;

	if (stream->cancel_requested)
		return 0;
	if (stream->retry.attempt >= cfg->retry_max_attempts)
		return 0;
	if (!retryable)
		return 0;
	/* Do not repeat content that the user has already seen. */
	if (stream->printed_content || stream->printed_reasoning)
		return 0;
	el = fyai_ctx_loop(ctx);
	assert(el);
	delay = fyai_retry_delay_ms(cfg, stream->retry.attempt,
				   status ? stream_retry_after(ctx) : 0);
	stream_state_transition(stream, FYAISS_RETRYING);
	if (stream->state != FYAISS_RETRYING)
		return -1;
	rc = fyai_event_add_timer(el, delay, 0, stream_retry_fire, stream,
				  &stream->retry.timer);
	fyai_error_check(ctx, !rc, err_out,
			 "could not arm the provider retry timer");
	stream->retry.phase = FYAI_RETRY_BACKOFF;
	stream_retry_report(ctx, status, res, stream->retry_cause,
			    stream->retry.attempt, cfg->retry_max_attempts, delay,
			    &stream->retry.band);
	return 1;

err_out:
	stream->retry.timer = NULL;
	return -1;
}

static enum fyai_event_action stream_retry_fire(const struct fyai_event *ev)
{
	struct stream_response *stream = ev->userdata;
	struct fyai_ctx *ctx;
	int rc;

	ctx = stream_response_ctx(stream);
	fyai_event_source_remove(stream->retry.timer);
	stream->retry.timer = NULL;
	stream->retry.phase = FYAI_RETRY_IDLE;
	if (stream->cancel_requested) {
		/* CANCELLING is the only state a cancel may settle from. */
		stream_state_transition(stream, FYAISS_CANCELLING);
		stream_state_transition(stream, FYAISS_CANCELLED);
		stream->result = fyai_with_diag(ctx->transient->gb,
						fy_invalid, "interrupted");
		stream_request_notify(stream);
		return FYAIEA_CONTINUE;
	}
	rc = stream_request_resubmit(stream);
	fyai_error_check(ctx, !rc, err_out,
			 "could not resubmit the provider request");
	return FYAIEA_CONTINUE;

err_out:
	stream_state_transition(stream, FYAISS_FAILED);
	stream->result = fy_invalid;
	stream_request_notify(stream);
	return FYAIEA_CONTINUE;
}

static void stream_request_complete(struct fyai_xfer *transfer, void *userdata)
{
	struct fyai_provider_error perr;
	struct stream_response *stream;
	struct fyai_ctx *ctx;
	CURLcode res;
	fy_generic ret;
	fy_generic tool_calls;
	fy_generic tool_call;
	char text[512];
	long status;
	bool parsed;
	bool retryable;
	int rc;
	int retry_rc;
	size_t tool_index;

	stream = userdata;
	ctx = stream_response_ctx(stream);
	status = 0;
	ret = fy_invalid;
	res = fyai_xfer_result(transfer);
	fyai_xfer_destroy(transfer);
	stream->transfer = NULL;

	if (stream->cancel_requested || res == CURLE_ABORTED_BY_CALLBACK) {
		ret = fyai_with_diag(ctx->transient->gb, fy_invalid, "interrupted");
		stream_state_transition(stream, FYAISS_CANCELLED);
		goto done;
	}

	status = fyai_xfer_last_status(ctx);
	/* Use the stream error before the curl callback error. */
	if (stream->parse.failed && (!status || (status >= 200 && status < 300))) {
		stream->retry.attempt++;
		retry_rc = stream_retry_arm(stream, 0, CURLE_OK,
					    stream->retry_hint);
		if (retry_rc > 0)
			return;
		if (retry_rc < 0) {
			stream_state_transition(stream, FYAISS_FAILED);
			goto done;
		}
		if (stream->retry_hint && stream->retry_cause)
			fyai_error(ctx, "%s", stream->retry_cause);
		stream_state_transition(stream, FYAISS_FAILED);
		goto done;
	}
	if (res != CURLE_OK) {
		stream->retry.attempt++;
		retry_rc = stream_retry_arm(stream, 0, res,
					    fyai_http_transient(res, 0));
		if (retry_rc > 0)
			return;
		if (retry_rc < 0) {
			stream_state_transition(stream, FYAISS_FAILED);
			goto done;
		}
		fyai_error(ctx, "request failed: %s", xfer_error_text(ctx, res));
		stream_state_transition(stream, FYAISS_FAILED);
		goto done;
	}

	if (status < 200 || status >= 300) {
		parsed = fyai_provider_error_parse(stream->gb, status,
					stream->raw.data,
					fyai_buf_pending(&stream->raw),
					&perr);
		retryable = parsed ? perr.retryable :
				    fyai_http_transient(res, status);
		if (parsed && retryable &&
		    (perr.message || perr.type || perr.code)) {
			fyai_provider_error_describe(&perr,
						     ctx->cfg->access_policy,
						     text, sizeof(text));
			free(stream->retry_cause);
			stream->retry_cause = strdup(text);
		}
		stream->retry.attempt++;
		retry_rc = stream_retry_arm(stream, status, res, retryable);
		if (retry_rc > 0)
			return;
		if (retry_rc < 0) {
			stream_state_transition(stream, FYAISS_FAILED);
			goto done;
		}
		if (fyai_grammar_chain_miss(ctx, status, stream->raw.data)) {
			ctx->turn->response_chain = FYAI_CHAIN_MISSED;
			stream_state_transition(stream, FYAISS_FAILED);
			goto done;
		}
		if (parsed && (perr.message || perr.type || perr.code)) {
			fyai_provider_error_describe(&perr,
						     ctx->cfg->access_policy,
						     text, sizeof(text));
			fyai_error(ctx, "%s", text);
		} else {
			fyai_error(ctx, "request returned HTTP %ld%s%s", status,
				   stream->raw.data ? "\n" : "",
				   stream->raw.data ? stream->raw.data : "");
		}
		stream_state_transition(stream, FYAISS_FAILED);
		goto done;
	}

	if (stream->parse.failed) {
		stream_state_transition(stream, FYAISS_FAILED);
		goto done;
	}
	if (!stream->parse.done) {
		fyai_error(ctx, "the response stream ended before it completed "
			   "(after %zu bytes)", stream->received_bytes);
		stream_state_transition(stream, FYAISS_FAILED);
		goto done;
	}

	ret = fyai_grammar_stream_finish(&stream->parse);
	if (fy_is_invalid(ret))
		fyai_error(ctx, "could not build the streamed response");
	else
		ret = fyai_response_canonical(ctx, ret);

	if (fy_is_valid(ret))
		stream_store_token_extents(stream, ret);
	if (fy_is_valid(ret) && stream->callbacks.tool) {
		tool_calls = fyai_response_tool_calls(ctx, ret);
		tool_index = 0;
		fy_foreach(tool_call, tool_calls) {
			rc = fyai_stream_tool_emit(&stream->parse, tool_index++, tool_call);
			if (rc) {
				ret = fy_invalid;
				break;
			}
		}
	}
	if (fy_is_valid(ret))
		stream_state_transition(stream, FYAISS_COMPLETED);
	else
		stream_state_transition(stream, FYAISS_FAILED);

done:
	if (fy_is_valid(ret))
		ret = fy_gb_internalize(ctx->transient->gb, ret);
	stream->result = ret;
	stream_request_notify(stream);
}

fyai_stream_request *
fyai_stream_request_submit(struct fyai_ctx *ctx,
			   const struct fyai_stream_callbacks *callbacks)
{
	struct stream_response *stream;
	int rc;

	stream = calloc(1, sizeof(*stream));
	fyai_error_check(ctx, stream, err_out, "out of memory");
	if (callbacks)
		stream->callbacks = *callbacks;
	rc = stream_response_init(stream, ctx);
	fyai_error_check(ctx, !rc, err_free,
			 "could not initialize response stream");

	stream_state_transition(stream, FYAISS_SUBMITTED);
	fyai_error_check(ctx, stream->state == FYAISS_SUBMITTED, err_cleanup,
			 "could not submit response stream");
	stream->transfer = fyai_xfer_submit(ctx, write_stream_response, stream,
					    stream_request_complete, stream);
	fyai_error_check(ctx, stream->transfer, err_cleanup,
			 "could not submit response stream");
	return stream;

err_cleanup:
	stream_response_cleanup(stream);
err_free:
	free(stream);
err_out:
	return NULL;
}

void fyai_stream_request_cancel(fyai_stream_request *request)
{
	if (!request || stream_state_terminal(request->state))
		return;
	request->cancel_requested = true;
	if (request->transfer) {
		stream_state_transition(request, FYAISS_CANCELLING);
		fyai_xfer_cancel(request->transfer);
	} else if (request->retry.phase == FYAI_RETRY_BACKOFF) {
		/*
		 * A request that waits out a backoff has no transfer to stop.
		 * Retire the timer and settle here: nothing else will run.
		 */
		fyai_event_source_remove(request->retry.timer);
		request->retry.timer = NULL;
		request->retry.phase = FYAI_RETRY_IDLE;
		stream_state_transition(request, FYAISS_CANCELLING);
		stream_state_transition(request, FYAISS_CANCELLED);
		request->result = fyai_with_diag(stream_response_ctx(request)->transient->gb,
						 fy_invalid, "interrupted");
		stream_request_notify(request);
	}
}

enum fyai_stream_state
fyai_stream_request_state(const fyai_stream_request *request)
{
	return request ? request->state : FYAISS_FAILED;
}

bool fyai_stream_request_done(const fyai_stream_request *request)
{
	return request && stream_state_terminal(request->state);
}

fy_generic fyai_stream_request_collect(const fyai_stream_request *request)
{
	return fyai_stream_request_done(request) ?
		request->result : fy_invalid;
}

void fyai_stream_request_destroy(fyai_stream_request *request)
{
	if (!request)
		return;
	retry_release(&request->retry);
	if (request->transfer)
		fyai_xfer_destroy(request->transfer);
	stream_response_cleanup(request);
	free(request);
}

struct fyai_buffered_request {
	struct fyai_ctx *ctx;
	struct fyai_xfer *transfer;
	struct fyai_retry retry;
	fyai_buffered_complete_fn complete;
	void *userdata;
	struct fyai_buf response;
	fy_generic result;
	bool done;
	bool cancel_requested;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *fyai_buffered_request_ctx(const struct fyai_buffered_request *o)
{
	return o->ctx;
}

static void buffered_request_complete(struct fyai_xfer *transfer, void *userdata);

static int
buffered_request_start(struct fyai_buffered_request *request)
{
	struct fyai_ctx *ctx;

	ctx = fyai_buffered_request_ctx(request);
	request->transfer = fyai_xfer_submit(ctx, fynet_write_response,
					     &request->response,
					     buffered_request_complete,
					     request);
	return request->transfer ? 0 : -1;
}

static enum fyai_event_action buffered_retry_fire(const struct fyai_event *ev);
static void buffered_request_notify(struct fyai_buffered_request *request);

/* Arm a retry for a request that has not presented its buffered response. */
static int buffered_retry_arm(struct fyai_buffered_request *request,
			      long status, CURLcode res, bool retryable)
{
	struct fyai_ctx *ctx = fyai_buffered_request_ctx(request);
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_event_loop *el;
	fyai_event_ms_t delay;
	int rc;

	if (request->cancel_requested)
		return 0;
	if (request->retry.attempt >= cfg->retry_max_attempts)
		return 0;
	if (!retryable)
		return 0;
	el = fyai_ctx_loop(ctx);
	assert(el);
	delay = fyai_retry_delay_ms(cfg, request->retry.attempt,
				   status ? stream_retry_after(ctx) : 0);
	rc = fyai_event_add_timer(el, delay, 0, buffered_retry_fire, request,
				  &request->retry.timer);
	fyai_error_check(ctx, !rc, err_out,
			 "could not arm the provider retry timer");
	request->retry.phase = FYAI_RETRY_BACKOFF;
	free(request->response.data);
	memset(&request->response, 0, sizeof(request->response));
	stream_retry_report(ctx, status, res, NULL, request->retry.attempt,
			    cfg->retry_max_attempts, delay,
			    &request->retry.band);
	return 1;

err_out:
	request->retry.timer = NULL;
	return -1;
}

static enum fyai_event_action buffered_retry_fire(const struct fyai_event *ev)
{
	struct fyai_buffered_request *request = ev->userdata;

	fyai_event_source_remove(request->retry.timer);
	request->retry.timer = NULL;
	request->retry.phase = FYAI_RETRY_IDLE;
	if (!request->cancel_requested && !buffered_request_start(request))
		return FYAIEA_CONTINUE;
	if (request->cancel_requested)
		request->result = fyai_with_diag(fyai_buffered_request_ctx(request)->transient->gb,
						 fy_invalid, "interrupted");
	request->done = true;
	buffered_request_notify(request);
	return FYAIEA_CONTINUE;
}

static void buffered_request_notify(struct fyai_buffered_request *request)
{
	fyai_buffered_complete_fn complete;
	void *userdata;

	stream_retry_band_close(fyai_buffered_request_ctx(request), &request->retry.band,
				fy_is_valid(request->result), NULL);
	complete = request->complete;
	userdata = request->userdata;
	if (complete)
		complete(request, userdata);
}

static void buffered_request_complete(struct fyai_xfer *transfer, void *userdata)
{
	struct fyai_provider_error perr;
	struct fyai_buffered_request *request;
	struct fyai_ctx *ctx;
	fy_generic response_doc;
	CURLcode res;
	char text[512];
	long status;
	bool parsed;
	bool retryable;
	int retry_rc;

	request = userdata;
	ctx = fyai_buffered_request_ctx(request);
	status = 0;
	request->result = fy_invalid;
	res = fyai_xfer_result(transfer);
	fyai_xfer_destroy(transfer);
	request->transfer = NULL;

	if (res == CURLE_ABORTED_BY_CALLBACK) {
		request->result = fyai_with_diag(ctx->transient->gb,
						 fy_invalid,
						 "interrupted");
		goto done;
	}
	if (res != CURLE_OK) {
		request->retry.attempt++;
		retry_rc = buffered_retry_arm(request, 0, res,
					      fyai_http_transient(res, 0));
		if (retry_rc > 0)
			return;
		if (retry_rc < 0)
			goto done;
		fyai_error(ctx, "request failed: %s", xfer_error_text(ctx, res));
		goto done;
	}

	status = fyai_xfer_last_status(ctx);
	if (status < 200 || status >= 300) {
		parsed = fyai_provider_error_parse(ctx->transient->gb, status,
					request->response.data,
					fyai_buf_pending(&request->response),
					&perr);
		retryable = parsed ? perr.retryable :
				    fyai_http_transient(res, status);
		request->retry.attempt++;
		retry_rc = buffered_retry_arm(request, status, res,
					      retryable);
		if (retry_rc > 0)
			return;
		if (retry_rc < 0)
			goto done;
		if (fyai_grammar_chain_miss(ctx, status,
					    request->response.data)) {
			ctx->turn->response_chain = FYAI_CHAIN_MISSED;
			goto done;
		}
		if (parsed && (perr.message || perr.type || perr.code)) {
			fyai_provider_error_describe(&perr,
						     ctx->cfg->access_policy,
						     text, sizeof(text));
			fyai_error(ctx, "%s", text);
		} else {
			fyai_error(ctx, "request returned HTTP %ld%s%s", status,
				   request->response.data ? "\n" : "",
				   request->response.data ?
					request->response.data : "");
		}
		goto done;
	}

	if (!request->response.data)
		goto done;

	response_doc = parse_response(ctx->transient->gb,
				      request->response.data);
	if (fy_is_invalid(response_doc)) {
		parse_diag_report(ctx, response_doc, "malformed JSON",
				  "could not read the provider response");
		goto done;
	}
	request->result = response_doc;
done:
	request->done = true;
	buffered_request_notify(request);
}

struct fyai_buffered_request *
fyai_buffered_request_submit(struct fyai_ctx *ctx,
			     fyai_buffered_complete_fn complete,
			     void *userdata)
{
	struct fyai_buffered_request *request;
	int rc;

	request = calloc(1, sizeof(*request));
	fyai_error_check(ctx, request, err_out, "out of memory");
	request->ctx = ctx;
	request->complete = complete;
	request->userdata = userdata;
	request->result = fy_invalid;
	rc = buffered_request_start(request);
	fyai_error_check(ctx, !rc, err_free,
			 "could not submit buffered request");
	return request;

err_free:
	free(request);
err_out:
	return NULL;
}

void fyai_buffered_request_cancel(struct fyai_buffered_request *request)
{
	if (!request || request->done)
		return;
	request->cancel_requested = true;
	if (request->transfer)
		fyai_xfer_cancel(request->transfer);
	else if (request->retry.phase == FYAI_RETRY_BACKOFF) {
		/* Waiting out a backoff: retire the timer and settle here. */
		fyai_event_source_remove(request->retry.timer);
		request->retry.timer = NULL;
		request->retry.phase = FYAI_RETRY_IDLE;
		request->result = fyai_with_diag(fyai_buffered_request_ctx(request)->transient->gb,
						 fy_invalid, "interrupted");
		request->done = true;
		buffered_request_notify(request);
	}
}

bool fyai_buffered_request_done(
		const struct fyai_buffered_request *request)
{
	return request && request->done;
}

fy_generic fyai_buffered_request_collect(
		const struct fyai_buffered_request *request)
{
	return fyai_buffered_request_done(request) ?
		request->result : fy_invalid;
}

void fyai_buffered_request_destroy(struct fyai_buffered_request *request)
{
	if (!request)
		return;
	retry_release(&request->retry);
	if (request->transfer)
		fyai_xfer_destroy(request->transfer);
	free(request->response.data);
	free(request);
}
