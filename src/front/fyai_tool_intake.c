/* SPDX-License-Identifier: MIT */
#define FYAI_MODULE FYAIEM_DISPLAY

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai.h"
#include "fyai_buf.h"
#include "fyai_event.h"
#include "fyai_markdown.h"
#include "fyai_output.h"
#include "fyai_sink.h"
#include "fyai_tool_intake.h"
#include "fyai_tools.h"
#include "fyai_ui.h"
#include "utils.h"

/*
 * State machine for the call currently being streamed:
 *
 *   IDLE           -grow->                WAITING  work pane delay active
 *   IDLE           -grow->                SHOWN    shown inline immediately
 *   WAITING        -timer->               SHOWN
 *   SHOWN          -grow (same index)->   SHOWN
 *   WAITING, SHOWN -end, stop, new call-> IDLE
 *   IDLE           -end, stop->           IDLE
 *
 * A sink without band support keeps the state IDLE. If opening the band
 * fails, the state stays unchanged. Opening checkpoints the live document
 * first so the band appears after any text emitted before the call.
 *
 * The band title uses complete top-level scalar values from the streamed
 * arguments (such as a shell description). Parsing is best-effort: values
 * incomplete within the first TOOL_INTAKE_PARSE_MAX bytes are ignored.
 * Reparsing runs on each delta until settled, bounded by this limit.
 */
#define TOOL_INTAKE_PARSE_MAX	2048

struct fyai_tool_intake {
	struct fyai_ctx *ctx;
	enum fyai_tool_intake_state state;
	size_t index;
	char name[64];			/* a longer name is cut and finds no tool */
	size_t bytes;
	char label[FYAI_SIZE_LABEL_MAX];	/* the size the band shows */
	struct fyai_buf text;		/* the arguments, while @settled is false */
	char *title;			/* the title row of the call */
	bool settled;			/* the arguments are not parsed again */
	struct fyai_event_source *delay;
	struct fyai_sink_band *band;
	bool checkpointed;		/* the band paused the live document */
};

static inline struct fyai_ctx *tool_intake_ctx(const struct fyai_tool_intake *o)
{
	return o->ctx;
}

/* Collector state for parsing partial JSON tool arguments. */
struct tool_intake_parse {
	struct fy_generic_builder *gb;
	fy_generic args;		/* the complete top-level scalars */
	bool whole;			/* the object is complete */
};

/* Record each complete top-level scalar argument encountered so far. */
static enum fy_composer_return tool_intake_value(struct fy_parser *fyp,
						 struct fy_event *fye,
						 struct fy_path *path,
						 void *userdata)
{
	struct tool_intake_parse *tp = userdata;
	struct fy_path_component *c;
	struct fy_token *key;
	const char *k, *v;
	size_t klen, vlen;

	(void)fyp;
	if (fye->type == FYET_MAPPING_END && fy_path_depth(path) == 1) {
		tp->whole = true;
		return FYCR_OK_STOP;
	}
	if (fye->type != FYET_SCALAR || fy_path_depth(path) != 1 ||
	    !fy_path_in_mapping_value(path))
		return FYCR_OK_CONTINUE;
	c = fy_path_last_component(path);
	key = c ? fy_path_component_mapping_get_scalar_key(c) : NULL;
	k = key ? fy_token_get_text(key, &klen) : NULL;
	v = fy_token_get_text(fye->scalar.value, &vlen);
	if (!k || !v)
		return FYCR_OK_CONTINUE;
	tp->args = fy_assoc(tp->gb, tp->args,
			    fy_gb_string_size_create(tp->gb, k, klen),
			    fy_gb_string_size_create(tp->gb, v, vlen));
	return fy_is_invalid(tp->args) ? FYCR_ERROR : FYCR_OK_CONTINUE;
}

/*
 * Parse accumulated arguments and update the title from complete top-level
 * scalar values. An incomplete scalar stops parsing cleanly; later deltas
 * retry until the object finishes or reaches TOOL_INTAKE_PARSE_MAX.
 */
static void tool_intake_parse(struct fyai_tool_intake *in)
{
	struct fyai_ctx *ctx = tool_intake_ctx(in);
	struct fy_parse_cfg cfg = { .flags = FYPCF_QUIET | FYPCF_JSON_FORCE };
	struct tool_intake_parse tp = {
		.gb = ctx->transient->gb,
		.args = fy_map_empty,
	};
	struct fy_diag_cfg dcfg;
	struct fy_parser *fyp = NULL;
	char *title;

	if (in->settled || !in->name[0] || !in->text.len)
		return;
	fy_diag_cfg_default(&dcfg);
	cfg.diag = fy_diag_create(&dcfg);
	if (!cfg.diag)
		return;
	/* Suppress diagnostics for expected trailing syntax errors in partial JSON. */
	fy_diag_set_collect_errors(cfg.diag, true);
	fyp = fy_parser_create(&cfg);
	if (fyp && !fy_parser_set_string(fyp, in->text.data, in->text.len))
		(void)fy_parse_compose(fyp, tool_intake_value, &tp);
	fy_parser_destroy(fyp);
	fy_diag_destroy(cfg.diag);
	if (fy_is_mapping(tp.args) && !fy_empty(tp.args)) {
		title = fyai_tool_call_label(ctx, in->name, tp.args);
		if (title) {
			free(in->title);
			in->title = title;
		}
	}
	if (tp.whole || in->text.len >= TOOL_INTAKE_PARSE_MAX) {
		in->settled = true;
		free(in->text.data);
		memset(&in->text, 0, sizeof(in->text));
	}
}

/* Repaint the band when its size label changes or @force is true. */
static void tool_intake_paint(struct fyai_tool_intake *in, bool force)
{
	struct fyai_ctx *ctx = tool_intake_ctx(in);
	char label[sizeof(in->label)];
	char *title, *margin;

	fyai_size_label(label, sizeof(label), (long long)in->bytes);
	if (!force && !strcmp(label, in->label))
		return;
	snprintf(in->label, sizeof(in->label), "%s", label);
	tool_intake_parse(in);
	if (!in->title && in->name[0])
		in->title = fyai_tool_call_label(ctx, in->name, fy_invalid);
	if (asprintf(&title, "%s %s  %s\n", in->title ? in->title : "**tool**",
		     markdown_glyph(ctx->cfg, "elision", "⋯"),
		     in->label) < 0)
		return;
	margin = markdown_indicator_margin_cfg(ctx->cfg,
					       FYMD_INDICATOR_PENDING);
	fyai_sink_band_paint(in->band, title, NULL, NULL, 0, margin);
	free(margin);
	free(title);
}

static void tool_intake_show(struct fyai_tool_intake *in)
{
	struct fyai_ctx *ctx = tool_intake_ctx(in);
	int rc;

	/*
	 * Checkpoint the assistant tail, matching regular tool execution, so
	 * the band appears after preceding text. A worker's sink may be
	 * mirrored to a remote client page rather than drawn locally.
	 */
	if (ctx->out->display_output) {
		rc = fyai_output_start_block(ctx);
		if (!rc)
			rc = fyai_output_checkpoint(ctx);
		if (rc)
			return;
		in->checkpointed = true;
	}
	in->band = fyai_sink_band_open(ctx->out->sink, false, NULL, NULL);
	if (!in->band) {
		if (in->checkpointed)
			(void)fyai_output_resume(ctx);
		in->checkpointed = false;
		return;
	}
	in->state = FYAI_TOOL_INTAKE_SHOWN;
	tool_intake_paint(in, true);
}

static enum fyai_event_action tool_intake_delay(const struct fyai_event *ev)
{
	struct fyai_tool_intake *in = ev->userdata;

	in->delay = NULL;
	if (in->state == FYAI_TOOL_INTAKE_WAITING)
		tool_intake_show(in);
	return FYAIEA_CONTINUE;
}

void fyai_tool_intake_stop(struct fyai_tool_intake *in)
{
	if (!in || in->state == FYAI_TOOL_INTAKE_IDLE)
		return;
	fyai_event_source_remove(in->delay);
	in->delay = NULL;
	fyai_sink_band_discard(in->band);
	in->band = NULL;
	if (in->checkpointed)
		(void)fyai_output_resume(tool_intake_ctx(in));
	in->checkpointed = false;
	in->state = FYAI_TOOL_INTAKE_IDLE;
}

/* Start tracking streamed call @index from its initial bytes. */
static void tool_intake_begin(struct fyai_tool_intake *in, size_t index)
{
	struct fyai_ctx *ctx = tool_intake_ctx(in);
	struct fyai_event_loop *el = fyai_ctx_loop(ctx);

	in->index = index;
	in->name[0] = '\0';
	in->bytes = 0;
	in->label[0] = '\0';
	free(in->text.data);
	memset(&in->text, 0, sizeof(in->text));
	free(in->title);
	in->title = NULL;
	in->settled = false;
	if (!ctx->out->sink || !fyai_sink_bands_available(ctx->out->sink))
		return;
	/*
	 * The row shows only for a call that is still streaming after the open
	 * delay: a short call would flash it and make the transcript jump.
	 */
	if (ctx->cfg->work_open_delay_ms > 0 && el) {
		if (!fyai_event_add_timer(el, ctx->cfg->work_open_delay_ms, 0,
					  tool_intake_delay, in, &in->delay))
			in->state = FYAI_TOOL_INTAKE_WAITING;
		return;
	}
	tool_intake_show(in);
}

struct fyai_tool_intake *fyai_tool_intake_create(struct fyai_ctx *ctx)
{
	struct fyai_tool_intake *in;

	in = calloc(1, sizeof(*in));
	fyai_error_check(ctx, in, err, "cannot follow the tool calls");
	in->ctx = ctx;
	in->state = FYAI_TOOL_INTAKE_IDLE;
	return in;
err:
	return NULL;
}

void fyai_tool_intake_grow(struct fyai_tool_intake *in, size_t index,
			   const char *name, const char *text, size_t len)
{
	if (!in)
		return;
	if (in->state != FYAI_TOOL_INTAKE_IDLE && in->index != index)
		fyai_tool_intake_stop(in);
	if (in->state == FYAI_TOOL_INTAKE_IDLE &&
	    (in->index != index || !in->bytes))
		tool_intake_begin(in, index);
	if (!in->name[0] && name && *name)
		snprintf(in->name, sizeof(in->name), "%s", name);
	in->bytes += len;
	if (!in->settled && len && in->text.len < TOOL_INTAKE_PARSE_MAX &&
	    fyai_buf_append_data(&in->text, text, len))
		in->settled = true;	/* out of memory: keep tool name only */
	if (in->state == FYAI_TOOL_INTAKE_SHOWN)
		tool_intake_paint(in, false);
}

struct fyai_sink_band *fyai_tool_intake_take(struct fyai_tool_intake *in, size_t index)
{
	struct fyai_sink_band *band;

	if (!in || in->index != index)
		return NULL;
	band = in->band;
	in->band = NULL;
	fyai_tool_intake_stop(in);
	return band;
}

enum fyai_tool_intake_state fyai_tool_intake_state(const struct fyai_tool_intake *in)
{
	return in ? in->state : FYAI_TOOL_INTAKE_IDLE;
}

void fyai_tool_intake_destroy(struct fyai_tool_intake *in)
{
	if (!in)
		return;
	fyai_tool_intake_stop(in);
	free(in->text.data);
	free(in->title);
	free(in);
}
