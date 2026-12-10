/*
 * fyai_cmd_cast.c - play and list a recording of a session
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 *
 * A recording is the file that --cast writes (src/front/fyai_cast.c): a header line
 * and one array for each event, [seconds, kind, text].
 *
 * `screen` and `grep` play a recording into the screen model of the PTY driver
 * (src/front/fyai_ptyscr.c), so that a test asks what a person saw, at a marker
 * or at any time between two markers, after the program has ended.
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <errno.h>
#include <math.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai.h"
#include "fyai_cmd.h"
#include <unistd.h>

#include "fyai_cast_file.h"
#include "fyai_cast_player.h"
#include "fyai_cmd_int.h"
#include "fyai_event.h"
#include "fyai_ptyscr.h"
#include "fyai_sink.h"
#include "fyai_ui.h"
#include "utils.h"

#define FYAI_MODULE FYAIEM_UNKNOWN

/* What leaves a terminal as the session did: the cursor, the screens and the mouse. */
#define CAST_RESET "\x1b[?2026l\x1b[?1049l\x1b[?1000l\x1b[?1002l\x1b[?1003l" \
		   "\x1b[?1006l\x1b[?2004l\x1b[?25h\x1b[0m"

/* Wait @ms on the loop of the invocation; false after an interrupt. */
static bool cast_wait(struct fyai_ctx *ctx, double ms)
{
	struct fyai_event_loop *el = fyai_ctx_loop(ctx);
	double left = ms;

	while (left > 0) {
		if (fyai_interrupt_pending(ctx)) {
			fyai_event_interrupt_ack(ctx->loop);
			return false;
		}
		if (fyai_event_loop_step(el, left > 50 ? 50 : (int)ceil(left)) < 0)
			return false;
		left -= 50;
	}
	return !fyai_interrupt_pending(ctx);
}

int fyai_cmd_cast_play(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	double speed = fy_get(call->args, "speed", 1.0);
	double idle = fy_get(call->args, "idle_limit", 2.0);
	const char *path = fyai_cmd_arg_str(call, "file");
	struct fyai_cast_file f;
	fy_generic header, ev, data;
	double t, prev = 0, gap;
	const char *text;
	bool stopped = false;
	int rc = -1;

	(void)result;
	/* A person at a terminal gets the player; a pipe or --plain gets the bytes. */
	if (!fyai_cmd_arg_bool(call, "plain") && isatty(STDIN_FILENO) &&
	    isatty(STDOUT_FILENO))
		return fyai_cast_play_interactive(ctx, path, speed);
	if (fyai_cast_file_open(fyai_cmd_call_ctx(call), &f, path, &header))
		goto out;
	if (speed <= 0)
		speed = 1.0;
	while (fy_is_valid(ev = fyai_cast_file_next(&f))) {
		t = fy_number(fy_get_at(ev, 0), 0.0);
		if (!fy_equal(fy_get_at(ev, 1), "o")) {
			continue;
		}
		gap = t - prev;
		prev = t;
		/* A long pause in the recording is shortened to the limit. */
		if (idle > 0 && gap > idle)
			gap = idle;
		if (gap > 0 && !cast_wait(ctx, gap * 1000.0 / speed)) {
			stopped = true;
			break;
		}
		data = fy_get_at(ev, 2);
		text = fy_castp(&data, "");
		(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_MACHINE, text, strlen(text));
	}
	/* What the session left on: put the terminal back. */
	(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_MACHINE, CAST_RESET,
			      sizeof(CAST_RESET) - 1);
	(void)stopped;
	rc = 0;
out:
	fyai_cast_file_close(&f);
	return rc;
}

int fyai_cmd_cast_markers(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *path = fyai_cmd_arg_str(call, "file");
	struct fyai_cast_file f;
	fy_generic header, ev, data, rows;
	int rc = -1;

	if (fyai_cast_file_open(fyai_cmd_call_ctx(call), &f, path, &header))
		goto out;
	rows = fy_sequence(call->gb);
	while (fy_is_valid(ev = fyai_cast_file_next(&f))) {
		if (!fy_equal(fy_get_at(ev, 1), "m"))
			continue;
		data = fy_get_at(ev, 2);
		rows = fy_append(call->gb, rows, fy_mapping(call->gb,
			"time", fy_number(fy_get_at(ev, 0), 0.0),
			"marker", fy_value(call->gb, fy_castp(&data, ""))));
	}
	*result = rows;
	rc = 0;
out:
	fyai_cast_file_close(&f);
	return rc;
}

int fyai_cmd_cast_info(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *path = fyai_cmd_arg_str(call, "file");
	struct fyai_cast_file f;
	fy_generic header, info, key, value;
	int rc = -1;

	if (fyai_cast_file_open(fyai_cmd_call_ctx(call), &f, path, &header))
		goto out;
	info = fy_mapping(call->gb,
		"width", fy_get(header, "width", 0LL),
		"height", fy_get(header, "height", 0LL),
		"timestamp", fy_get(header, "timestamp", 0LL));
	if (fy_is_valid(fy_get(header, "command", fy_invalid)))
		info = fy_assoc(call->gb, info, "command",
				fy_gb_internalize(call->gb, fy_get(header, "command")));
	/* What the program knew: one row for each, since a row holds no mapping. */
	fy_foreach_key_value(key, value, fy_get(header, "fyai", fy_invalid))
		info = fy_assoc(call->gb, info,
				fy_stringf(call->gb, "fyai %s", fy_castp(&key, "")),
				fy_gb_internalize(call->gb, value));
	*result = info;
	rc = 0;
out:
	fyai_cast_file_close(&f);
	return rc;
}

/* The end of a synchronized update (mode 2026), as the PTY driver sees it. */
#define CAST_FRAME_BEGIN	"\x1b[?2026h"
#define CAST_FRAME_END		"\x1b[?2026l"

/*
 * A recording played into a screen model, without the timing. The screen
 * starts at the size of the header and follows each resize. An output is
 * played up to each end of a synchronized update, so that a frame that a
 * terminal holds back until it is complete is not seen in pieces: while
 * @in_frame, the screen is not one that a person saw. The view of the PTY
 * driver waits for the end of a frame in the same way.
 */
struct cast_replay {
	struct fyai_cast_file f;
	struct fyai_ptyscr s;
	const char *pending;		/* output not played yet */
	size_t npending;
	bool in_frame;			/* a synchronized update is open */
	bool screen;			/* s was made */
	double time;			/* of the last event */
	double until;			/* no event after this time; < 0 for all */
	char marker[256];		/* the last marker, "" before the first */
};

static int cast_replay_open(struct fyai_ctx *ctx, struct cast_replay *r,
			    const char *path)
{
	fy_generic header, meta;
	bool narrow;
	int cols, rows, rc;

	memset(r, 0, sizeof(*r));
	r->until = -1;
	if (fyai_cast_file_open(ctx, &r->f, path, &header))
		return -1;
	/* The header lives until the next event: read it now. */
	cols = (int)fy_get(header, "width", 80LL);
	rows = (int)fy_get(header, "height", 24LL);
	fyai_error_check(ctx, cols > 0 && rows > 0, err,
			 "cast: %s has no size in its header", path);
	meta = fy_get(header, "fyai", fy_invalid);
	narrow = fy_equal(fy_get(meta, "emoji_vs", fy_invalid), "narrow");
	rc = fyai_ptyscr_init(&r->s, rows, cols, narrow);
	fyai_error_check(ctx, !rc, err, "cast: out of memory");
	r->screen = true;
	return 0;
err:
	return -1;
}

static void cast_replay_close(struct cast_replay *r)
{
	if (r->screen)
		fyai_ptyscr_destroy(&r->s);
	fyai_cast_file_close(&r->f);
}

enum cast_step { CAST_END, CAST_OUTPUT, CAST_MARKER, CAST_FAILED };

/* Play the next piece of output: up to the next end of a frame, or all of it. */
static void cast_replay_piece(struct cast_replay *r)
{
	const char *end, *begin, *p;
	size_t n;

	end = memmem(r->pending, r->npending, CAST_FRAME_END,
		     sizeof(CAST_FRAME_END) - 1);
	n = end ? (size_t)(end - r->pending) + sizeof(CAST_FRAME_END) - 1 :
		  r->npending;
	fyai_ptyscr_feed(&r->s, r->pending, n);
	if (end) {
		r->in_frame = false;
	} else {
		/* The last begin of the piece opens a frame that ends later. */
		for (begin = NULL, p = r->pending;
		     (p = memmem(p, (size_t)(r->pending + n - p), CAST_FRAME_BEGIN,
				 sizeof(CAST_FRAME_BEGIN) - 1)); p++)
			begin = p;
		if (begin)
			r->in_frame = true;
	}
	r->pending += n;
	r->npending -= n;
}

/* Play the next event that changes the screen or names a point. */
static enum cast_step cast_replay_next(struct fyai_ctx *ctx, struct cast_replay *r)
{
	fy_generic ev, data, type;
	const char *kind, *text;
	int cols, rows, rc;

	for (;;) {
		if (r->npending) {
			cast_replay_piece(r);
			fyai_error_check(ctx, !r->s.failed, err,
					 "cast: out of memory");
			return CAST_OUTPUT;
		}
		ev = fyai_cast_file_next(&r->f);
		if (fy_is_invalid(ev))
			break;
		if (r->until >= 0 && fy_number(fy_get_at(ev, 0), 0.0) > r->until)
			break;
		r->time = fy_number(fy_get_at(ev, 0), 0.0);
		/*
		 * Each in a local of its own: a short string lives in the
		 * generic word that fy_castp() points into.
		 */
		data = fy_get_at(ev, 2);
		text = fy_castp(&data, "");
		type = fy_get_at(ev, 1);
		kind = fy_castp(&type, "");
		/* The text of the event lives until the next event is read. */
		if (!strcmp(kind, "o")) {
			r->pending = text;
			r->npending = strlen(text);
			continue;
		}
		if (!strcmp(kind, "m")) {
			snprintf(r->marker, sizeof(r->marker), "%s", text);
			return CAST_MARKER;
		}
		if (!strcmp(kind, "r") &&
		    sscanf(text, "%dx%d", &cols, &rows) == 2 &&
		    cols > 0 && rows > 0) {
			rc = fyai_ptyscr_resize(&r->s, rows, cols);
			fyai_error_check(ctx, !rc, err, "cast: out of memory");
			return CAST_OUTPUT;
		}
	}
	return CAST_END;
err:
	return CAST_FAILED;
}

/*
 * Whether the marker @label is @want: the whole label, or the label up to a
 * colon, so that "step 7" is "step 7: type /continue" and neither "step 70:
 * ..." nor "step" is.
 */
static bool cast_marker_is(const char *label, const char *want)
{
	size_t n = strlen(want);

	if (strncmp(label, want, n))
		return false;
	return !label[n] || label[n] == ':';
}

/* Compile each pattern of the argument @name. */
static int cast_masks(struct fyai_cmd_call *call, const char *name,
		      regex_t **masksp, size_t *np)
{
	fy_generic list = fy_get(call->args, name, fy_invalid), item;
	regex_t *masks = NULL;
	const char *text;
	size_t n = 0;
	int rc;

	*masksp = NULL;
	*np = 0;
	if (fy_is_invalid(list) || !fy_len(list))
		return 0;
	masks = calloc(fy_len(list), sizeof(*masks));
	fyai_error_check(fyai_cmd_call_ctx(call), masks, err,
			 "cast: out of memory");
	fy_foreach(item, list) {
		text = fy_castp(&item, "");
		rc = regcomp(&masks[n], text, REG_EXTENDED);
		fyai_error_check(fyai_cmd_call_ctx(call), !rc, err,
				 "cast: mask '%s' is not a pattern", text);
		n++;
	}
	*masksp = masks;
	*np = n;
	return 0;
err:
	while (n)
		regfree(&masks[--n]);
	free(masks);
	return -1;
}

static void cast_masks_free(regex_t *masks, size_t n)
{
	while (n)
		regfree(&masks[--n]);
	free(masks);
}

int fyai_cmd_cast_screen(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	const char *path = fyai_cmd_arg_str(call, "file");
	const char *at = fyai_cmd_arg_str(call, "at");
	double time = fy_get(call->args, "time", -1.0);
	bool text = fyai_cmd_arg_bool(call, "text");
	struct cast_replay r;
	enum cast_step st;
	regex_t *masks = NULL;
	size_t nmasks = 0, len, size = 0;
	char *out = NULL, *row = NULL;
	FILE *f = NULL;
	bool found = !at;
	int i, rc = -1, ret;

	(void)result;
	if (cast_masks(call, "mask", &masks, &nmasks))
		return -1;
	if (cast_replay_open(ctx, &r, path))
		goto out;
	fyai_error_check(ctx, !at || time < 0, out,
			 "cast: --at and --time name one point; give one of them");
	/*
	 * The screen as it was when the marker was recorded, after the last
	 * output at or before the time, or at the end.
	 */
	r.until = time;
	while ((st = cast_replay_next(ctx, &r)) != CAST_END) {
		if (st == CAST_FAILED)
			goto out;
		if (st == CAST_MARKER && at && cast_marker_is(r.marker, at)) {
			found = true;
			break;
		}
	}
	fyai_error_check(ctx, found, out, "cast: %s has no marker '%s'", path, at);
	f = open_memstream(&out, &size);
	fyai_error_check(ctx, f, out, "cast: out of memory");
	if (text) {
		row = malloc(fyai_ptyscr_row_size(&r.s));
		fyai_error_check(ctx, row, out, "cast: out of memory");
		for (i = 0; i < r.s.rows; i++) {
			len = fyai_ptyscr_row(&r.s, i, row);
			fwrite(row, 1, len, f);
			fputc('\n', f);
		}
	} else {
		ret = fyai_ptyscr_dump(&r.s, masks, nmasks, f);
		fyai_error_check(ctx, !ret, out,
				 "cast: cannot write the screen");
	}
	ret = fclose(f);
	f = NULL;
	fyai_error_check(ctx, !ret, out_closed, "cast: out of memory");
	(void)fyai_sink_write(ctx->out->sink, FYAI_SINK_MACHINE, out, size);
	rc = 0;
out:
	if (f)
		fclose(f);
out_closed:
	free(out);
	free(row);
	cast_replay_close(&r);
	cast_masks_free(masks, nmasks);
	return rc;
}

int fyai_cmd_cast_grep(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	const char *path = fyai_cmd_arg_str(call, "file");
	const char *text = fyai_cmd_arg_str(call, "text");
	const char *from = fyai_cmd_arg_str(call, "from");
	const char *to = fyai_cmd_arg_str(call, "to");
	bool whole = fyai_cmd_arg_bool(call, "whole");
	struct cast_replay r;
	enum cast_step st;
	size_t scrolled = 0, erased = 0;
	bool active = !from, stopped = false, found = false;
	int rc = -1;

	if (cast_replay_open(ctx, &r, path))
		goto out;
	while (!found && (st = cast_replay_next(ctx, &r)) != CAST_END) {
		if (st == CAST_FAILED)
			goto out;
		if (st == CAST_MARKER) {
			if (active && to && cast_marker_is(r.marker, to)) {
				stopped = true;
				break;
			}
			if (active || !cast_marker_is(r.marker, from))
				continue;
			/* What is on the screen at the marker counts, not what left it before. */
			active = true;
			scrolled = r.s.scrollback.n;
			erased = r.s.erased.n;
		}
		/* A frame in pieces is not what a person saw. */
		if (active && !r.in_frame)
			found = fyai_ptyscr_has(&r.s, text, scrolled, erased, whole);
	}
	fyai_error_check(ctx, active, out, "cast: %s has no marker '%s'", path, from);
	fyai_error_check(ctx, found || stopped || !to, out,
			 "cast: %s has no marker '%s' after '%s'", path, to,
			 from ? from : "the start");
	fyai_error_check(ctx, found, out, "cast: '%s' was not on the screen", text);
	*result = fy_mapping(call->gb,
		"time", r.time,
		"marker", fy_value(call->gb, r.marker));
	rc = 0;
out:
	cast_replay_close(&r);
	return rc;
}

/* The recording of the screen of a session: the terminal's own, so the view runs these. */
int fyai_cmd_cast_start(struct fyai_cmd_call *call, fy_generic *result)
{
	char *path = NULL;

	if (fyai_ui_cast_start(fyai_cmd_call_ctx(call), fyai_cmd_arg_str(call, "file"),
			       &path))
		return -1;
	*result = fy_mapping(call->gb, "file", path);
	free(path);
	return 0;
}

int fyai_cmd_cast_stop(struct fyai_cmd_call *call, fy_generic *result)
{
	char *path = NULL;

	if (fyai_ui_cast_stop(fyai_cmd_call_ctx(call), &path))
		return -1;
	*result = fy_mapping(call->gb, "file", path);
	free(path);
	return 0;
}

int fyai_cmd_cast_status(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *path = fyai_ui_cast_path(fyai_cmd_call_ctx(call));

	*result = path ? fy_mapping(call->gb, "file", path) :
			 fy_mapping(call->gb, "idle", true);
	return 0;
}
