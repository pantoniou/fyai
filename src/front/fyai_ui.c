/*
 * fyai_ui.c - libfytimui adapter driven by fyai's event loop
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_DISPLAY

#include <fcntl.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <libfytimui.h>
#include <libfymd4c.h>
#include <libfypalette.h>

#include "fyai.h"
#include "fyai_app.h"
#include "fyai_tool_meter.h"
#include "fyai_resume_report.h"
#include "fyai_pstatus.h"
#include "fyai_host.h"
#include "fyai_cmd.h"
#include "fyai_agent.h"
#include "fyai_diag.h"
#include "fyai_trace.h"
#include "fyai_display.h"
#include "fyai_event.h"
#include "fyai_marker.h"
#include "fyai_markdown.h"
#include "fyai_media.h"
#include "fyai_imgconv.h"
#include "fyai_paste.h"
#include "fyai_sink.h"
#include "fyai_branch.h"
#include "fyai_session.h"
#include "fyai_terminal.h"
#include "fyai_terminal_session.h"
#include "fyai_ui.h"
#include "fyai_uimodel.h"
#include "fyai_uilog.h"
#include "fyai_wait.h"
#include "fyai_ask.h"
#include "fyai_page.h"
#include "fyai_todo.h"
#include "fyai_fleet_watch.h"
#include "fyai_transcript_view.h"
#include "fyai_call_pane.h"
#include "fyai_browser.h"
#include "fyai_agents.h"
#include "fyai_chrome.h"
#include "fyai_uidraw.h"
#include "fyai_tools.h"
#include <sys/ioctl.h>
#include "fyai_terminal_view.h"
#include "fyai_cast.h"
#include "fyai_workpane.h"
#include "utils.h"
#include "fyai_editor.h"

struct ui_line { struct ui_line *next; char *text; };

/* The rows of a Markdown text of a question, rendered, and their source. */
struct ui_rendered {
	char **rows;
	int n;
	char *src;
	int cols, cap;
};

/* The text of one question, copied: it outlives the call that queued it. */
struct ui_qtext {
	char *header, *question;
	/* A reviewed change: the proposal that the model wrote and the diff
	 * that fyai made, or empty. */
	char *proposal, *diff;
	bool multi;
	size_t nopts;
	struct {
		char *label, *description, *preview;
	} opt[FYAI_ASK_OPTIONS_MAX];
};

/*
 * The questions of one ask_user call, that the input area puts to the user.
 * With many questions, @cur == @nq is the review step.
 */
struct ui_question {
	struct ui_question *next;
	struct ui_qtext text[FYAI_ASK_FORM_MAX];
	char *from;		/* the sub-agent that asks, or NULL */
	size_t nq, cur;
	size_t cursor[FYAI_ASK_FORM_MAX];
	struct fyai_ask_reply replies[FYAI_ASK_FORM_MAX];
	bool given[FYAI_ASK_FORM_MAX];
	char qid[32];		/* the set in the questions store */
};
struct ui_spool { int saved, reader; off_t off; };

struct ui_log_entry;

/*
 * The end of a command span, while the log store gives its entry to the
 * renderer of the model. The renderer calls back to show the entry once. A
 * capture of the renderer runs inside it, so it is not a state of the span.
 */
enum ui_pane_span {
	UI_SPAN_NONE,		/* no span is ending */
	UI_SPAN_ENDING,		/* the entry of the span has not been shown */
	UI_SPAN_PLACED,		/* the entry has been shown */
};

/* Where the shared tool band of a call is drawn. */
enum ui_tool_mode {
	UI_TOOL_IDLE,		/* no call is drawn */
	UI_TOOL_BAND,		/* in a band of the work pane: tool_band */
	UI_TOOL_INLINE,		/* in a block of the transcript */
};

/* The log of the session shows small above the status, over the whole page,
 * or not at all. */
enum ui_popup_state { UI_POPUP_HIDDEN, UI_POPUP_COMPACT, UI_POPUP_FULL };

struct fyai_ui {
	bool gfx;		/* the terminal draws kitty graphics */
	unsigned int cell_w;	/* pixels of a cell, 0 when unknown */
	unsigned int cell_h;
	struct fyai_ctx *ctx;
	struct fytim *ft;
	struct fyai_cast *cast;		/* --cast, or /cast: the terminal output */
	char *cast_path;		/* the file of cast, or NULL */
	/* Right-side input-header panel shared by both renderers. */
	char *panel;
	int panel_cols;
	struct fytim_header_act panel_acts[2];
	size_t panel_nacts;
	struct fymd_renderer *chrome_renderer;
	struct fyai_event_source *input_src, *timer_src;
	struct ui_line *head, **tail;
	struct ui_spool out, err;
	/*
	 * What the error spool presented while no turn ran: the status and
	 * the diagnostics of a client, which stored turns that arrive later
	 * replace with the other live rows (fyai_ui_held_replay()).
	 */
	struct fyai_buf held;
	bool held_shown;		/* the live rows show it now */
	int tty_fd;
	const char *saved_color;
	volatile bool ready;
	bool quit;
	/* OSC 5522 clipboard request and async downscale state. */
	bool clip_enabled;
	bool clip_pending;
	fyai_event_ms_t clip_deadline_ms;	/* 0 disables timeout */
	char *clip_name;
	char *clip_req_name;		/* attachment name for in-flight request */
	int clip_slot;			/* placeholder slot for clip_job */
	int clip_req_slot;		/* 0 for /image paste; >0 for [image N] */
	bool image_paste_wanted;	/* empty paste queued clipboard read */
	bool keep_tile_keys;		/* a double click opened a tile this frame */
	int paste_images;		/* [image N] count for current line */
	struct fyai_imgconv_job *clip_job;	/* active paste-fit converter */
	bool busy;
	/* The marker is an ellipsis while a line would not be taken at once. */
	bool marker_busy;
	fyai_event_ms_t busy_since_ms;
	long long busy_shown_s;
	bool external;
	struct fytim_workband *tool_band;	/* set in the band mode only */
	enum ui_tool_mode tool_mode;
	struct fytim_workband *pending_band;
	/* The surface holding the keys, and where its bytes go. */
	fyai_ui_keys_fn keys_fn;
	void *keys_data;
	/* The part of a paste that the chunk of keys being given out is. */
	enum fytim_paste_part keys_paste;
	struct fyai_editor_request *editor_request;
	bool editor_external;	/* the editor was given the whole terminal */
	char *tool_title;
	char *tool_command;
	char *tool_error;	/* short failure cause, shown beside the mark */
	struct fyai_tool_meter tool_meter;	/* shown at the end of the head */
	char *tool_body;
	char *status_bottom;
	char *status_bottom_row;	/* the status rendered to one row */
	char *status_top;
	char *status_top_source;	/* Markdown of the header, for the page */
	int header_cols;		/* frame width the header was made for */
	const char *status_hint;	/* the focus hint row, or NULL */
	struct fyai_pstatus_reporter *pstatus;	/* OSC 7501 / title, or NULL */
	struct fyai_pstatus pst;	/* the status in force */
	bool pst_held;			/* the limit held a report: send it again */
	struct fyai_page *page;		/* the page renderer, or NULL */
	bool page_review;		/* paint and name the areas of the page */
	/* The layout of the last frame, for {layout} of the header. */
	char layout[32];
	/* The columns of the transcript beside a side column of tiles, or 0.
	 * While it is set, it is the render width in place of @render_cols. */
	int side_cols;
	struct fyai_buf pane_grid;	/* the pane source of the page */
	char page_focus[FYTIM_PAGE_ID_MAX + 1];
	struct fyai_page_keys page_keys;	/* the keys the page has bound */
	struct ui_question *questions;	/* first the one the input area shows */
	unsigned long long questions_seq;
	char *editor_path;
	size_t tool_body_len;
	int activity_phase;
	unsigned int activity_interval_ms;
	off_t capture_out;
	off_t capture_err;
	struct fyai_buf pane_out;	/* what a pane captured */
	/* The span of a command that ends: its capture, which a mirror places,
	 * and how it is placed. */
	struct fyai_buf pane_span_out;
	enum fyai_error_type pane_level;
	enum ui_pane_span pane_span;
	bool pane_command;
	char *pane_kept;		/* output drawn into the transcript */
	bool pane_status;		/* the command output is a status */
	bool capture;
	bool recalled;
	bool frame_pending;
	bool scrolled;			/* the view stands back from the end */
	unsigned long typed_hash;	/* the line being typed, to see it change */
	int render_rows;		/* height used to arrange work-pane tiles */
	int render_cols;		/* width used to wrap screen rows */
	bool reflow_pending;		/* live rows require reflow */
	bool repaint_pending;		/* transcript requires repaint */
	/*
	 * The page on the normal screen (display/screen primary): the band is
	 * as tall as the terminal. A final row of @view that leaves the top of
	 * the page goes to the terminal scrollback; the sent mark of @view
	 * counts them. @scrolled_init is set once the mark is placed.
	 */
	bool primary;
	bool scrolled_init;
	/*
	 * The tallest transcript region of a primary page since the terminal
	 * took its size, and that size: rows leave for the scrollback only
	 * when the transcript outgrows the region at this height.
	 */
	int scroll_rows;
	int scroll_term_rows;
	/* The transcript is a view; presented rows go to it. */
	struct fyai_transcript_view *view;
	/*
	 * The blocks whose calls ended while a turn runs. They keep their rows
	 * until the rows that take their place are presented, in the same
	 * frame, so the transcript under them does not move twice.
	 */
	uintptr_t *leaving;
	size_t nleaving;
	/* The live block that holds the keys, or 0: the canvas of the page
	 * takes them for it, since a block has no surface of its own. */
	uintptr_t inline_focus;
	/* Who the prompt addresses in place of the session, when set. */
	fyai_ui_target_fn target_fn;
	void *target_data;
	char *target_marker;
	char *target_draft;	/* the line of the user that waits */
	fyai_ui_keys_fn inline_keys_fn;	/* takes what is typed for it */
	void *inline_keys_data;
	struct fyai_buf stream_rows;	/* full rendered stream */
	size_t stream_frozen;		/* immutable prefix of stream_rows */
	bool stream_changed;
	int view_rows;			/* rows of its region in the last frame */
	/* The popup of a fullscreen page: the results, notices and diagnostics
	 * of this invocation, which are not stored and so are not the
	 * transcript. It is open while @popup is set. */
	struct fyai_transcript_view *popup;
	char *popup_title;
	/* The popup keeps the results of the session while it is hidden. The
	 * header indicator counts them and shows or hides the popup. */
	enum ui_popup_state popup_state;
	/* The tile that maximize gave the whole page of a fullscreen session;
	 * the page shows nothing else while it stays zoomed. */
	struct fytim_surface *tile_full;
	struct ui_log_entry *log;
	int nlog;
	enum fyai_error_type log_min;	/* lowest level the popup shows */
	int popup_rows;			/* rows of its region in the last frame */
	/* A short result stands above the status until the input changes:
	 * its rows, and the input it was shown over. */
	char *note[2];
	/*
	 * The todo list of the branch, above the prompt with the work pane:
	 * its UI Markdown source, its rows, and whether the panel is shown.
	 * Rebuilt when the branch changes under the session.
	 */
	char *todo_source;
	int todo_rows;
	int todo_cols;
	bool todo_shown;
	/* Fleet member panel cached UI Markdown, rendered below todo. */
	char *fleet_source;
	/* True when any fleet member is active and needs blink timer ticks. */
	bool fleet_blink;
	int fleet_rows;
	int fleet_cols;
	/* The panels of the tiles that overflowed the work pane, made for
	 * each frame, and whether one of those tiles runs. */
	char *work_source;
	bool work_blink;
	/* The calls drawn in blocks of the transcript while they run, and
	 * the rows the last frame left them: the page without the chrome. */
	struct ui_live *live;
	int live_room;
	/*
	 * The lines typed while a turn runs, as UI Markdown on top of the
	 * input area of the page, or NULL; the rows they take at @pending_cols.
	 */
	char *pending_source;
	size_t pending_count;
	int pending_rows;
	int pending_cols;
	/* The newest lines that fit the rows the page grants, or NULL. */
	char *pending_fit;
	/* The entry the todo panel was built from, to see it change. */
	unsigned long long todo_seq;	/* of the panels store */
	/* The rendered preview of the option under the cursor of a question. */
	struct ui_rendered preview;
	int note_nlines;
	char *note_input;
	fyai_event_ms_t next_frame_ms;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *fyai_ui_ctx(const struct fyai_ui *o)
{
	return o->ctx;
}

static void ui_act(struct fyai_ui *ui, const struct fytim_event *ev);
static void ui_tile_act(struct fyai_ui *ui, struct fytim_surface *sf,
			const char *id);
static const char *ui_control_sgr(struct fyai_ui *ui);
static const char *ui_edge(struct fyai_ui *ui, char *buf, size_t size);
static void ui_inline_keys_hold(struct fyai_ui *ui);
static void ui_popup_style(struct fyai_ui *ui);
static void ui_completion_configure(struct fyai_ctx *ctx);
static void ui_keys_configure(struct fyai_ctx *ctx);
static bool ui_tile_full(struct fyai_ui *ui);
static void ui_page_keys_clear(struct fyai_ui *ui);

/* The library mode that holds the keys of the cases of the page. */
#define UI_PAGE_MODE "page"
static bool ui_interrupt(struct fyai_ctx *ctx, bool quit);

/* Bands are tiles in the shared work pane. */
static struct fytim_workband *ui_band_open(struct fyai_ui *ui,
					   enum fyai_workpane_tile_kind kind,
					   int max_rows);
static void ui_band_close(struct fyai_ui *ui, struct fytim_workband **bandp);

static char *ui_indicator(struct fyai_ui *ui,
			  enum fymd_indicator_state state, size_t frame,
			  unsigned int *interval_msp)
{
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);

	return markdown_indicator_margin(ctx ? ctx->cfg : NULL,
					 ui->chrome_renderer, state, frame,
					 interval_msp);
}

char *fyai_ui_indicator(struct fyai_ctx *ctx, enum fyai_ui_mark mark,
			size_t frame, unsigned int *interval_msp)
{
	static const enum fymd_indicator_state states[] = {
		[FYAI_UI_MARK_RUNNING] = FYMD_INDICATOR_PENDING,
		[FYAI_UI_MARK_OK] = FYMD_INDICATOR_SUCCESS,
		[FYAI_UI_MARK_FAILED] = FYMD_INDICATOR_FAILURE,
	};
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	char margin[FYAI_GLYPH_MAX] = "";
	const char *glyph;

	if (!ui)
		return NULL;
	if (ui->chrome_renderer)
		return ui_indicator(ui, states[mark], frame, interval_msp);

	/* Plain tile chrome does not need a Markdown renderer. */
	if (interval_msp)
		*interval_msp = mark == FYAI_UI_MARK_RUNNING ? 500 : 0;
	switch (mark) {
	case FYAI_UI_MARK_RUNNING:
		glyph = frame & 1 ? markdown_glyph(ctx->cfg, "tool.pending.1", " ") :
				    markdown_glyph(ctx->cfg, "tool.pending", "●");
		break;
	case FYAI_UI_MARK_OK:
		glyph = markdown_glyph(ctx->cfg, "tool.ok", "●");
		break;
	case FYAI_UI_MARK_FAILED:
		glyph = markdown_glyph(ctx->cfg, "tool.fail", "×");
		break;
	default:
		glyph = " ";
		break;
	}
	markdown_gutter_mark("", glyph, "", markdown_gutter_cols(ctx->cfg),
			     margin, sizeof(margin));
	return strdup(margin);
}

int fyai_ui_append_shell_command(struct fyai_cfg *cfg,
				 struct fyai_buf *out,
				 const char *command)
{
	struct fyai_buf rendered = {};
	char mark[FYAI_GLYPH_MAX];
	size_t start;
	size_t rows;
	size_t i;
	int saved;
	int rc;

	/* Reserve the command marker columns. */
	markdown_tool_marker(cfg, mark, sizeof(mark));
	saved = fyai_width_reserve_begin(cfg, markdown_gutter_cols(cfg) +
					 FYAI_TOOL_MARKER_WIDTH);
	/* A command of many lines shows its first rows: the call is the
	 * description, the command is detail. */
	rc = fyai_render_fenced_head(cfg, command, strlen(command), "sh",
				     cfg->tool_command_lines > 0 ?
				     (size_t)cfg->tool_command_lines : 0,
				     &rendered);
	fyai_width_reserve_end(cfg, saved);
	if (rc)
		goto out;
	while (rendered.len && (rendered.data[rendered.len - 1] == '\n' ||
				rendered.data[rendered.len - 1] == '\r'))
		rendered.len--;
	if (out->len && out->data[out->len - 1] != '\n') {
		rc = fyai_buf_append(out, "\n");
		if (rc)
			goto out;
	}
	/* Align command continuation rows with the first row. */
	for (start = 0, rows = 0, i = 0; i <= rendered.len; i++) {
		if (i < rendered.len && rendered.data[i] != '\n')
			continue;
		rc = fyai_buf_append(out, markdown_gutter_blank(cfg));
		if (rc)
			goto out;
		rc = fyai_buf_append(out, rows ? FYAI_TOOL_MARKER_PAD :
						       mark);
		if (rc)
			goto out;
		rc = fyai_buf_reserve(out, out->len + i - start + 1);
		if (rc)
			goto out;
		memcpy(out->data + out->len, rendered.data + start, i - start);
		out->len += i - start;
		out->data[out->len] = '\0';
		rc = fyai_buf_append(out, "\n");
		if (rc)
			goto out;
		start = i + 1;
		rows++;
	}
out:
	free(rendered.data);
	return rc;
}

/* Render persistent band chrome and its committed transcript form. */
static int ui_inline_set(struct fyai_ui *ui, uintptr_t key, const char *head,
			 size_t hlen, const char *body, size_t blen,
			 int max_rows, bool commit, bool fenced);
/* A state mark: the glyph of this frame, the glyph of the first frame,
 * which sets its width, and its palette role. */
struct ui_mark {
	const char *glyph;
	const char *first;
	const char *role;
};

/* The longest UI Markdown of a mark. */
#define UI_MARK_MAX 160

/* A call drawn in a block of the transcript while it runs. */
struct ui_live {
	uintptr_t key;
	char *title;		/* UI Markdown */
	enum fyai_ui_mark mark;
	bool agent;
	bool collapsed;		/* it stands in a panel */
	char *last;		/* the last row it drew, plain */
	int head_rows;
	int rows;		/* the rows of its output */
	struct ui_live *next;
};

static void ui_live_forget(struct fyai_ui *ui, uintptr_t key);
static int ui_live_note(struct fyai_ui *ui, uintptr_t key, const char *title,
			enum fyai_ui_mark mark, bool agent);
static int ui_live_panel_add(struct fyai_ui *ui, bool agents,
			     struct fyai_panel_list *pl);

/* The text of the call that the shared band shows. */
static void ui_tool_text_free(struct fyai_ui *ui)
{
	free(ui->tool_title);
	ui->tool_title = NULL;
	free(ui->tool_command);
	ui->tool_command = NULL;
	free(ui->tool_error);
	ui->tool_error = NULL;
	memset(&ui->tool_meter, 0, sizeof(ui->tool_meter));
	free(ui->tool_body);
	ui->tool_body = NULL;
	ui->tool_body_len = 0;
}

static int ui_tool_render(struct fyai_ui *ui, const char *first_margin,
			  bool commit)
{
	struct fyai_buf head = {0};
	struct fyai_buf out = {0};
	const char *body, *title;
	size_t body_len;
	size_t title_len;
	int preview;
	int trc;
	int rc = -1;

	if (ui->tool_mode == UI_TOOL_IDLE)
		return 0;
	title = ui->tool_title && *ui->tool_title ? ui->tool_title : "tool";
	title_len = strlen(title);
	/* Render the failure mark and cause in the shared title row. */
	if (markdown_render_tool_head(fyai_ui_ctx(ui)->cfg, title, title_len,
			ui->tool_error, &ui->tool_meter,
			first_margin, markdown_gutter_blank(fyai_ui_ctx(ui)->cfg), &head))
		goto out;
	if (ui->tool_command &&
	    fyai_ui_append_shell_command(fyai_ui_ctx(ui)->cfg, &head, ui->tool_command))
		goto out;
	fyai_buf_trim(&head);
	if (ui->tool_mode == UI_TOOL_INLINE) {
		body = ui->tool_body;
		body_len = ui->tool_body_len;
		while (body_len && (*body == '\n' || *body == '\r')) {
			body++;
			body_len--;
		}
		preview = fyai_ui_ctx(ui)->cfg->tool_preview_lines;
		rc = ui_inline_set(ui, (uintptr_t)&ui->tool_band, head.data,
				   head.len, body, body_len,
				   preview > 0 ? preview : 1, commit, true);
		if (!rc && commit)
			fyai_flow_emitted(fyai_sink_flow(fyai_ui_ctx(ui)->out->sink),
					  FYAI_FLOW_TOOL_HEAD, true);
		goto out;
	}
	if (fytim_workband_set_top(ui->tool_band,
				   head.len ? head.data : NULL) != FYTIM_OK)
		goto out;
	body = ui->tool_body;
	body_len = ui->tool_body_len;
	/* Remove the renderer's leading row below separate chrome. */
	while (body_len && (*body == '\n' || *body == '\r')) {
		body++;
		body_len--;
	}
	preview = fyai_ui_ctx(ui)->cfg->tool_preview_lines;
	(void)fytim_workband_set_max_rows(ui->tool_band,
					  preview > 0 ? preview : 1);
	if (fytim_workband_set(ui->tool_band, body, body_len) != FYTIM_OK)
		goto out;
	if (!commit) {
		rc = 0;
		goto out;
	}
	if (fyai_buf_reserve(&out, head.len + body_len + 3))
		goto out;
	memcpy(out.data, head.data, head.len);
	out.len = head.len;
	if (body_len) {
		out.data[out.len++] = '\n';
		memcpy(out.data + out.len, body, body_len);
		out.len += body_len;
	}
	out.data[out.len] = '\0';
	fyai_buf_trim(&out);
	/* The separation above the band was drawn when it opened. */
	trc = fytim_workband_set_commit(ui->tool_band, out.data, out.len);
	if (fyai_ui_ctx(ui))
		fyai_flow_observe(fyai_sink_flow(fyai_ui_ctx(ui)->out->sink), out.data,
				  out.len);
	fyai_error_check(fyai_ui_ctx(ui), trc == FYTIM_OK, out,
			 "could not commit a tool row");
	if (fyai_ui_ctx(ui))
		fyai_flow_emitted(fyai_sink_flow(fyai_ui_ctx(ui)->out->sink),
				  FYAI_FLOW_TOOL_HEAD, true);
	rc = 0;
out:
	free(head.data);
	free(out.data);
	return rc;
}

/*
 * Return the pending-indicator glyph for animation @frame; borrowed from
 * chrome_renderer or theme configuration.
 */
static const char *ui_indicator_glyph(struct fyai_ui *ui, size_t frame)
{
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	const char *glyph, *on, *off;
	unsigned int interval_ms;

	if (ui->chrome_renderer &&
	    !fymd_renderer_get_indicator(ui->chrome_renderer,
					 FYMD_INDICATOR_PENDING, frame, &glyph,
					 &on, &off, &interval_ms))
		return glyph;
	return frame & 1 ? markdown_glyph(ctx->cfg, "tool.pending.1", " ") :
			   markdown_glyph(ctx->cfg, "tool.pending", "\u25cf");
}

/* The glyph of the indicator @state of the theme at @frame. */
static const char *ui_indicator_frame(struct fyai_ui *ui,
				      enum fymd_indicator_state state,
				      size_t frame)
{
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	const char *glyph, *on, *off;
	unsigned int interval_ms;

	if (ui->chrome_renderer &&
	    !fymd_renderer_get_indicator(ui->chrome_renderer, state, frame,
					 &glyph, &on, &off, &interval_ms))
		return glyph;
	if (state == FYMD_INDICATOR_PENDING)
		return ui_indicator_glyph(ui, frame);
	return markdown_glyph(ctx->cfg, state == FYMD_INDICATOR_SUCCESS ?
			      "tool.ok" : "tool.fail", "\u25cf");
}

/*
 * The UI Markdown of the marks of @spec in @buf, each its glyph in its
 * palette role in the gutter, as the head of a call has it: the gutter of
 * the theme, or the widest first frame and a blank. A blank frame of a blink
 * keeps its columns, and the text after a mark does not move. *@colsp gets
 * the columns of a mark, and @blank an empty gutter as wide.
 */
static int ui_marks_markup(struct fyai_ui *ui, const struct ui_mark *spec,
			   size_t n, char (*buf)[UI_MARK_MAX],
			   const char **marks, char *blank, int *colsp)
{
	const char *glyph;
	int width = 1, w, pad, len;
	size_t i;
	char *esc;

	for (i = 0; i < n; i++) {
		w = spec[i].first ? (int)fymd_str_width(spec[i].first,
						strlen(spec[i].first)) : 0;
		if (w > width)
			width = w;
	}
	width++;
	w = markdown_gutter_cols(fyai_ui_ctx(ui)->cfg);
	if (w > width)
		width = w;
	*colsp = width;
	len = snprintf(blank, UI_MARK_MAX, "<fy-space n=\"%d\"/>", width);
	if (len < 0 || len >= UI_MARK_MAX)
		return -1;
	for (i = 0; i < n; i++) {
		glyph = spec[i].glyph;
		if (glyph && !glyph[strspn(glyph, " ")])
			glyph = NULL;
		pad = width - (glyph ? (int)fymd_str_width(glyph,
						strlen(glyph)) : 0);
		esc = markdown_ui_escape(glyph ? glyph : "");
		if (!esc)
			return -1;
		if (pad > 0)
			len = snprintf(buf[i], UI_MARK_MAX,
				       "<fy-role name=\"%s\">%s</fy-role>"
				       "<fy-space n=\"%d\"/>",
				       spec[i].role, esc, pad);
		else
			len = snprintf(buf[i], UI_MARK_MAX,
				       "<fy-role name=\"%s\">%s</fy-role>",
				       spec[i].role, esc);
		free(esc);
		if (len < 0 || len >= UI_MARK_MAX)
			return -1;
		marks[i] = buf[i];
	}
	return 0;
}

/* Rebuild cached fleet panel Markdown from the UI panels store. */
static void ui_fleet_rebuild(struct fyai_ui *ui)
{
	static const struct {
		const char *glyph;	/* NULL for the indicator of a call */
		const char *fallback;
		const char *role;
	} states[] = {
		[FYAI_FLEET_MARK_RUNNING] = { NULL, NULL, "tool.pending" },
		[FYAI_FLEET_MARK_WAITING] = { "fleet.waiting", "\u25c6",
					      "fleet.waiting" },
		[FYAI_FLEET_MARK_IDLE] = { "fleet.idle", "\u00b7",
					   "fleet.idle" },
		[FYAI_FLEET_MARK_ENDED] = { "fleet.ended", "\u2013",
					    "fleet.ended" },
	};
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	struct ui_mark spec[ARRAY_SIZE(states)];
	char mark[ARRAY_SIZE(states)][UI_MARK_MAX], blank[UI_MARK_MAX];
	const char *marks[ARRAY_SIZE(states)];
	size_t frame, i;
	int mark_cols;

	free(ui->fleet_source);
	ui->fleet_source = NULL;
	ui->fleet_rows = 0;
	ui->fleet_cols = 0;
	/* A running member blinks as a call does; the other states take the
	 * glyphs of the theme. */
	frame = (size_t)(ui->activity_phase < 0 ? 0 : ui->activity_phase);
	for (i = 0; i < ARRAY_SIZE(states); i++) {
		spec[i].role = states[i].role;
		if (!states[i].glyph) {
			spec[i].glyph = ui_indicator_frame(ui,
					FYMD_INDICATOR_PENDING, frame);
			spec[i].first = ui_indicator_frame(ui,
					FYMD_INDICATOR_PENDING, 0);
			continue;
		}
		spec[i].glyph = markdown_glyph(ctx->cfg, states[i].glyph,
					       states[i].fallback);
		spec[i].first = spec[i].glyph;
	}
	if (ui_marks_markup(ui, spec, ARRAY_SIZE(states), mark, marks, blank,
			    &mark_cols)) {
		fyai_warning(ctx, "fleet: cannot draw the marks of the members");
		return;
	}
	ui->fleet_source = fyai_fleet_panel_source(fy_get(
		fyai_uimodel_get(ctx, FYAI_UI_PANELS), "fleet", fy_invalid),
		marks, blank, &ui->fleet_blink);
	if (ui->fleet_blink && !ui->activity_interval_ms)
		ui->activity_interval_ms = 500;
}

/*
 * The role of a mark: the first of @names that the palette defines, so a
 * theme that has no todo roles draws the marks in the roles of a call and a
 * fleet member.
 */
static const char *ui_role_first(const struct fyai_cfg *cfg,
				 const char *const *names)
{
	const char *on;
	size_t i;

	for (i = 0; names[i + 1]; i++) {
		/* A role the palette does not define has an empty escape. */
		on = cfg->palette ? fypal_ctx_on(cfg->palette, names[i]) : NULL;
		if (on && *on)
			return names[i];
	}
	return names[i];
}

/* Rebuild the cached todo panel Markdown from the UI panels store. */
static void ui_todo_rebuild(struct fyai_ui *ui)
{
	static const char *const roles[FYAI_TODO_MARK_COUNT][3] = {
		[FYAI_TODO_MARK_OPEN] = { "todo.open", "text.dim", NULL },
		[FYAI_TODO_MARK_PROGRESS] = { "todo.progress", "tool.pending",
					      NULL },
		[FYAI_TODO_MARK_DONE] = { "todo.done", "tool.ok", NULL },
		[FYAI_TODO_MARK_CANCELLED] = { "todo.cancelled", "fleet.ended",
					       NULL },
	};
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	struct ui_mark spec[FYAI_TODO_MARK_COUNT];
	char mark[FYAI_TODO_MARK_COUNT][UI_MARK_MAX], blank[UI_MARK_MAX];
	const char *marks[FYAI_TODO_MARK_COUNT];
	size_t i;
	int mark_cols;

	free(ui->todo_source);
	ui->todo_source = NULL;
	ui->todo_rows = 0;
	ui->todo_cols = 0;
	for (i = 0; i < FYAI_TODO_MARK_COUNT; i++) {
		spec[i].glyph = fyai_todo_glyph(ctx->cfg, i);
		spec[i].first = spec[i].glyph;
		spec[i].role = ui_role_first(ctx->cfg, roles[i]);
	}
	if (ui_marks_markup(ui, spec, FYAI_TODO_MARK_COUNT, mark, marks, blank,
			    &mark_cols)) {
		fyai_warning(ctx, "todo: cannot draw the marks of the list");
		return;
	}
	ui->todo_source = fyai_todo_panel_source(fy_get(
		fyai_uimodel_get(ctx, FYAI_UI_PANELS), "todo", fy_seq_empty),
		marks);
}

static int ui_activity_refresh(struct fyai_ui *ui)
{
	struct timespec ts;
	unsigned int interval_ms = 500;
	long long busy_s;
	int phase;
	char *activity;
	int rc = -1;

	if (!ui->busy && ui->tool_mode == UI_TOOL_IDLE && !ui->fleet_blink &&
	    !ui->work_blink)
		return 0;
	if (clock_gettime(CLOCK_MONOTONIC, &ts))
		return -1;
	fyai_uidraw_animate(fyai_ui_ctx(ui), fyai_event_now_ms());
	activity = fyai_ui_indicator(fyai_ui_ctx(ui), FYAI_UI_MARK_RUNNING, 0,
				     &interval_ms);
	if (!activity)
		return -1;
	free(activity);
	if (!interval_ms)
		interval_ms = 500;
	ui->activity_interval_ms = interval_ms;
	if (ui->busy && ui->activity_interval_ms > 1000)
		ui->activity_interval_ms = 1000;
	phase = (int)(((uint64_t)ts.tv_sec * 1000 +
		       (uint64_t)ts.tv_nsec / 1000000) / interval_ms);
	/* The busy counter advances each second, also with a slow indicator. */
	busy_s = ui->busy ?
		(long long)(fyai_event_now_ms() - ui->busy_since_ms) / 1000 : -1;
	if (phase == ui->activity_phase && busy_s == ui->busy_shown_s)
		return 0;
	ui->activity_phase = phase;
	ui->busy_shown_s = busy_s;
	if (ui->fleet_blink) {
		ui_fleet_rebuild(ui);
		ui->frame_pending = true;
	}
	if (ui->work_blink)
		ui->frame_pending = true;
	/*
	 * Host-side blinking is intentional. SGR blink is inconsistently
	 * implemented by terminals. The invocation itself is the work-band
	 * header, so only its leading activity cell changes. General turn
	 * activity uses a fixed-width slot in the existing status line.
	 */
	activity = fyai_ui_indicator(fyai_ui_ctx(ui), FYAI_UI_MARK_RUNNING,
				     (size_t)phase, NULL);
	if (!activity)
		return -1;
	if (ui->tool_mode != UI_TOOL_IDLE &&
	    ui_tool_render(ui, activity, false))
		goto out;
	rc = 0;
out:
	free(activity);
	return rc;
}

/*
 * The waiting lines for the page: a dot, **pending** and the count of all
 * the lines, then each line from the @skip-th under it after a small arrow.
 *
 * The page needs the "\" hard break between the rows, which
 * page_append_text() removes together with the line breaks and the SGR of a
 * text. The text of a line is the user's, thus fyai_prompt_literal() escapes
 * every ASCII punctuation character of it: no Markdown construct and no fy-*
 * tag of the line is acted on. The tags around it are fyai's own.
 *
 * The page draws the lines itself, on top of the input area. A notice tile,
 * which the band stack uses for the same lines, is moved aside by a side
 * column, and the lines belong to the input area.
 */
static char *ui_pending_source(const struct fyai_ui *ui, size_t count,
			       size_t skip)
{
	struct fyai_buf out = {};
	const struct ui_line *line;
	char *literal;
	size_t i = 0;
	int rc;

	rc = fyai_buf_append(&out, fy_sprintfa(
		"<fy-role name=\"chrome\">\u25cf</fy-role> **pending** (%zu)",
		count));
	for (line = ui->head; !rc && line; line = line->next, i++) {
		if (i < skip)
			continue;
		literal = fyai_prompt_literal(line->text);
		rc = !literal ||
		     fyai_buf_append(&out,
				"\\\n<fy-space n=\"2\"/>\u203a ") ||
		     fyai_buf_append(&out, literal);
		free(literal);
	}
	if (rc) {
		free(out.data);
		return NULL;
	}
	return out.data;
}

static void ui_pending_refresh(struct fyai_ui *ui)
{
	static const char line_prefix[] = "\n  › ";
	struct ui_line *line;
	const char *mark;
	const char *off;
	const char *header;
	char *buf, *p, *source;
	size_t len = 0, text_len, count = 0;

	for (line = ui->head; line; line = line->next) {
		text_len = strlen(line->text);
		if (text_len > SIZE_MAX - len - (sizeof(line_prefix) - 1))
			return;
		len += sizeof(line_prefix) - 1 + text_len;
		count++;
	}
	/* The page draws the lines on top of the input area. */
	if (ui->page) {
		source = count ? ui_pending_source(ui, count, 0) : NULL;
		if (count && !source)
			fyai_warning(fyai_ui_ctx(ui), "cannot show the pending lines");
		ui_band_close(ui, &ui->pending_band);
		/* A take of a line that changes nothing needs no frame. */
		if (source && ui->pending_source &&
		    !strcmp(source, ui->pending_source)) {
			free(source);
			return;
		}
		if (!source && !ui->pending_source)
			return;
		free(ui->pending_source);
		ui->pending_source = source;
		ui->pending_count = source ? count : 0;
		ui->pending_cols = 0;
		ui->frame_pending = true;
		return;
	}
	if (!count) {
		ui_band_close(ui, &ui->pending_band);
		return;
	}
	if (!ui->pending_band) {
		ui->pending_band = ui_band_open(ui, FYAI_WORKPANE_TILE_NOTICE,
						5);
		if (!ui->pending_band) return;
	}
	mark = markdown_role_on(fyai_ui_ctx(ui) ? fyai_ui_ctx(ui)->cfg : NULL, "chrome",
				"\033[36m");
	off = markdown_role_off(fyai_ui_ctx(ui) ? fyai_ui_ctx(ui)->cfg : NULL, "chrome",
				 "\033[0m");
	header = fy_sprintfa("\n%s●%s \033[1mpending\033[0m (%zu)",
			    mark, off, count);
	if (strlen(header) > SIZE_MAX - len - 1)
		return;
	len += strlen(header);
	buf = malloc(len + 1);
	if (!buf) return;
	p = buf;
	memcpy(p, header, strlen(header));
	p += strlen(header);
	for (line = ui->head; line; line = line->next) {
		memcpy(p, line_prefix, sizeof(line_prefix) - 1);
		p += sizeof(line_prefix) - 1;
		text_len = strlen(line->text);
		memcpy(p, line->text, text_len);
		p += text_len;
	}
	*p = '\0';
	(void)fytim_workband_set(ui->pending_band, buf, len);
	free(buf);
}

static int spool_open(struct ui_spool *s, int target)
{
	const char *directory = getenv("TMPDIR");
	char path[PATH_MAX];
	int writer = -1, length;

	memset(s, 0, sizeof(*s));
	s->saved = s->reader = -1;
	/* A view makes TMPDIR the one directory that a session can write. */
	length = snprintf(path, sizeof(path), "%s/fyai-ui-XXXXXX",
			  directory && *directory ? directory : "/tmp");
	if (length < 0 || (size_t)length >= sizeof(path)) {
		errno = ENAMETOOLONG;
		return -1;
	}
	writer = mkstemp(path);
	if (writer < 0)
		return -1;
	s->reader = open(path, O_RDONLY | O_CLOEXEC);
	unlink(path);
	if (s->reader < 0)
		goto fail;
	s->saved = dup(target);
	if (s->saved < 0 || dup2(writer, target) < 0)
		goto fail;
	close(writer);
	return 0;
fail:
	if (writer >= 0) close(writer);
	if (s->reader >= 0) close(s->reader);
	if (s->saved >= 0) close(s->saved);
	s->saved = s->reader = -1;
	return -1;
}

static void spool_restore(struct ui_spool *s, int target)
{
	if (s->saved >= 0) {
		fflush(target == STDOUT_FILENO ? stdout : stderr);
		(void)dup2(s->saved, target);
		close(s->saved);
	}
	if (s->reader >= 0) close(s->reader);
	s->saved = s->reader = -1;
}

/*
 * Draw the separation before @unit into the scrollback and record it. Every
 * path that commits presented bytes uses it.
 */
/* The rows of a result that stand above the status rather than in a popup. */
#define UI_NOTE_ROWS 2

static void ui_note_clear(struct fyai_ui *ui)
{
	int i;

	for (i = 0; i < ui->note_nlines; i++) {
		free(ui->note[i]);
		ui->note[i] = NULL;
	}
	ui->note_nlines = 0;
	free(ui->note_input);
	ui->note_input = NULL;
	ui->frame_pending = true;
}

/*
 * Bound the rows that UI Markdown of the chrome, a todo or a pending source,
 * can wrap to at @cols columns.
 */
static int ui_markup_rows(const char *text, int cols)
{
	int rows = 0;
	const char *line, *end;
	int width, available;

	if (!text || !*text)
		return 0;
	available = cols > 5 ? cols - 4 : 1;
	for (line = text; *line; line = *end ? end + 1 : end) {
		end = strchr(line, '\n');
		if (!end)
			end = line + strlen(line);
		width = fymd_str_width(line, (size_t)(end - line));
		if (width < 0)
			width = (int)(end - line);
		rows += width > 0 ? (width + available - 1) / available : 1;
	}
	return rows;
}

/* The rows of the compact log under its heading, at most. */
#define UI_LOG_ROWS 8

/* Whether the popup covers the page. */
static bool ui_popup_open(const struct fyai_ui *ui)
{
	return ui->popup && ui->popup_state == UI_POPUP_FULL;
}

/* Whether the compact log stands above the status. */
static bool ui_popup_compact(const struct fyai_ui *ui)
{
	return ui->popup && ui->popup_state == UI_POPUP_COMPACT;
}

/* The results kept by the log of the session; the oldest go first. */
#define UI_LOG_MAX 200

struct ui_log_entry {
	enum fyai_error_type level;
	char *heading, *text;
};

static void ui_log_entry_free(struct ui_log_entry *e)
{
	free(e->heading);
	free(e->text);
}

/* The name of a level in the title of the popup. */
static const char *ui_log_level_name(enum fyai_error_type level)
{
	switch (level) {
	case FYAIET_ERROR:
		return "errors";
	case FYAIET_WARNING:
		return "warnings and errors";
	case FYAIET_NOTICE:
		return "notices, warnings and errors";
	default:
		return "all";
	}
}

/* The entries of the log at @min or above. */
static int ui_log_count(const struct fyai_ui *ui, enum fyai_error_type min)
{
	int i, n = 0;

	for (i = 0; i < ui->nlog; i++)
		n += ui->log[i].level >= min;
	return n;
}

/* The highest level of the entries at the filter or above; INFO for none. */
static enum fyai_error_type ui_log_worst(const struct fyai_ui *ui)
{
	enum fyai_error_type worst = FYAIET_INFO;
	int i;

	for (i = 0; i < ui->nlog; i++)
		if (ui->log[i].level >= ui->log_min && ui->log[i].level > worst)
			worst = ui->log[i].level;
	return worst;
}

/* Drop the log and the popup that shows it. */
static void ui_popup_close(struct fyai_ui *ui)
{
	int i;

	for (i = 0; i < ui->nlog; i++)
		ui_log_entry_free(&ui->log[i]);
	free(ui->log);
	ui->log = NULL;
	ui->nlog = 0;
	if (ui->popup) {
		fyai_transcript_view_destroy(ui->popup);
		ui->popup = NULL;
	}
	free(ui->popup_title);
	ui->popup_title = NULL;
	ui->popup_state = UI_POPUP_HIDDEN;
	ui->frame_pending = true;
}

static void ui_log_rebuild(struct fyai_ui *ui);

/* Take the popup to @state; the log stays for the indicator to show again. */
static void ui_popup_set(struct fyai_ui *ui, enum ui_popup_state state)
{
	if (ui->popup_state == state)
		return;
	ui->popup_state = state;
	/* The newest entry shows from its heading at the new size. */
	ui->popup_rows = 0;
	if (ui->popup && state != UI_POPUP_HIDDEN)
		ui_log_rebuild(ui);
	ui->frame_pending = true;
}

/*
 * Make the popup again from the entries of the log at the filter or above.
 * The newest entry shows from its heading.
 */
static void ui_log_rebuild(struct fyai_ui *ui)
{
	struct fyai_transcript_view *view;
	struct ui_log_entry *e;
	size_t before = 0, after = 0;
	char *title;
	int i, height;

	view = fyai_transcript_view_create();
	if (!view)
		goto err;
	for (i = 0; i < ui->nlog; i++) {
		e = &ui->log[i];
		if (e->level < ui->log_min)
			continue;
		before = fyai_transcript_view_rows(view);
		if (fyai_transcript_view_append_live(view, e->heading,
						     strlen(e->heading)) ||
		    fyai_transcript_view_append_live(view, "\n", 1) ||
		    fyai_transcript_view_append_live(view, e->text,
						     strlen(e->text)) ||
		    (*e->text && e->text[strlen(e->text) - 1] != '\n' &&
		     fyai_transcript_view_append_live(view, "\n", 1)))
			goto err_view;
	}
	after = fyai_transcript_view_rows(view);
	if (asprintf(&title, "log \xc2\xb7 %s \xc2\xb7 %d",
		     ui_log_level_name(ui->log_min),
		     ui_log_count(ui, ui->log_min)) < 0)
		goto err_view;
	fyai_transcript_view_destroy(ui->popup);
	ui->popup = view;
	free(ui->popup_title);
	ui->popup_title = title;
	height = ui->popup_rows > 0 ? ui->popup_rows :
		 ui->popup_state == UI_POPUP_COMPACT ? UI_LOG_ROWS :
		 ui->render_rows > 1 ? ui->render_rows - 1 : 23;
	fyai_transcript_view_scroll(view, INT_MIN / 2, height);
	if (after - before > (size_t)height)
		fyai_transcript_view_scroll(view,
					    (int)(after - before) - height, height);
	ui->frame_pending = true;
	return;

err_view:
	fyai_transcript_view_destroy(view);
err:
	fyai_warning(fyai_ui_ctx(ui), "cannot show the log of the session");
}

/* The rows of @text of @len bytes, a last row without a newline included. */
static int ui_text_rows(const char *text, size_t len)
{
	int rows = 0;
	size_t i;

	for (i = 0; i < len; i++)
		if (text[i] == '\n')
			rows++;
	return rows + (len && text[len - 1] != '\n');
}

/* Show a result of @rows rows above the status, the first under @heading. */
static void ui_note_set(struct fyai_ui *ui, const char *heading,
			const char *text, size_t len, int rows)
{
	const char *line = text, *nl, *input;
	int i;

	ui_note_clear(ui);
	for (i = 0; i < rows && i < UI_NOTE_ROWS; i++) {
		nl = memchr(line, '\n', len - (size_t)(line - text));
		if (!nl)
			nl = text + len;
		if (asprintf(&ui->note[i], "%s%s%.*s", i ? "" : heading,
			     i ? "" : "  ", (int)(nl - line), line) < 0) {
			ui->note[i] = NULL;
			fyai_warning(fyai_ui_ctx(ui), "cannot show the result");
			break;
		}
		ui->note_nlines = i + 1;
		if (nl == text + len)
			break;
		line = nl + 1;
	}
	input = fytim_input(ui->ft);
	ui->note_input = strdup(input ? input : "");
	if (!ui->note_input)
		ui_note_clear(ui);
}

/* Whether the row of @len bytes at @row reports an error. */
static bool ui_log_row_is_error(const char *row, size_t len)
{
	const char *e, *w;
	char *copy = strndup(row, len);
	bool error;

	if (!copy)
		return false;
	e = strstr(copy, "error:");
	w = strstr(copy, "warning:");
	error = e && (!w || e < w);
	free(copy);
	return error;
}

/*
 * The text of an entry of the log with the rows that report an error first.
 * The compact log shows the first rows of the newest entry, and the cause of
 * a failure must not stand below the warnings that came before it.
 */
static char *ui_log_errors_first(const char *text, size_t len)
{
	size_t start, end, n = 0;
	char *out;
	int pass;

	out = malloc(len + 1);
	if (!out)
		return NULL;
	for (pass = 0; pass < 2; pass++) {
		for (start = 0; start < len; start = end) {
			for (end = start; end < len && text[end] != '\n'; )
				end++;
			if (end < len)
				end++;
			if (ui_log_row_is_error(text + start, end - start) ==
			    (pass == 0)) {
				memcpy(out + n, text + start, end - start);
				n += end - start;
			}
		}
	}
	out[n] = '\0';
	return out;
}

/*
 * Keep a result of a fullscreen session in the log. A short result at the
 * filter or above also stands above the status while the popup is hidden; a
 * long one opens the popup, which shows the log from the new entry.
 */
static void ui_popup_append(struct fyai_ui *ui, enum fyai_error_type level,
			    const char *heading, const char *text, size_t len)
{
	struct ui_log_entry *grown, e;
	int rows = ui_text_rows(text, len);
	bool shown = level >= ui->log_min;

	e.level = level;
	e.heading = strdup(heading);
	e.text = level == FYAIET_ERROR ? ui_log_errors_first(text, len) :
		 strndup(text, len);
	if (!e.heading || !e.text) {
		ui_log_entry_free(&e);
		fyai_warning(fyai_ui_ctx(ui), "cannot keep the result in the log");
		return;
	}
	if (ui->nlog == UI_LOG_MAX) {
		ui_log_entry_free(&ui->log[0]);
		memmove(ui->log, ui->log + 1,
			(size_t)(ui->nlog - 1) * sizeof(*ui->log));
		ui->nlog--;
	}
	grown = realloc(ui->log, (size_t)(ui->nlog + 1) * sizeof(*ui->log));
	if (!grown) {
		ui_log_entry_free(&e);
		fyai_warning(fyai_ui_ctx(ui), "cannot keep the result in the log");
		return;
	}
	ui->log = grown;
	ui->log[ui->nlog++] = e;
	if (ui->popup_state == UI_POPUP_HIDDEN && rows <= UI_NOTE_ROWS)
		ui_note_set(ui, heading, text, len, rows);
	else
		ui_note_clear(ui);
	/* A long result opens the log small; the user expands it. */
	if (shown && rows > UI_NOTE_ROWS && ui->popup_state == UI_POPUP_HIDDEN)
		ui_popup_set(ui, UI_POPUP_COMPACT);
	ui_log_rebuild(ui);
	fyai_ui_panel_update(fyai_ui_ctx(ui));
}

/* Present rendered rows to the transcript view. */
static void ui_rearm(struct fyai_ui *ui);

/* Max clipboard read size when media/paste_fit downscales oversized images. */
#define UI_CLIP_FIT_MAX (32LL * 1024 * 1024)

/* Drop the blocks that wait for their rows. */
static void ui_blocks_leave(struct fyai_ui *ui)
{
	size_t i;

	for (i = 0; i < ui->nleaving; i++)
		fyai_transcript_view_block_drop(ui->view,
						ui->leaving[i]);
	if (ui->nleaving)
		ui->frame_pending = true;
	ui->nleaving = 0;
}

/* The block of @key no longer waits: it is live again, or it goes now. */
static void ui_block_stays(struct fyai_ui *ui, uintptr_t key)
{
	size_t i;

	for (i = 0; i < ui->nleaving; i++)
		if (ui->leaving[i] == key) {
			ui->leaving[i] = ui->leaving[--ui->nleaving];
			return;
		}
}

static int ui_present(struct fyai_ui *ui, const char *buf, size_t len)
{
	/* The rows that take the place of the blocks that ended. */
	ui_blocks_leave(ui);
	if (fyai_transcript_view_append_live(ui->view, buf, len))
		return -1;
	/* The armed timer may be the slow activity one: take the frame
	 * deadline into it. */
	ui->frame_pending = true;
	ui_rearm(ui);
	return 0;
}

/* Commit a band: its rows join the transcript view. */
static void ui_band_commit(struct fyai_ui *ui, struct fytim_workband *band)
{
	const char *parts[3];
	int lines = 0;
	size_t i, len;

	parts[0] = fytim_workband_top(band);
	parts[1] = fytim_workband_content(band, &lines);
	parts[2] = fytim_workband_bottom(band);
	for (i = 0; i < 3; i++) {
		len = parts[i] ? strlen(parts[i]) : 0;
		if (!len)
			continue;
		(void)ui_present(ui, parts[i], len);
		if (parts[i][len - 1] != '\n')
			(void)ui_present(ui, "\n", 1);
	}
	fytim_workband_destroy(band);
}

static int ui_flow_fence(struct fyai_ctx *ctx, enum fyai_flow_unit unit)
{
	struct fyai_flow_sep sep;
	struct fyai_flow *flow;
	unsigned i;

	if (!ctx || !ctx->screen->ui)
		return 0;
	flow = fyai_sink_flow(ctx->out->sink);
	if (!flow)
		return 0;
	sep = fyai_flow_before(flow, unit);
	fyai_flowfence_trace(ctx, "prev=%s next=%s rows=%u blank=%u",
			     fyai_flow_unit_name(flow->prev),
			     fyai_flow_unit_name(unit), sep.rows,
			     flow->blank_rows);
	if (sep.markdown &&
	    (ui_present(ctx->screen->ui, sep.markdown, strlen(sep.markdown)) ||
	     ui_present(ctx->screen->ui, "\n", 1)))
		return -1;
	for (i = 0; i < sep.rows; i++)
		if (ui_present(ctx->screen->ui, "\n", 1))
			return -1;
	fyai_flow_emitted(flow, unit, true);
	return 0;
}

static void spool_drain(struct fyai_ui *ui, struct ui_spool *s)
{
	struct fyai_buf out = {0};
	char buf[4096];
	ssize_t n;

	if (s->reader < 0) return;
	while ((n = pread(s->reader, buf, sizeof(buf), s->off)) > 0) {
		if (fyai_buf_reserve(&out, out.len + (size_t)n + 1))
			break;
		memcpy(out.data + out.len, buf, (size_t)n);
		out.len += (size_t)n;
		out.data[out.len] = '\0';
		s->off += n;
	}
	if (out.len) {
		/* Spooled bytes continue the current unit and take no separation. */
		(void)ui_present(ui, out.data, out.len);
		if (s == &ui->err && !ui->busy &&
		    fyai_buf_append_data(&ui->held, out.data, out.len))
			fyai_warning(fyai_ui_ctx(ui), "could not keep a status line");
		fyai_flow_observe(fyai_sink_flow(fyai_ui_ctx(ui) ? fyai_ui_ctx(ui)->out->sink : NULL),
				  out.data, out.len);
	}
	free(out.data);
}

static void spool_capture(struct ui_spool *s, off_t start,
			  struct fyai_buf *out)
{
	char buf[4096];
	ssize_t n;

	if (s->reader < 0)
		return;
	while ((n = pread(s->reader, buf, sizeof(buf), start)) > 0) {
		if (fyai_buf_reserve(out, out->len + (size_t)n + 1))
			break;
		memcpy(out->data + out->len, buf, (size_t)n);
		out->len += (size_t)n;
		out->data[out->len] = '\0';
		start += n;
	}
	s->off = start;
}

void fyai_ui_echo_mark(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (ui && ui->view)
		fyai_transcript_view_echo_mark(ui->view);
}

void fyai_ui_drain_output(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	if (!ui) return;
	fflush(stdout); fflush(stderr);
	spool_drain(ui, &ui->out);
	spool_drain(ui, &ui->err);
}

void fyai_ui_held_add(struct fyai_ctx *ctx, const char *text, size_t len)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (!ui || !len)
		return;
	ui->held_shown = false;
	if (fyai_buf_append_data(&ui->held, text, len) ||
	    (text[len - 1] != '\n' && fyai_buf_append_data(&ui->held, "\n", 1)))
		fyai_warning(ctx, "could not keep the output of a command");
}

void fyai_ui_held_drop(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (!ui)
		return;
	ui->held.len = 0;
	ui->held_shown = false;
}

void fyai_ui_held_replay(struct fyai_ctx *ctx, bool wiped)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	/*
	 * With nothing held, the next frame takes the head as it does for
	 * any turn.
	 */
	if (!ui || !ui->held.len)
		return;
	/*
	 * Stored turns that replaced the live rows again wiped it: it is shown
	 * again, and kept for the next one.
	 */
	if (wiped)
		ui->held_shown = false;
	if (ui->held_shown)
		return;
	fyai_ui_drain_output(ctx);
	/* The stored turns replace the live rows now, not on the next frame. */
	if (fyai_transcript_view_refresh(ctx, ui->view,
			ctx->cfg->render_width > 0 ? ctx->cfg->render_width :
			ui->render_cols, ui->view_rows))
		fyai_warning(ctx, "could not refresh the transcript for the status");
	/* Rows that stayed, as while a command waits for its turn, are shown. */
	if (fyai_transcript_view_live_mark(ui->view) != 0)
		return;
	ui->held_shown = true;
	(void)ui_flow_fence(ctx, FYAI_FLOW_NOTICE);
	if (ui_present(ui, ui->held.data, ui->held.len))
		fyai_warning(ctx, "could not draw the status again");
}

/* The rows from @mark were made from @md: a change of width makes them
 * again. */
static void ui_source_live(struct fyai_ui *ui, size_t mark, const char *md,
			   bool trim)
{
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);

	if (!md)
		return;
	if (fyai_transcript_view_source_live(ui->view, mark, md,
			markdown_effective_width(ctx->cfg), trim))
		fyai_warning(ctx, "cannot keep the source of the transcript rows");
}

static int ui_present_input(struct fyai_ctx *ctx, const char *buf, size_t len,
			    const char *md)
{
	struct fyai_ui *ui;
	size_t mark;
	int rc;

	if (!fyai_ui_active(ctx))
		return -1;
	if (!len)
		return 0;
	ui = ctx->screen->ui;
	if (ui->capture) {
		rc = fyai_buf_append_data(&ui->pane_out, buf, len);
		fyai_error_check(ctx, !rc, err_out,
				 "could not keep the output of a command");
		return 0;
	}
	/* A stray writer spooled its bytes before these. */
	fflush(stdout);
	fflush(stderr);
	spool_drain(ui, &ui->out);
	spool_drain(ui, &ui->err);
	mark = fyai_transcript_view_live_mark(ui->view);
	rc = ui_present(ui, buf, len);
	fyai_error_check(ctx, !rc, err_out, "could not present output");
	ui_source_live(ui, mark, md, false);
	return 0;

err_out:
	return -1;
}

int fyai_ui_present(struct fyai_ctx *ctx, const char *buf, size_t len)
{
	return ui_present_input(ctx, buf, len, NULL);
}

int fyai_ui_present_markdown(struct fyai_ctx *ctx, const char *buf,
			     size_t len, const char *md)
{
	return ui_present_input(ctx, buf, len, md);
}

static void ui_queue(struct fyai_ui *ui, const char *text)
{
	struct ui_line *line = calloc(1, sizeof(*line));
	if (!line) return;
	line->text = strdup(text ? text : "");
	if (!line->text) { free(line); return; }
	if (ui->recalled) {
		line->next = ui->head;
		ui->head = line;
		if (!line->next)
			ui->tail = &line->next;
		ui->recalled = false;
	} else {
		*ui->tail = line;
		ui->tail = &line->next;
	}
	ui->ready = true;
	if (ui->busy)
		ui_pending_refresh(ui);
}

static bool ui_line_blank(const char *text)
{
	return !text || strspn(text, " \t\r\n") == strlen(text);
}

static void ui_recall_pending(struct fyai_ui *ui)
{
	struct ui_line *line;

	if (!ui || ui->recalled || !ui->head)
		return;
	line = ui->head;
	ui->head = line->next;
	if (!ui->head)
		ui->tail = &ui->head;
	(void)fytim_set_input(ui->ft, line->text);
	ui->recalled = true;
	free(line->text);
	free(line);
	ui_pending_refresh(ui);
	ui->ready = ui->head != NULL;
}

static void ui_edit_complete_service(void *userdata)
{
	struct fyai_ui *ui;
	char *edited;
	size_t len;

	ui = userdata;
	edited = fyut_read_text_file(ui->editor_path);
	if (edited) {
		len = strlen(edited);
		while (len && (edited[len - 1] == '\n' ||
			       edited[len - 1] == '\r'))
			edited[--len] = '\0';
		(void)fytim_set_input(ui->ft, edited);
	}
	if (fyai_editor_collect(ui->editor_request))
		fyai_error(fyai_ui_ctx(ui), "editor exited unsuccessfully");
	fyai_editor_destroy(ui->editor_request);
	ui->editor_request = NULL;
	(void)unlink(ui->editor_path);
	free(ui->editor_path);
	ui->editor_path = NULL;
	if (ui->editor_external)
		(void)fyai_ui_external_end(fyai_ui_ctx(ui));
	ui->editor_external = false;
	free(edited);
}

static void ui_edit_complete(struct fyai_editor_request *request,
			     void *userdata)
{
	struct fyai_ui *ui;
	int rc;

	(void)request;
	ui = userdata;
	rc = fyai_event_defer(fyai_ctx_loop(fyai_ui_ctx(ui)),
			      ui_edit_complete_service, ui);
	if (rc)
		fyai_error(fyai_ui_ctx(ui), "could not resume from external editor");
}

static int ui_edit_begin(struct fyai_ui *ui)
{
	const char *tmpdir;
	const char *current;
	char path[PATH_MAX];
	char *copy;
	int fd;
	int rc;

	tmpdir = getenv("TMPDIR");
	if (!tmpdir || !*tmpdir)
		tmpdir = "/tmp";
	rc = snprintf(path, sizeof(path), "%s/fyai-XXXXXX.md", tmpdir);
	fyai_error_check(fyai_ui_ctx(ui), rc >= 0 && rc < (int)sizeof(path),
			 err_out, "could not format editor path");
	fd = mkstemps(path, 3);
	fyai_error_check(fyai_ui_ctx(ui), fd >= 0, err_out,
			 "could not create editor file");
	current = fytim_input(ui->ft);
	if (current && *current) {
		rc = write(fd, current, strlen(current));
		fyai_error_check(fyai_ui_ctx(ui), rc == (int)strlen(current), err_fd,
				 "could not write editor file");
	}
	close(fd);
	fd = -1;
	copy = strdup(path);
	fyai_error_check(fyai_ui_ctx(ui), copy, err_file,
			 "could not retain editor path");
	/* An editor in the work pane keeps the UI; one on the terminal takes it. */
	ui->editor_external = !fyai_editor_in_pane(fyai_ui_ctx(ui));
	if (ui->editor_external) {
		rc = fyai_ui_external_begin(fyai_ui_ctx(ui));
		fyai_error_check(fyai_ui_ctx(ui), !rc, err_copy,
				 "could not suspend terminal UI");
	}
	ui->editor_request = fyai_editor_submit(fyai_ui_ctx(ui), path, false,
						ui_edit_complete, ui);
	fyai_error_check(fyai_ui_ctx(ui), ui->editor_request, err_external,
			 "could not start editor");
	ui->editor_path = copy;
	return 0;

err_external:
	if (ui->editor_external)
		(void)fyai_ui_external_end(fyai_ui_ctx(ui));
err_copy:
	ui->editor_external = false;
	free(copy);
err_file:
	(void)unlink(path);
err_fd:
	if (fd >= 0)
		close(fd);
err_out:
	return -1;
}

/* Repeat at a low rate to recover from a missed UI timer event. */
#define UI_HEAL_MS 500

/* Ask for a frame at once. */
static void ui_frame_now(struct fyai_ui *ui)
{
	ui->frame_pending = true;
	ui->next_frame_ms = fyai_event_now_ms();
}

/*
 * Ask for a frame at the update interval of a tool. A deadline that is still
 * in the future stays, so a burst of updates paints one time for each interval.
 */
static void ui_frame_throttled(struct fyai_ui *ui)
{
	fyai_event_ms_t now = fyai_event_now_ms();

	ui->frame_pending = true;
	if (!fyai_ui_ctx(ui)->cfg->tool_update_interval_ms || now >= ui->next_frame_ms)
		ui->next_frame_ms = now;
}

static void ui_rearm(struct fyai_ui *ui);

/* Upper bound on OSC 5522 clipboard reads when media/max_bytes is 0. */
#define UI_CLIP_UNBOUNDED_MAX (64LL * 1024 * 1024)

/*
 * Return true if /image paste should query the terminal clipboard via OSC
 * 5522. auto enables queries only when the terminal probe confirmed mode 5522,
 * avoiding a full timeout wait on terminals that ignore the protocol (and on
 * multiplexers, which answer the probe without advertising mode 5522). on
 * queries any terminal unconditionally.
 */
static bool ui_clip_wanted(const struct fyai_cfg *cfg,
			   const struct fypal_term *term)
{
	const char *mode = cfg->media_terminal_clipboard;

	if (!mode || !strcmp(mode, "auto"))
		return (term->flags & FYPAL_TERM_KITTY_CLIPBOARD) != 0 &&
		       (term->flags & FYPAL_TERM_ANSWERED) != 0;
	return !strcmp(mode, "on");
}

/*
 * Attach @len bytes at @data as @name for the next user message, binding it to
 * [image @slot] when @slot > 0. Forward bytes via fyai_attach on mirrored
 * remote sessions because the worker cannot read client-local sources. Return
 * 0 on success or -1 after recording a diagnostic.
 */
static int ui_attach_bytes(struct fyai_ui *ui, const void *data, size_t len,
			   const char *name, int slot)
{
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	fy_generic_sized_string raw;
	int rc;

	if (fyai_uimodel_mirrored(ctx)) {
		raw.data = data;
		raw.size = len;
		rc = fyai_uimodel_intent(ctx, "fyai_attach", fy_mapping(
			fyai_ctx_transient_gb(ctx), "bytes", raw,
			"name", name ? name : "paste", "slot", (long long)slot));
		if (rc)
			fyai_error(ctx, "failed to send image to remote session");
		return rc ? -1 : 0;
	}
	if (fyai_media_attach_bytes(ctx, data, len, NULL, name ? name : "paste"))
		return -1;
	fyai_media_pending_slot(ctx, slot);
	return 0;
}

/* Attach the downscaled paste image, or report conversion failure. */
static void ui_clip_fitted(void *user, const void *png, size_t len)
{
	struct fyai_ui *ui = user;
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	char *name = ui->clip_name;

	ui->clip_name = NULL;
	ui->clip_job = NULL;
	if (!png || !len)
		fyai_error(ctx, "image exceeds media/max_bytes and no "
			   "converter could downscale it");
	else if (!ui_attach_bytes(ui, png, len, name && *name ? name : "paste",
				  ui->clip_slot))
		fyai_notice(ctx, "attached downscaled image to fit "
			    "media/max_bytes");
	ui->clip_slot = 0;
	free(name);
	fyai_ui_diag_drain(ctx, "image");
	ui_rearm(ui);
}

/*
 * Launch async downscaling when @len exceeds media/max_bytes. Return true on
 * launch and take ownership of @*namep; return false to attach directly.
 */
static bool ui_clip_fit(struct fyai_ui *ui, const char *data, size_t len,
			char **namep)
{
	struct fyai_cfg *cfg = fyai_ui_ctx(ui)->cfg;
	const char *fit = cfg->media_paste_fit;

	if (cfg->media_max_bytes <= 0 || len <= (size_t)cfg->media_max_bytes ||
	    (fit && !strcmp(fit, "off")) || ui->clip_job)
		return false;
	ui->clip_name = *namep;
	ui->clip_job = fyai_imgconv_start(fyai_ui_ctx(ui), "image/png", NULL,
					  data, len, ui_clip_fitted, ui);
	if (!ui->clip_job) {
		ui->clip_name = NULL;
		return false;	/* caller reports size error on attach */
	}
	*namep = NULL;
	return true;
}

/*
 * Attach an image to slot @slot (0 for unslotted /image paste), downscaling
 * first when @len exceeds media/max_bytes. @name is borrowed. Return 0 on
 * success or -1 after recording a diagnostic.
 */
static int ui_image_attach(struct fyai_ui *ui, const void *data, size_t len,
			   const char *name, int slot)
{
	char *own;

	ui->clip_slot = slot;
	own = name ? strdup(name) : NULL;
	if (ui_clip_fit(ui, data, len, &own)) {
		free(own);
		return 0;
	}
	free(own);
	ui->clip_slot = 0;
	return ui_attach_bytes(ui, data, len, name, slot);
}

/* Insert the [image @slot] placeholder at the input cursor. */
static void ui_image_placeholder(struct fyai_ui *ui, int slot)
{
	char mark[32];

	ui->paste_images = slot;
	snprintf(mark, sizeof(mark), "[image %d] ", slot);
	(void)fytim_input_insert(ui->ft, mark);
	ui->frame_pending = true;
}

/* Accept helper output if it sniffs as an image; otherwise try next helper. */
static int ui_clip_sink(struct fyai_ctx *ctx, const void *data, size_t len,
			void *user)
{
	struct fyai_ui *ui = user;
	enum fyai_media_type type;

	(void)ctx;
	if (fyai_media_sniff(data, len, &type) || !fyai_media_type_is_image(type))
		return -1;
	return ui_image_attach(ui, data, len,
			       ui->clip_req_name ? ui->clip_req_name : "clipboard",
			       ui->clip_req_slot);
}

/*
 * Read the clipboard via local helpers. When @slot > 0, bind the attachment to
 * [image @slot] and insert the placeholder; otherwise report a notice.
 */
static void ui_clip_helpers(struct fyai_ui *ui, const char *name, int slot)
{
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	char *prev_name = ui->clip_req_name;
	int prev_slot = ui->clip_req_slot;

	ui->clip_req_name = name && *name ? strdup(name) : NULL;
	ui->clip_req_slot = slot;
	if (!fyai_media_read_clipboard(ctx, ui_clip_sink, ui)) {
		if (slot > 0)
			ui_image_placeholder(ui, slot);
		else
			fyai_notice(ctx, "attached clipboard image");
	} else {
		fyai_ui_diag_drain(ctx, "image");
	}
	free(ui->clip_req_name);
	ui->clip_req_name = prev_name;
	ui->clip_req_slot = prev_slot;
}

/*
 * Complete an OSC 5522 clipboard request: attach the image, report terminal
 * denial or overflow, or fall back to local clipboard helpers.
 */
static void ui_clip_finish(struct fyai_ui *ui,
			   enum fytim_clipboard_status st, const char *data,
			   size_t len, bool timed_out)
{
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	char *name = ui->clip_req_name;
	int slot = ui->clip_req_slot;

	ui->clip_req_name = NULL;
	ui->clip_req_slot = 0;
	ui->clip_pending = false;
	ui->clip_deadline_ms = 0;
	if (timed_out)
		fytim_clipboard_cancel(ui->ft);
	if (st == FYTIM_CLIPBOARD_OK) {
		if (!ui_image_attach(ui, data, len,
				     name && *name ? name : "clipboard", slot)) {
			if (slot > 0)
				ui_image_placeholder(ui, slot);
			else
				fyai_notice(ctx, "attached clipboard image");
			goto out;
		}
		fyai_diag_reset(fyai_ctx_diag(ctx));
	}
	/*
	 * Honor user denial and terminal size limits instead of bypassing them
	 * with local helpers.
	 */
	if (st == FYTIM_CLIPBOARD_DENIED) {
		fyai_error(ctx, "terminal denied clipboard read");
		fyai_ui_diag_drain(ctx, "image");
		goto out;
	}
	if (st == FYTIM_CLIPBOARD_TOO_BIG) {
		fyai_error(ctx, "clipboard image exceeds media/max_bytes");
		fyai_ui_diag_drain(ctx, "image");
		goto out;
	}
	/* Terminal has no PNG or did not reply; fall back to local helpers. */
	ui_clip_helpers(ui, name, slot);
out:
	free(name);
}

/* Cancel an OSC 5522 request once its timeout expires. */
static void ui_clip_check(struct fyai_ui *ui)
{
	if (ui->clip_pending && ui->clip_deadline_ms &&
	    fyai_event_now_ms() >= ui->clip_deadline_ms)
		ui_clip_finish(ui, FYTIM_CLIPBOARD_FAILED, NULL, 0, true);
}

/*
 * Send an OSC 5522 clipboard PNG request. Return false if terminal clipboard
 * reads are disabled or another request is already in flight.
 */
static bool ui_clip_request(struct fyai_ui *ui, const char *name, int slot)
{
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	long long max;
	int ms;

	if (!ui->clip_enabled || ui->clip_pending)
		return false;
	max = ctx->cfg->media_max_bytes > 0 ? ctx->cfg->media_max_bytes :
					      UI_CLIP_UNBOUNDED_MAX;
	/* Allow reading above media/max_bytes so paste_fit can downscale it. */
	if (max < UI_CLIP_FIT_MAX && ctx->cfg->media_paste_fit &&
	    strcmp(ctx->cfg->media_paste_fit, "off"))
		max = UI_CLIP_FIT_MAX;
	if (fytim_clipboard_request(ui->ft, "image/png", (size_t)max) != FYTIM_OK)
		return false;
	ms = ctx->cfg->media_clipboard_timeout_ms;
	ui->clip_pending = true;
	ui->clip_deadline_ms = ms > 0 ? fyai_event_now_ms() + (unsigned int)ms : 0;
	free(ui->clip_req_name);
	ui->clip_req_name = name && *name ? strdup(name) : NULL;
	ui->clip_req_slot = slot;
	ui_rearm(ui);
	return true;
}

/*
 * Attach the clipboard image and insert [image N] at the cursor (invoked by
 * fyai.image.paste or an empty bracketed paste). Query the terminal via OSC
 * 5522 when supported; otherwise run local clipboard helpers immediately.
 */
static void ui_image_paste(struct fyai_ui *ui)
{
	int slot = ui->paste_images + 1;

	if (ui->clip_pending)
		return;
	if (!ui_clip_request(ui, "clipboard", slot))
		ui_clip_helpers(ui, "clipboard", slot);
}

bool fyai_ui_clipboard_image(struct fyai_ctx *ctx, const char *name)
{
	struct fyai_ui *ui;

	if (!fyai_ui_active(ctx))
		return false;
	ui = ctx->screen->ui;
	/* /image paste attaches unslotted (slot 0) with no placeholder. */
	return ui_clip_request(ui, name, 0);
}

/* Maximum pasted file size accepted before downscaling. */
#define UI_PASTE_FILE_MAX UI_CLIP_FIT_MAX

struct ui_paste_image {
	char *name;
	void *data;
	size_t len;
};

/*
 * Read a pasted regular file at @path on the UI side and verify it sniffs as
 * an image. Return true and populate @img on success. Return false without
 * allocating if the file is missing, non-regular, oversized, or not an image,
 * leaving the paste as plain text.
 */
static bool ui_paste_read(const char *path, struct ui_paste_image *img)
{
	enum fyai_media_type type;
	struct stat st;
	char *full = fyai_media_path(path);
	const char *leaf;
	size_t done = 0;
	ssize_t rc;
	char *data = NULL;
	int fd;

	if (!full)
		return false;
	fd = open(full, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	free(full);
	if (fd < 0)
		return false;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
	    (unsigned long long)st.st_size > UI_PASTE_FILE_MAX)
		goto bad;
	data = malloc((size_t)st.st_size);
	if (!data)
		goto bad;
	while (done < (size_t)st.st_size) {
		rc = read(fd, data + done, (size_t)st.st_size - done);
		if (rc < 0 && errno == EINTR)
			continue;
		if (rc <= 0)
			goto bad;
		done += (size_t)rc;
	}
	close(fd);
	if (fyai_media_sniff(data, done, &type) || !fyai_media_type_is_image(type)) {
		free(data);
		return false;
	}
	leaf = strrchr(path, '/');
	img->name = strdup(leaf && leaf[1] ? leaf + 1 : path);
	img->data = data;
	img->len = done;
	return true;
bad:
	close(fd);
	free(data);
	return false;
}

/*
 * Bracketed paste filter: when every pasted word resolves to an image file,
 * attach each image and substitute [image N] placeholders for paths the
 * sandboxed model cannot read. Return NULL to keep non-image pastes as text.
 */
static char *ui_paste_filter(void *user, const char *text, size_t len)
{
	struct fyai_ui *ui = user;
	struct ui_paste_image img[FYAI_PASTE_PATHS_MAX] = { { 0 } };
	char **paths;
	size_t n, i, used = 0, cap;
	char *out = NULL, item[40];

	/*
	 * An empty bracketed paste signals a non-text clipboard (often an
	 * image). Defer the clipboard read until after fytim_next_event()
	 * because the filter callback cannot re-enter libfytimui.
	 */
	if (!len) {
		ui->image_paste_wanted = true;
		return strdup("");
	}
	if (fyai_paste_paths(text, len, &paths, &n))
		return NULL;
	for (i = 0; i < n; i++)
		if (!ui_paste_read(paths[i], &img[i]))
			goto out;
	cap = n * sizeof(item) + 1;
	out = calloc(1, cap);
	if (!out)
		goto out;
	for (i = 0; i < n; i++) {
		if (ui_image_attach(ui, img[i].data, img[i].len, img[i].name,
				    ui->paste_images + 1))
			continue;
		snprintf(item, sizeof(item), "[image %d] ", ++ui->paste_images);
		memcpy(out + used, item, strlen(item));
		used += strlen(item);
	}
	if (!used) {
		free(out);
		out = NULL;
	}
out:
	for (i = 0; i < n; i++) {
		free(img[i].name);
		free(img[i].data);
	}
	fyai_paste_paths_free(paths, n);
	return out;
}

static void ui_rearm(struct fyai_ui *ui)
{
	int ms = fytim_poll_timeout_ms(ui->ft);
	fyai_event_ms_t now, frame_ms;
	int rc;

	/* A UI that is closing has no timer to arm. */
	if (!ui->timer_src)
		return;
	if ((ui->busy || ui->tool_mode != UI_TOOL_IDLE || ui->fleet_blink) &&
	    ui->activity_interval_ms &&
	    (ms < 1 || ui->activity_interval_ms < (unsigned int)ms))
		ms = (int)ui->activity_interval_ms;
	if (ui->frame_pending) {
		now = fyai_event_now_ms();
		frame_ms = ui->next_frame_ms - now;
		if (frame_ms < 1)
			frame_ms = 1;
		if (ms < 1 || frame_ms < ms)
			ms = (int)frame_ms;
	}
	/* Wake up when an in-flight OSC 5522 clipboard request expires. */
	if (ui->clip_pending && ui->clip_deadline_ms) {
		int left;

		now = fyai_event_now_ms();
		left = ui->clip_deadline_ms > now ?
		       (int)(ui->clip_deadline_ms - now) : 1;
		if (ms < 1 || left < ms)
			ms = left;
	}
	/* Use the recovery interval when the UI has no deadline. */
	if (ms < 0)
		ms = UI_HEAL_MS;
	else if (ms < 1)
		ms = 1;
	rc = fyai_event_timer_rearm(ui->timer_src, ms, UI_HEAL_MS);
	fyai_error_check(fyai_ui_ctx(ui), !rc, err_out,
			 "could not rearm the UI timer");
	return;

err_out:
	return;
}

/* Apply one terminal size through reflow and tile grants. The caller
 * supplies one snapshot for both dimensions. A repeated size converges:
 * an unchanged size records nothing and reconciles nothing beyond what
 * the frame already does.
 */
static void ui_apply_resize(struct fyai_ui *ui, int rows, int width)
{
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	int cols;

	cols = width > 1 ? width - 1 : 0;

	ctx->cfg->render_width = ui->side_cols ? ui->side_cols : cols;
	/* Record the initial size without requesting reflow. */
	if (!ui->render_cols ||
	    (rows == ui->render_rows && cols == ui->render_cols))
		return;
	ui->render_rows = rows;
	ui->render_cols = cols;
	/* Recompute the disposition and the tile preferences. */
	fyai_workpane_terminal_resize(ctx->screen->workpane, rows, width);
	/* Defer one live reflow until the resize burst ends. */
	ui->reflow_pending = true;
	/* Repaint committed rows from stored transcript data. */
	ui->repaint_pending = true;
	/* Reconcile tile grants on the next frame. */
	ui_frame_now(ui);
}

/*
 * The ground of what holds the keys - the prompt, a picker, a focused tile -
 * into *@bgp. theme takes the focus wash of the palette theme, and the ground
 * the terminal draws text in when there is none. With display/focus_mark
 * edge the ground is that of the terminal: the edge column alone marks
 * focus. Returns false for an empty or malformed value.
 */
static bool ui_focus_ground(const struct fyai_ctx *ctx, uint32_t *bgp)
{
	const char *text = ctx->cfg->focus_bg;

	if (ctx->cfg->focus_mark && !strcmp(ctx->cfg->focus_mark, "edge")) {
		*bgp = FYTIM_COLOR_DEFAULT;
		return true;
	}

	if (text && !strcmp(text, "theme")) {
		if (!markdown_focus_ground(ctx->cfg, bgp))
			*bgp = FYTIM_COLOR_REVERSED;
		return true;
	}
	return fyai_ui_ground_parse(text, bgp);
}

/*
 * The ground of a tile into *@bgp, FYTIM_COLOR_DEFAULT unless @focused says
 * that it holds the keys. Returns true when it holds them and no ground is
 * configured: the margin is reversed instead.
 */
static bool ui_tile_ground(const struct fyai_ctx *ctx, bool focused,
			   uint32_t *bgp)
{
	*bgp = FYTIM_COLOR_DEFAULT;
	if (!focused)
		return false;
	if (ui_focus_ground(ctx, bgp))
		return false;
	*bgp = FYTIM_COLOR_DEFAULT;
	return true;
}

/* The columns the terminal gives an emoji base that U+FE0F selects, as the
 * terminal library measured it, or 0 before. */
static int ui_glyph_width(unsigned int base)
{
	return fytim_glyph_width(base);
}

/* The prompt marker of the configuration, e.g. an arrow and a blank. */
static const char *ui_ready_marker(const struct fyai_ui *ui)
{
	const char *marker = fyai_ui_ctx(ui)->cfg->prompt_marker;

	return marker && *marker ? marker : "\u276f ";
}

/* The glyph of the busy marker: the setting, else the theme, else NULL. */
static const char *ui_busy_glyph(const struct fyai_ui *ui)
{
	const struct fyai_cfg *cfg = fyai_ui_ctx(ui)->cfg;

	if (cfg->prompt_busy && *cfg->prompt_busy)
		return cfg->prompt_busy;
	return markdown_glyph(cfg, "prompt.busy", NULL);
}

/*
 * The marker says whether a line is taken at once: the configured one when
 * the session is idle or a question waits for its answer, the busy glyph while
 * a turn runs or lines wait, padded to the same columns so the input does not
 * move. @force sets it even when the state is the same.
 */
static void ui_marker_update(struct fyai_ui *ui, bool force)
{
	bool busy = (ui->busy && !ui->questions) || ui->head ||
		    ui->editor_request;
	char *marker;

	if (!ui->ft || (!force && busy == ui->marker_busy))
		return;
	ui->marker_busy = busy;
	/* The marker names who takes the line. */
	if (ui->target_marker) {
		(void)fytim_set_marker(ui->ft, ui->target_marker);
		return;
	}
	if (!busy) {
		(void)fytim_set_marker(ui->ft, ui_ready_marker(ui));
		return;
	}
	marker = fyai_marker_busy(ui_ready_marker(ui), ui_busy_glyph(ui),
				  ui_glyph_width);
	if (!marker) {
		fyai_warning(fyai_ui_ctx(ui), "cannot draw the busy prompt marker");
		return;
	}
	(void)fytim_set_marker(ui->ft, marker);
	free(marker);
}

/*
 * Make conversation content for a transcript of @cols beside a side column,
 * or for the whole terminal with 0. The rows already made are made again at
 * the new width, as a resize makes them: a column that opens beside the
 * transcript must not clip what it holds. The width is written only when it
 * changes, so a width that another component holds for a moment stays its
 * own.
 */
static void ui_side_width(struct fyai_ui *ui, int cols)
{
	if (cols == ui->side_cols)
		return;
	ui->side_cols = cols;
	fyai_ui_ctx(ui)->cfg->render_width = cols ? cols : ui->render_cols;
	ui->reflow_pending = true;
	ui->repaint_pending = true;
	ui->frame_pending = true;
}

/*
 * Make the page, and make it again when display/page selects another
 * document. The page is the only screen renderer.
 */
static void ui_page_actions_get(const struct fyai_page_action **actions,
				size_t *n);

static void ui_page_configure(struct fyai_ui *ui)
{
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	const struct fyai_page_action *actions = NULL;
	const char *made_for, *path;
	size_t nactions = 0;

	/* A page made for another display/page is made again. */
	made_for = ui->page ? fyai_page_document_path(ui->page) : NULL;
	path = ctx->cfg->page_path;
	if (ui->page &&
	    !strcmp(made_for ? made_for : "", path ? path : "")) {
		ui->frame_pending = true;
		return;
	}
	if (ui->page) {
		fyai_page_destroy(ui->page);
		ui->page = NULL;
		ui_side_width(ui, 0);
	}
	ui_page_actions_get(&actions, &nactions);
	ui->page = fyai_page_create(ctx, actions, nactions);
	if (!ui->page) {
		fytim_page_clear(ui->ft);
		/* The keys of its modes go back to the prompt. */
		ui_page_keys_clear(ui);
	}
	ui->frame_pending = true;
}

static void ui_question_free(struct ui_question *q)
{
	size_t i, o;

	if (!q)
		return;
	for (i = 0; i < q->nq; i++) {
		free(q->text[i].header);
		free(q->text[i].question);
		free(q->text[i].proposal);
		free(q->text[i].diff);
		for (o = 0; o < q->text[i].nopts; o++) {
			free(q->text[i].opt[o].label);
			free(q->text[i].opt[o].description);
			free(q->text[i].opt[o].preview);
		}
	}
	fyai_ask_replies_free(q->replies, q->nq);
	free(q->from);
	free(q);
}

/* Copy @text of @map, empty when it has none. Returns NULL when out of memory. */
static char *ui_ask_copy(fy_generic map, const char *key)
{
	fy_generic g = fy_get(map, key, fy_invalid);

	return strdup(fy_castp(&g, ""));
}

/* Copy the normalized questions into @q. */
static bool ui_question_copy(struct ui_question *q, fy_generic questions)
{
	fy_generic question, option;
	struct ui_qtext *t;
	size_t o;

	fy_foreach(question, questions) {
		t = &q->text[q->nq++];
		t->header = ui_ask_copy(question, "header");
		t->question = ui_ask_copy(question, "question");
		t->proposal = ui_ask_copy(question, "proposal");
		t->diff = ui_ask_copy(question, "diff");
		t->multi = fy_get(question, "multi_select", false);
		if (!t->header || !t->question || !t->proposal || !t->diff)
			return false;
		o = 0;
		fy_foreach(option, fy_get(question, "options", fy_invalid)) {
			t->opt[o].label = ui_ask_copy(option, "label");
			t->opt[o].description = ui_ask_copy(option, "description");
			t->opt[o].preview = ui_ask_copy(option, "preview");
			t->nopts = ++o;
			if (!t->opt[o - 1].label || !t->opt[o - 1].description ||
			    !t->opt[o - 1].preview)
				return false;
		}
	}
	return true;
}

int fyai_ui_page_report(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	struct fyai_buf md = {0};
	int rc;

	if (!ui || !ui->page) {
		fyai_result(ctx, "the page is not available\n");
		return 0;
	}
	rc = fyai_page_report(ui->page, &md);
	if (rc || !md.data) {
		free(md.data);
		fyai_error(ctx, "cannot build the report of the page");
		return -1;
	}
	rc = fyai_result_md(ctx, md.data);
	free(md.data);
	return rc;
}

static void ui_page_update(struct fyai_ui *ui);

bool fyai_ui_layout_now(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (!ui || !ui->page)
		return false;
	/* The layout of a frame, without its paint. */
	fyai_workpane_reconcile(ctx->screen->workpane);
	ui_page_update(ui);
	return ui->page != NULL;
}

int fyai_ui_page_review(struct fyai_ctx *ctx, const char *how, bool *on)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (!ui || !ui->page) {
		fyai_error(ctx, "the page is not available");
		return -1;
	}
	if (fy_str_empty(how))
		ui->page_review = !ui->page_review;
	else
		ui->page_review = !strcmp(how, "on");
	ui->frame_pending = true;
	*on = ui->page_review;
	return 0;
}

bool fyai_ui_ask_available(struct fyai_ctx *ctx)
{
	/* A remote consumer of the model shows the questions of a process
	 * with no display. */
	if (!fyai_ui_active(ctx))
		return fyai_uimodel_consumed(ctx);
	return ctx->screen->ui->page != NULL;
}

/* Make a question of the input area from the set @qid of @questions. */
static struct ui_question *ui_question_make(struct fyai_ctx *ctx,
					    const char *qid,
					    fy_generic questions,
					    const char *from)
{
	struct ui_question *q;
	size_t nq;
	bool copied;

	nq = fy_is_sequence(questions) ? fy_len(questions) : 0;
	fyai_error_check(ctx, nq && nq <= FYAI_ASK_FORM_MAX, err_out,
			 "a set of questions holds %zu questions", nq);
	q = calloc(1, sizeof(*q));
	fyai_error_check(ctx, q, err_out, "cannot allocate a question");
	snprintf(q->qid, sizeof(q->qid), "%s", qid);
	copied = ui_question_copy(q, questions);
	fyai_error_check(ctx, copied, err_free,
			 "cannot keep a question");
	if (from && *from) {
		q->from = strdup(from);
		fyai_error_check(ctx, q->from, err_free,
				 "cannot keep who asks a question");
	}
	return q;
err_free:
	ui_question_free(q);
err_out:
	return NULL;
}

/* Whether the member "open" of the questions store holds the set @qid. */
static bool ui_questions_open(fy_generic open, const char *qid)
{
	fy_generic item;

	fy_foreach(item, open)
		if (!strcmp(fy_get(item, "qid", ""), qid))
			return true;
	return false;
}

/*
 * Make the questions of the input area those of the questions store: drop
 * each set that the store no longer holds, and add each new set after the
 * others. What the user chose for a set that
 * stays is kept.
 */
static void ui_questions_sync(struct fyai_ui *ui)
{
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	struct ui_question **qp, *q;
	fy_generic open, item;
	const char *qid;
	bool found;

	if (fyai_uimodel_seq(ctx, FYAI_UI_QUESTIONS) == ui->questions_seq)
		return;
	ui->questions_seq = fyai_uimodel_seq(ctx, FYAI_UI_QUESTIONS);
	open = fy_get(fyai_uimodel_get(ctx, FYAI_UI_QUESTIONS), "open",
		      fy_seq_empty);
	qp = &ui->questions;
	while ((q = *qp)) {
		if (ui_questions_open(open, q->qid)) {
			qp = &q->next;
			continue;
		}
		/* What was typed for the question that was shown goes with it. */
		if (q == ui->questions) {
			if (ui->ft)
				(void)fytim_set_input(ui->ft, NULL);
			ui->page_focus[0] = '\0';
		}
		*qp = q->next;
		ui_question_free(q);
	}
	fy_foreach(item, open) {
		qid = fy_get(item, "qid", "");
		found = false;
		for (q = ui->questions; q && !found; q = q->next)
			found = !strcmp(q->qid, qid);
		if (found)
			continue;
		q = ui_question_make(ctx, qid, fy_get(item, "questions",
						      fy_invalid),
				     fy_get(item, "from", (const char *)NULL));
		if (!q) {
			/* Nobody can answer what cannot be shown. */
			fyai_ask_settle(ctx, qid, NULL, 0);
			continue;
		}
		for (qp = &ui->questions; *qp; qp = &(*qp)->next)
			;
		*qp = q;
		if (ui->questions == q)
			ui->page_focus[0] = '\0';
	}
	ui->frame_pending = true;
}

/* Settle the question at the head of the queue with the replies, or none. */
static void ui_question_finish(struct fyai_ui *ui, bool answered)
{
	struct ui_question *q = ui->questions;

	if (!q)
		return;
	ui->questions = q->next;
	ui->page_focus[0] = '\0';
	ui->frame_pending = true;
	(void)fytim_set_input(ui->ft, NULL);
	/* The answer goes to the engine, which owns the set. */
	fyai_ask_settle(fyai_ui_ctx(ui), q->qid, answered ? q->replies : NULL, q->nq);
	ui_question_free(q);
	fyai_ui_wake(fyai_ui_ctx(ui));
}

/* True when every question has an answer and the review step is showing. The
 * page reads this phase as its `review` flag. */
static bool ui_question_reviewing(const struct ui_question *q)
{
	return q->cur >= q->nq;
}

/* The question the user is on. The caller has checked that it is not the
 * review. */
static const struct ui_qtext *ui_question_current(const struct ui_question *q)
{
	return &q->text[q->cur];
}

/* Show question @cur: the answer typed before it is put back to be edited. */
static void ui_question_enter(struct fyai_ui *ui, struct ui_question *q,
			      size_t cur)
{
	q->cur = cur;
	ui->page_focus[0] = '\0';
	(void)fytim_set_input(ui->ft, cur < q->nq ? q->replies[cur].other : NULL);
	ui->frame_pending = true;
}

/* The answer to the question is given: the next one, else the review, else
 * the replies go to the asker. */
static void ui_question_next(struct fyai_ui *ui, struct ui_question *q)
{
	q->given[q->cur] = true;
	if (q->nq == 1) {
		ui_question_finish(ui, true);
		return;
	}
	ui_question_enter(ui, q, q->cur + 1);
}

static void ui_ask_prev(struct fyai_ctx *ctx, const char *arg)
{
	struct ui_question *q = ctx->screen->ui->questions;

	(void)arg;
	if (q && !ui_question_reviewing(q) && q->cursor[q->cur] > 0) {
		q->cursor[q->cur]--;
		ctx->screen->ui->frame_pending = true;
	}
}

static void ui_page_focus(struct fyai_ctx *ctx, const char *arg);

static void ui_ask_next(struct fyai_ctx *ctx, const char *arg)
{
	struct ui_question *q = ctx->screen->ui->questions;

	if (!q || ui_question_reviewing(q))
		return;
	if (q->cursor[q->cur] + 1 < ui_question_current(q)->nopts) {
		q->cursor[q->cur]++;
		ctx->screen->ui->frame_pending = true;
	} else if (!fy_str_empty(arg)) {
		ui_page_focus(ctx, arg);
	}
}

/* Put option @n of the question on the replies: a many-choice question
 * toggles it, any other holds it alone, and then the user goes on. */
static void ui_question_pick(struct fyai_ui *ui, struct ui_question *q, size_t n)
{
	struct fyai_ask_reply *r = &q->replies[q->cur];

	q->cursor[q->cur] = n;
	if (ui_question_current(q)->multi) {
		r->selected ^= 1u << n;
		ui->frame_pending = true;
		return;
	}
	r->selected = 1u << n;
	free(r->other);
	r->other = NULL;
	ui_question_next(ui, q);
}

/* Choose option @arg, counted from 1. */
static void ui_ask_choose(struct fyai_ctx *ctx, const char *arg)
{
	struct ui_question *q = ctx->screen->ui->questions;
	unsigned long n;
	char *end;

	n = strtoul(arg, &end, 10);
	if (q && !ui_question_reviewing(q) && end != arg && !*end && n >= 1 &&
	    n <= ui_question_current(q)->nopts)
		ui_question_pick(ctx->screen->ui, q, n - 1);
}

/* Space: toggle the option under the cursor, or choose it. */
static void ui_ask_toggle(struct fyai_ctx *ctx, const char *arg)
{
	struct ui_question *q = ctx->screen->ui->questions;

	(void)arg;
	if (q && !ui_question_reviewing(q))
		ui_question_pick(ctx->screen->ui, q, q->cursor[q->cur]);
}

/* Go back to the question before this one. */
static void ui_ask_back(struct fyai_ctx *ctx, const char *arg)
{
	struct ui_question *q = ctx->screen->ui->questions;

	(void)arg;
	if (q && q->cur > 0)
		ui_question_enter(ctx->screen->ui, q, q->cur - 1);
}

/* Go on to the next question, when this one has an answer. */
static void ui_ask_forward(struct fyai_ctx *ctx, const char *arg)
{
	struct ui_question *q = ctx->screen->ui->questions;

	(void)arg;
	if (q && !ui_question_reviewing(q) && q->given[q->cur])
		ui_question_enter(ctx->screen->ui, q, q->cur + 1);
}

/* Keep the text typed as the answer of this question. */
static bool ui_question_take_text(struct fyai_ctx *ctx, struct ui_question *q,
				  const char *typed)
{
	struct fyai_ask_reply *r = &q->replies[q->cur];
	char *text;

	text = strdup(typed);
	if (!text) {
		fyai_warning(ctx, "cannot keep the answer that was typed");
		return false;
	}
	free(r->other);
	r->other = text;
	/* A question of one choice has either an option or the text. */
	if (!ui_question_current(q)->multi)
		r->selected = 0;
	return true;
}

/* Enter: send the answers at the review, else take the text typed or the
 * choice, and go on. */
static void ui_ask_accept(struct fyai_ctx *ctx, const char *arg)
{
	struct fyai_ui *ui = ctx->screen->ui;
	struct ui_question *q = ui->questions;
	struct fyai_ask_reply *r;
	const char *typed = fytim_input(ui->ft);

	(void)arg;
	if (!q)
		return;
	if (ui_question_reviewing(q)) {
		ui_question_finish(ui, true);
		return;
	}
	r = &q->replies[q->cur];
	if (typed && *typed) {
		if (!ui_question_take_text(ctx, q, typed))
			return;
	} else if (!fyai_ask_reply_given(r)) {
		/* Nothing chosen yet: the option under the cursor. */
		r->selected = 1u << q->cursor[q->cur];
	}
	ui_question_next(ui, q);
}

static void ui_ask_dismiss(struct fyai_ctx *ctx, const char *arg)
{
	(void)arg;
	ui_question_finish(ctx->screen->ui, false);
}

/* Collapse the popup to the compact log. */
static void ui_popup_close_act(struct fyai_ctx *ctx, const char *arg)
{
	(void)arg;
	ui_popup_set(ctx->screen->ui, UI_POPUP_COMPACT);
}

/* Hide the compact log; the log stays for the indicator. */
static void ui_popup_hide_act(struct fyai_ctx *ctx, const char *arg)
{
	(void)arg;
	ui_popup_set(ctx->screen->ui, UI_POPUP_HIDDEN);
}

/* Expand the compact log over the page. */
static void ui_popup_expand_act(struct fyai_ctx *ctx, const char *arg)
{
	(void)arg;
	if (ctx->screen->ui->popup)
		ui_popup_set(ctx->screen->ui, UI_POPUP_FULL);
}

/* The word the header shows while the transcript is scrolled back. */
#define UI_SCROLLED_WORD " · scrolled"

/* Return the view of a fullscreen page to the end of the transcript. */
static void ui_view_to_end(struct fyai_ui *ui)
{
	if (!ui->view ||
	    fyai_transcript_view_at_end(ui->view))
		return;
	fyai_transcript_view_scroll(ui->view, INT_MIN / 2, ui->view_rows);
	ui->frame_pending = true;
}

static void ui_transcript_bottom_act(struct fyai_ctx *ctx, const char *arg)
{
	(void)arg;
	ui_view_to_end(ctx->screen->ui);
}

static void ui_popup_clear_act(struct fyai_ctx *ctx, const char *arg)
{
	(void)arg;
	ui_popup_close(ctx->screen->ui);
	fyai_ui_panel_update(ctx);
}

/* Show the log small, then over the page, then hide it again. */
static void ui_popup_toggle(struct fyai_ui *ui)
{
	if (ui->popup_state == UI_POPUP_FULL) {
		ui_popup_set(ui, UI_POPUP_HIDDEN);
		return;
	}
	if (!ui->popup)
		return;
	ui_note_clear(ui);
	ui_popup_set(ui, ui->popup_state == UI_POPUP_COMPACT ?
			 UI_POPUP_FULL : UI_POPUP_COMPACT);
}

/* Raise the lowest level the popup shows, from all back round to all. */
static void ui_popup_level_act(struct fyai_ctx *ctx, const char *arg)
{
	struct fyai_ui *ui = ctx->screen->ui;

	(void)arg;
	if (!ui_popup_open(ui))
		return;
	/* The zero of a fresh UI is the lowest level, which is INFO here. */
	if (ui->log_min < FYAIET_INFO)
		ui->log_min = FYAIET_INFO;
	ui->log_min = ui->log_min >= FYAIET_ERROR ? FYAIET_INFO :
		      ui->log_min + 1;
	ui_log_rebuild(ui);
	fyai_ui_panel_update(ctx);
}

/* Scroll the popup one row: "up" goes back through it. */
static void ui_popup_scroll_act(struct fyai_ctx *ctx, const char *arg)
{
	struct fyai_ui *ui = ctx->screen->ui;

	if (!ui_popup_open(ui))
		return;
	fyai_transcript_view_scroll(ui->popup, !strcmp(arg, "up") ? 1 : -1,
				    ui->popup_rows);
	ui->frame_pending = true;
}

static void ui_panel_scroll_act(struct fyai_ctx *ctx, const char *arg)
{
	if (fyai_page_panel_scroll(ctx->screen->ui->page, arg))
		ctx->screen->ui->frame_pending = true;
}

static void ui_page_focus(struct fyai_ctx *ctx, const char *arg)
{
	snprintf(ctx->screen->ui->page_focus, sizeof(ctx->screen->ui->page_focus), "%s", arg);
	fyai_tools_focus_prompt(ctx);
	ctx->screen->ui->frame_pending = true;
	ui_page_update(ctx->screen->ui);
}

/* The actions of the page, by name. */
static const struct fyai_page_action ui_page_action_table[] = {
	{ "page.focus", ui_page_focus },
	{ "ask.prev", ui_ask_prev },
	{ "ask.next", ui_ask_next },
	{ "ask.choose", ui_ask_choose },
	{ "ask.toggle", ui_ask_toggle },
	{ "ask.back", ui_ask_back },
	{ "ask.forward", ui_ask_forward },
	{ "ask.accept", ui_ask_accept },
	{ "ask.dismiss", ui_ask_dismiss },
	{ "panel.scroll", ui_panel_scroll_act },
	{ "popup.close", ui_popup_close_act },
	{ "popup.hide", ui_popup_hide_act },
	{ "popup.expand", ui_popup_expand_act },
	{ "popup.clear", ui_popup_clear_act },
	{ "transcript.bottom", ui_transcript_bottom_act },
	{ "popup.level", ui_popup_level_act },
	{ "popup.scroll", ui_popup_scroll_act },
};
static const struct fyai_page_action *const ui_page_actions =
	ui_page_action_table;
static const size_t ui_page_nactions =
	sizeof(ui_page_action_table) / sizeof(ui_page_action_table[0]);

static void ui_page_actions_get(const struct fyai_page_action **actions,
				size_t *n)
{
	*actions = ui_page_actions;
	*n = ui_page_nactions;
}

const char *fyai_ui_page_layout(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	return ui && ui->page ? ui->layout : "";
}

const struct fyai_page *fyai_ui_page(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	return ui ? ui->page : NULL;
}

void fyai_ui_page_actions(const struct fyai_page_action **actions, size_t *n)
{
	ui_page_actions_get(actions, n);
}

/* Call the action that @id names: "action" or "action:arg". An id that names
 * no action is reported: it was a click or a key of the user. */
static void ui_page_action(struct fyai_ui *ui, const char *id)
{
	const struct fyai_page_action *a;
	const char *colon = strchr(id, ':');
	size_t len = colon ? (size_t)(colon - id) : strlen(id);

	a = fyai_page_action_find(ui_page_actions, ui_page_nactions, id, len);
	if (!a) {
		fyai_warning(fyai_ui_ctx(ui), "the page has no action for '%s'", id);
		return;
	}
	a->fn(fyai_ui_ctx(ui), colon ? colon + 1 : "");
}

/* A key that the page bound: call the action that the active mode gives it. */
/* The action of a key of the surface mode that gives the keys back. */
#define UI_ACT_FOCUS_PROMPT "fyai.focus.prompt"
/* The action of a key that shows or hides the popup of the log. */
#define UI_ACT_MESSAGES "fyai.messages.toggle"
/* The action of a key that starts or stops the recording of the screen. */
#define UI_ACT_CAST "fyai.cast.toggle"
/* Attach clipboard image via display/keys; unbound by default. */
#define UI_ACT_IMAGE_PASTE "fyai.image.paste"

/* The key of the recording: stop it when it runs, start it when it does not. */
static void ui_cast_toggle(struct fyai_ui *ui)
{
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	char *path = NULL;

	if (ui->cast) {
		if (!fyai_ui_cast_stop(ctx, &path))
			fyai_notice(ctx, "recording saved to %s", path);
	} else if (!fyai_ui_cast_start(ctx, NULL, &path)) {
		fyai_notice(ctx, "recording to %s", path);
	}
	free(path);
	fyai_ui_wake(ctx);
}

static void ui_page_key(struct fyai_ui *ui, const struct fytim_event *ev)
{
	size_t i;

	if (ev->text && ev->text_len == strlen(UI_ACT_FOCUS_PROMPT) &&
	    !strncmp(ev->text, UI_ACT_FOCUS_PROMPT, ev->text_len)) {
		/* The prompt is on the page again. */
		if (ui->tile_full) {
			ui->tile_full = NULL;
			(void)fyai_ui_surface_zoom(fyai_ui_ctx(ui), NULL);
		}
		fyai_tools_keys_to_prompt(fyai_ui_ctx(ui));
		fyai_ui_wake(fyai_ui_ctx(ui));
		return;
	}

	if (ev->text && ev->text_len == strlen(UI_ACT_MESSAGES) &&
	    !strncmp(ev->text, UI_ACT_MESSAGES, ev->text_len)) {
		ui_popup_toggle(ui);
		fyai_ui_wake(fyai_ui_ctx(ui));
		return;
	}

	if (ev->text && ev->text_len == strlen(UI_ACT_CAST) &&
	    !strncmp(ev->text, UI_ACT_CAST, ev->text_len)) {
		ui_cast_toggle(ui);
		return;
	}

	if (ev->text && ev->text_len == strlen(UI_ACT_IMAGE_PASTE) &&
	    !strncmp(ev->text, UI_ACT_IMAGE_PASTE, ev->text_len)) {
		ui_image_paste(ui);
		return;
	}

	for (i = 0; ev->text && i < ui->page_keys.count; i++)
		if (strlen(ui->page_keys.key[i].name) == ev->text_len &&
		    !strncmp(ui->page_keys.key[i].name, ev->text, ev->text_len)) {
			ui_page_action(ui, ui->page_keys.key[i].action);
			return;
		}
	fyai_warning(fyai_ui_ctx(ui), "the page has no binding for the key '%.*s'",
		     (int)ev->text_len, ev->text ? ev->text : "");
}

/* Bind the keys of the active modes of the page when they change. They are
 * the keys of the mode "page", which inherits the prompt: the library reports
 * each as an action with the name of the key. */
static void ui_page_keys_bind(struct fyai_ui *ui,
			      const struct fyai_page_keys *keys)
{
	struct fytim_keymap_entry entries[FYAI_PAGE_KEYS_MAX];
	size_t i;

	if (keys->count == ui->page_keys.count) {
		for (i = 0; i < keys->count; i++)
			if (strcmp(keys->key[i].name, ui->page_keys.key[i].name) ||
			    strcmp(keys->key[i].action,
				   ui->page_keys.key[i].action))
				break;
		if (i == keys->count)
			return;
	}
	for (i = 0; i < keys->count; i++) {
		entries[i].key = keys->key[i].name;
		entries[i].action = keys->key[i].name;
	}
	/* The mode is made by its first binding, so a first reset finds none. */
	(void)fytim_mode_reset(ui->ft, UI_PAGE_MODE, 0);
	if (fytim_mode_bind(ui->ft, UI_PAGE_MODE, entries, keys->count) !=
	    FYTIM_OK ||
	    fytim_mode_set_parent(ui->ft, UI_PAGE_MODE, "prompt") != FYTIM_OK ||
	    fytim_set_mode(ui->ft, keys->count ? UI_PAGE_MODE : NULL) !=
	    FYTIM_OK) {
		fyai_warning(fyai_ui_ctx(ui), "the terminal library rejected the keys "
			     "of the page");
		return;
	}
	ui->page_keys = *keys;
}

/* The page renderer stopped: its keys go back to the prompt. */
static void ui_page_keys_clear(struct fyai_ui *ui)
{
	(void)fytim_set_mode(ui->ft, NULL);
	(void)fytim_mode_reset(ui->ft, UI_PAGE_MODE, 0);
	ui->page_keys.count = 0;
}

/* Build and publish the page of this frame from the state of the session. */
/* Whether the line being typed is not the line of the last frame. */
static bool ui_typed_changed(struct fyai_ui *ui, const char *typed)
{
	unsigned long h = 5381;
	const char *p;

	for (p = typed; p && *p; p++)
		h = h * 33 + (unsigned char)*p;
	if (h == ui->typed_hash)
		return false;
	ui->typed_hash = h;
	if (typed && *typed)
		snprintf(ui->page_focus, sizeof(ui->page_focus), "prompt");
	return true;
}

/* The rows of the preview of an option, at most. */
#define UI_PREVIEW_ROWS_MAX 14
/* The blanks before each row of a preview. */
#define UI_PREVIEW_INDENT 4

static void ui_rendered_clear(struct ui_rendered *r)
{
	int i;

	for (i = 0; i < r->n; i++)
		free(r->rows[i]);
	free(r->rows);
	free(r->src);
	memset(r, 0, sizeof(*r));
}

/* Keep the rows of @rendered, at most @cap, each under the indent. A longer
 * text ends in a row that says so. */
static int ui_rendered_rows(struct fyai_ui *ui, struct ui_rendered *r,
			    const char *rendered, size_t len, int cap)
{
	const char *line = rendered, *end = rendered + len, *nl;
	int n = 0;

	r->rows = calloc((size_t)cap, sizeof(*r->rows));
	fyai_error_check(fyai_ui_ctx(ui), r->rows, err_out,
			 "cannot keep the rows of a question");
	while (line < end && n < cap) {
		nl = memchr(line, '\n', (size_t)(end - line));
		if (!nl)
			nl = end;
		if (n == cap - 1 && nl < end)
			nl = line;
		if (nl == line && n == cap - 1 && line < end)
			r->rows[n] = strdup("    \xe2\x80\xa6");
		else if (asprintf(&r->rows[n], "%*s%.*s",
				  UI_PREVIEW_INDENT, "", (int)(nl - line),
				  line) < 0)
			r->rows[n] = NULL;
		fyai_error_check(fyai_ui_ctx(ui), r->rows[n], err_out,
				 "cannot keep the rows of a question");
		r->n = ++n;
		line = nl < end ? nl + 1 : end;
	}
	return 0;

err_out:
	ui_rendered_clear(r);
	return -1;
}

/*
 * Render the Markdown @text into @r, at most @cap rows at the width @cols.
 * The rows are kept until the text, the width or the cap changes. Returns
 * the number of rows; an empty text, or a cap under three rows, has none.
 */
static int ui_rendered_update(struct fyai_ui *ui, struct ui_rendered *r,
			      const char *text, int cols, int cap)
{
	struct fyai_buf out = { 0 };
	struct fyai_cfg *cfg = fyai_ui_ctx(ui)->cfg;
	int saved, rc;

	if (fy_str_empty(text) || cap < 3) {
		ui_rendered_clear(r);
		return 0;
	}
	if (r->src && !strcmp(r->src, text) && r->cols == cols &&
	    r->cap == cap)
		return r->n;
	ui_rendered_clear(r);
	saved = fyai_width_reserve_begin(cfg, UI_PREVIEW_INDENT + 2);
	rc = markdown_render(cfg, text, strlen(text), &out,
			     markdown_color_enabled(cfg->color),
			     cfg->theme_variant);
	fyai_width_reserve_end(cfg, saved);
	if (rc) {
		fyai_warning(fyai_ui_ctx(ui), "cannot render the text of a question");
		free(out.data);
		return 0;
	}
	while (out.len && (out.data[out.len - 1] == '\n' ||
			   out.data[out.len - 1] == '\r'))
		out.len--;
	rc = ui_rendered_rows(ui, r, out.data ? out.data : "", out.len, cap);
	free(out.data);
	if (rc)
		return 0;
	r->src = strdup(text);
	if (!r->src) {
		fyai_warning(fyai_ui_ctx(ui), "cannot keep the text of a question");
		ui_rendered_clear(r);
		return 0;
	}
	r->cols = cols;
	r->cap = cap;
	return r->n;
}

static void ui_preview_clear(struct fyai_ui *ui)
{
	ui_rendered_clear(&ui->preview);
}

/* Render the preview of the option under the cursor; page panels render reviews. */
static int ui_preview_update(struct fyai_ui *ui, const struct ui_question *q,
			     int cols, int rows)
{
	const struct ui_qtext *t;
	const char *text;
	size_t opt;
	int cap;

	if (!q || ui_question_reviewing(q)) {
		ui_preview_clear(ui);
		return 0;
	}
	t = &q->text[q->cur];
	opt = q->cursor[q->cur];
	cap = rows / 3 < UI_PREVIEW_ROWS_MAX ? rows / 3 : UI_PREVIEW_ROWS_MAX;
	text = fy_str_empty(t->proposal) && opt < t->nopts && !t->multi ?
	       t->opt[opt].preview : NULL;
	return ui_rendered_update(ui, &ui->preview, text, cols, cap);
}

/* Write the answer given to question @i of @q as one line. */
static void ui_question_describe(const struct ui_question *q, size_t i,
				 char *out, size_t size)
{
	const struct ui_qtext *t = &q->text[i];
	size_t o, len = 0;
	int n;

	out[0] = '\0';
	for (o = 0; o < t->nopts; o++) {
		if (!(q->replies[i].selected & (1u << o)))
			continue;
		n = snprintf(out + len, size - len, "%s%s", len ? ", " : "",
			     t->opt[o].label);
		if (n < 0 || (size_t)n >= size - len)
			return;
		len += (size_t)n;
	}
	if (q->replies[i].other && *q->replies[i].other)
		(void)snprintf(out + len, size - len, "%s%s", len ? ", " : "",
			       q->replies[i].other);
}

/* Describe the question that the user is on, or the review, for the page.
 * The text is borrowed from @q and the buffers. */
static void ui_question_state(const struct ui_question *q,
			      struct fyai_page_ask *ask,
			      struct fyai_page_ask_option *options,
			      struct fyai_page_ask_review *lines,
			      char answers[][256])
{
	const struct ui_qtext *t;
	size_t i;

	memset(ask, 0, sizeof(*ask));
	ask->from = q->from;
	ask->count = q->nq;
	if (ui_question_reviewing(q)) {
		ask->index = q->nq - 1;
		ask->review = true;
		for (i = 0; i < q->nq; i++) {
			lines[i].header = q->text[i].header;
			ui_question_describe(q, i, answers[i], sizeof(answers[i]));
			lines[i].answer = answers[i];
		}
		ask->lines = lines;
		ask->nlines = q->nq;
		return;
	}
	t = &q->text[q->cur];
	ask->index = q->cur;
	ask->header = t->header;
	ask->question = t->question;
	ask->multi = t->multi;
	for (i = 0; i < t->nopts; i++) {
		options[i].label = t->opt[i].label;
		options[i].description = t->opt[i].description;
		options[i].checked = q->replies[q->cur].selected & (1u << i);
	}
	ask->options = options;
	ask->noptions = t->nopts;
	ask->selected = q->cursor[q->cur];
}

/*
 * Copy @hint to @buf, cut to @cols columns with an ellipsis. A row of Markdown
 * wraps a longer hint onto a second row that the fit does not count.
 */
static const char *ui_hint_fit(const char *hint, int cols, char *buf,
			       size_t size)
{
	size_t len, keep, n;
	int w;

	if (fy_str_empty(hint) || cols <= 0)
		return hint;
	len = strlen(hint);
	if ((int)fymd_str_width(hint, len) <= cols)
		return hint;
	keep = 0;
	for (n = 1; n <= len; n++) {
		if (n < len && ((unsigned char)hint[n] & 0xc0) == 0x80)
			continue;
		w = (int)fymd_str_width(hint, n);
		if (w > cols - 1 || n + 4 > size)
			break;
		keep = n;
	}
	memcpy(buf, hint, keep);
	memcpy(buf + keep, "\xe2\x80\xa6", 4);
	return buf;
}

/*
 * Keep the waiting lines to the rows the page may give them: the count row
 * and the newest lines that fit, the oldest lines going first.
 */
static void ui_pending_fit(struct fyai_ui *ui, struct fyai_page_state *st,
			   int cols, int rows)
{
	char *source;
	size_t skip;
	int budget, n;

	free(ui->pending_fit);
	ui->pending_fit = NULL;
	if (!ui->pending_source || st->pending_rows <= 0)
		return;
	budget = fyai_page_pending_budget(st, rows);
	if (st->pending_rows + 1 <= budget)
		return;
	st->pending_source = NULL;
	st->pending_rows = 0;
	if (budget < 2)
		return;
	for (skip = 1; skip <= ui->pending_count; skip++) {
		source = ui_pending_source(ui, ui->pending_count, skip);
		if (!source) {
			fyai_warning(fyai_ui_ctx(ui), "cannot show the pending lines");
			return;
		}
		n = ui_markup_rows(source, cols);
		if (n + 1 <= budget) {
			ui->pending_fit = source;
			st->pending_source = source;
			st->pending_rows = n;
			return;
		}
		free(source);
	}
}

/*
 * The time since @started, milliseconds of the real-time clock, as the status
 * shows it. A clock set back shows no time.
 */
static void ui_elapsed_format(char *buf, size_t size, long long started)
{
	struct timespec now;
	long long secs;

	buf[0] = '\0';
	if (started <= 0 || clock_gettime(CLOCK_REALTIME, &now))
		return;
	secs = ((long long)now.tv_sec * 1000 + now.tv_nsec / 1000000 -
		started) / 1000;
	if (secs < 0)
		secs = 0;
	if (secs < 60)
		snprintf(buf, size, " %llds", secs);
	else
		snprintf(buf, size, " %lldm%02llds", secs / 60, secs % 60);
}

/*
 * What the stages of one frame of the page share. The state of the page
 * points into the arrays, so the frame outlives every stage.
 */
struct ui_page_frame {
	struct fyai_page_state st;
	struct fyai_page_layout layout;
	struct fyai_page_keys keys;
	struct fyai_page_tile tiles[FYAI_WORKPANE_TILES_MAX];
	struct fyai_page_ask ask;
	struct fyai_page_ask_option ask_options[FYAI_ASK_OPTIONS_MAX];
	struct fyai_page_ask_review ask_lines[FYAI_ASK_FORM_MAX];
	char ask_answers[FYAI_ASK_FORM_MAX][256];
	char elapsed[24], cap[512], hint_fit[256], header_fit[1024], header_row_fit[1024];
	char *activity;
	int cols, rows;
	int sep_cols;
	bool side;
};

/* Whether this is a sub-agent on a terminal that the user is not at. */
static bool ui_agent_unfocused(const struct fyai_ui *ui)
{
	const struct fyai_ctx *ctx = fyai_ui_ctx(ui);

	return fyai_agent_delegated(ctx) && ctx->cfg->agent_pty &&
	       !ctx->cfg->agent_focused && !ui->questions;
}

/* The layout, the header and the status of the frame. */
static int ui_page_frame_header(struct fyai_ui *ui, struct ui_page_frame *f)
{
	struct fyai_page_state *st = &f->st;
	struct fyai_page_layout *layout = &f->layout;
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	fy_generic turn;
	int rc;
	bool busy;

	rc = fytim_size(ui->ft, &f->cols, &f->rows);
	fyai_error_check(ctx, rc == FYTIM_OK, err_page,
			 "cannot read the terminal size for the page");
	st->screen_cols = f->cols;
	st->screen_rows = f->rows;
	/* The layout of the document is chosen before the fit: it says
	 * whether the pane takes f->rows of the page or a column beside it. */
	rc = fyai_page_layout(ui->page, f->cols, f->rows, layout);
	fyai_error_check(ctx, !rc, err_page,
			 "the page document has a layout that is not valid");
	/* The header names the layout. It is made again before this frame
	 * reads it: the f->rows it replaces are the header of the frame. */
	if (strcmp(ui->layout, layout->name) || ui->header_cols != f->cols) {
		snprintf(ui->layout, sizeof(ui->layout), "%s", layout->name);
		ui->header_cols = f->cols;
		fyai_session_banner_update(ctx);
	}
	/* A delegated sub-agent draws no header: the head of its tile in the
	 * parent names it already. */
	if (!fyai_agent_delegated(ctx)) {
		st->header = ui->status_top_source;
		ui->scrolled = ui->view &&
			       !fyai_transcript_view_at_end(ui->view);
		st->header_row = ui->status_top;
		if (ui->scrolled && !fy_str_empty(st->header)) {
			snprintf(f->header_fit, sizeof(f->header_fit), "%s%s",
				 ui->status_top_source, UI_SCROLLED_WORD);
			st->header = f->header_fit;
			snprintf(f->header_row_fit, sizeof(f->header_row_fit),
				 "%s%s", ui->status_top ? ui->status_top : "",
				 UI_SCROLLED_WORD);
			st->header_row = f->header_row_fit;
		}
	}
	st->header_right = ui->panel;
	st->header_right_cols = ui->panel_cols;
	st->header_acts = ui->panel ? ui->panel_acts : NULL;
	st->header_nacts = ui->panel_nacts;
	/* The turn state comes from the session store. */
	turn = fy_get(fyai_uimodel_get(ctx, FYAI_UI_SESSION), "turn",
		      fy_invalid);
	busy = fy_get(turn, "busy", false);
	if (busy) {
		ui_elapsed_format(f->elapsed, sizeof(f->elapsed),
				  fy_get(turn, "started", 0LL));
		if (!fyai_agent_delegated(ctx))
			st->elapsed = f->elapsed;
		f->activity = ui_indicator(ui, FYMD_INDICATOR_PENDING,
					(size_t)ui->activity_phase, NULL);
		st->activity = f->activity;
	}
	st->hint = ui_hint_fit(ui->status_hint,
			      f->cols - markdown_gutter_cols(ctx->cfg), f->hint_fit,
			      sizeof(f->hint_fit));
	st->status = ui->status_bottom;
	st->status_row = ui->status_bottom_row;
	return 0;
err_page:
	return -1;
}

/* The question that takes the input area. */
static int ui_page_frame_ask(struct fyai_ui *ui, struct ui_page_frame *f)
{
	struct fyai_page_state *st = &f->st;
	struct fyai_page_ask *ask = &f->ask;
	int cols = f->cols, rows = f->rows;
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	struct ui_question *q, *w;
	const char *typed;

	/* A question takes the input area; its options take the number keys
	 * while nothing is typed. */
	ui_questions_sync(ui);
	q = ui->questions;
	st->input_focus = ui->page_focus;
	st->input_mode = "prompt";
	if (q) {
		typed = fytim_input(ui->ft);
		st->input_mode = typed && *typed ? "ask_text" : "ask";
		ui_question_state(q, ask, f->ask_options, f->ask_lines, f->ask_answers);
		ask->bar = markdown_glyph(ctx->cfg, "select.bar",
			markdown_glyph(ctx->cfg, "pane.edge", "\xe2\x96\x8c"));
		ask->npreview = ui_preview_update(ui, q, cols, rows);
		ask->preview = (const char *const *)ui->preview.rows;
		ask->diff_text = ui_question_reviewing(q) ? NULL : q->text[q->cur].diff;
		ask->proposal_text = ui_question_reviewing(q) ? NULL :
			q->text[q->cur].proposal;
		ask->proposal = !ui_question_reviewing(q) &&
			       !fy_str_empty(q->text[q->cur].proposal);
		if (ask->npreview && !ask->proposal) {
			ask->preview_title = q->text[q->cur].opt[q->cursor[q->cur]].label;
		}
		for (w = q->next; w; w = w->next)
			ask->waiting++;
		/* Agents put one question at a time: count those behind it. */
		ask->waiting += (int)fyai_agents_questions_waiting(ctx);
		st->ask = ask;
	}
	return 0;
}

/* The work pane, the prompt and the chrome styles. */
static int ui_page_frame_pane(struct fyai_ui *ui, struct ui_page_frame *f)
{
	struct fyai_page_state *st = &f->st;
	struct fyai_page_layout *layout = &f->layout;
	struct fyai_page_keys *keys = &f->keys;
	int cols = f->cols;
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	struct fytim_workpane *pane;
	const char *rule_off;
	int n, rc;

	st->actions = ui_page_actions;
	st->nactions = ui_page_nactions;
	st->keys = keys;
	keys->count = 0;
	pane = fyai_workpane_pane(ctx->screen->workpane);
	/* The pane is an fy-grid of its tiles, sized first as they ask-> */
	n = ctx->cfg->tile_sep ?
	    fymd_str_width(ctx->cfg->tile_sep, strlen(ctx->cfg->tile_sep)) : 0;
	fyai_error_check(ctx, n >= 0, err_page,
			 "cannot measure the work pane separator");
	f->sep_cols = n;
	st->layout = layout->name;
	f->side = layout->side && pane && !fyai_workpane_hidden(ctx->screen->workpane);
	st->pane_side = f->side;
	/* Conversation content is made for the column it stands in, while
	 * the column of tiles stands beside it. */
	ui_side_width(ui, f->side ? cols - layout->pane_cols - f->sep_cols - 1 : 0);
	st->prompt_rows = fytim_prompt_rows(ui->ft);
	/* An agent the user is not at shows its transcript only; a question
	 * it has put still takes the input area. */
	if (ui_agent_unfocused(ui)) {
		st->prompt_rows = 0;
		st->status = NULL;
		st->status_row = NULL;
		st->hint = NULL;
	}
	/* The keys are at a sub-agent in the transcript: its own screen shows
	 * the input pane, so this one gives way. */
	if (ui->inline_keys_fn && fyai_tools_inline_agent_focused(ctx))
		st->prompt_rows = 0;
	if (!pane || fyai_workpane_hidden(ctx->screen->workpane) || f->side) {
		st->pane_rows = 0;
	} else {
		/* The tiles size to what the chrome leaves: the pane, its blank
		 * row and its cap counted. */
		st->pane_rows = 1;
		fyai_workpane_set_room(ctx->screen->workpane,
				       f->rows - fyai_page_chrome_rows(st));
		rc = fyai_workpane_page_grid(ctx->screen->workpane, 0,
					     ctx->cfg->tile_sep, f->sep_cols,
					     NULL, NULL, NULL, &st->pane_rows);
		fyai_error_check(ctx, !rc, err_page,
				 "cannot size the work pane for the page");
	}
	st->pane_below = fyai_workpane_position(ctx->screen->workpane) ==
			FYAI_WORKPANE_POS_BELOW;
	{
		char edge[256];
		uint32_t bg;
		bool focused = fy_str_empty(ui->page_focus) ? !ui->questions :
			!strcmp(ui->page_focus, "prompt");

		(void)fyai_ui_focus_ground(ctx, focused, &bg);
		(void)fytim_set_prompt_bg(ui->ft, bg);
		(void)fytim_set_prompt_edge(ui->ft, focused ?
			ui_edge(ui, edge, sizeof(edge)) : " ");
	}
	st->prompt_card = fytim_prompt_card(ui->ft);
	st->review = ui->page_review;
	st->completion = fytim_completion_active(ui->ft);
	st->gutter_cols = markdown_gutter_cols(ctx->cfg);
	/* The header and status styles of the band stack come from the theme. */
	if (ui->chrome_renderer) {
		if (fymd_renderer_get_style_pair(ui->chrome_renderer,
				FYMD_STYLE_HEADING, &st->header_on, &st->header_off))
			st->header_on = st->header_off = NULL;
		if (fymd_renderer_get_style_pair(ui->chrome_renderer,
				FYMD_STYLE_BLOCKQUOTE, &st->status_on,
				&st->status_off))
			st->status_on = st->status_off = NULL;
		/* The chrome of a tile: the rule style over dim. */
		if (fymd_renderer_get_style_pair(ui->chrome_renderer,
				FYMD_STYLE_RULE, &st->band_chrome, &rule_off))
			st->band_chrome = NULL;
	}
	st->control_chrome = ui_control_sgr(ui);
	/* The cap row of the pane: the slot draws no chrome of the pane. */
	if (ctx->cfg->work_cap && st->pane_rows > 0) {
		n = fyai_workpane_cap_source(ctx->screen->workpane, f->cap, sizeof(f->cap));
		if (n > 0 && (size_t)n < sizeof(f->cap)) {
			while (n > 0 && (f->cap[n - 1] == '\n' || f->cap[n - 1] == '\r'))
				f->cap[--n] = '\0';
			st->cap = f->cap;
		}
	}
	return 0;
err_page:
	return -1;
}

/* Add a line for each call of the transcript that stands in a panel. */
static int ui_live_panel_add(struct fyai_ui *ui, bool agents,
			     struct fyai_panel_list *pl)
{
	struct ui_live *l;
	char *last;
	int rc = 0;

	for (l = ui->live; l && !rc; l = l->next) {
		if (!l->collapsed || l->agent != agents)
			continue;
		last = l->last ? strdup(l->last) : NULL;
		rc = fyai_panel_list_add(pl, l->mark, l->title, last);
		free(last);
	}
	return rc;
}

/*
 * The MCP servers in the live panel, after the shells: a server that starts
 * or is down, and an event source that is up when display/live_sources asks.
 */
static int ui_mcp_panel_add(struct fyai_ui *ui, struct fyai_panel_list *pl)
{
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	fy_generic rows, row;
	const char *mark;
	char *last;
	int rc = 0;

	/* The MCP panel reads connection state from the UI model. */
	rows = fy_get(fyai_uimodel_get(ctx, FYAI_UI_PANELS), "mcp",
		      fy_seq_empty);
	fy_foreach(row, rows) {
		if (rc)
			break;
		if (fy_get(row, "quiet", false) && !ctx->cfg->live_sources)
			continue;
		mark = fy_get(row, "mark", "");
		last = strdup(fy_get(row, "last", ""));
		rc = fyai_panel_list_add(pl,
			!strcmp(mark, "running") ? FYAI_UI_MARK_RUNNING :
			!strcmp(mark, "failed") ? FYAI_UI_MARK_FAILED :
			FYAI_UI_MARK_OK, fy_get(row, "title", ""), last);
		free(last);
	}
	return rc;
}

/* The most work lines of the live panel: a quarter of the page. */
static int ui_work_panel_max(int rows)
{
	return rows / 4 > 2 ? rows / 4 : 2;
}

/*
 * The work lines of the live panel of @st: one line for each tile that the
 * sizing of the pane let overflow. A popup or a delegated agent shows none.
 */
static int ui_work_panels(struct fyai_ui *ui, struct fyai_page_state *st,
			  int cols, int rows)
{
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	struct fyai_workpane_manager *wm = ctx->screen->workpane;
	static const struct {
		enum fymd_indicator_state state;
		const char *role;
	} states[] = {
		[FYAI_UI_MARK_RUNNING] = { FYMD_INDICATOR_PENDING, "tool.pending" },
		[FYAI_UI_MARK_OK] = { FYMD_INDICATOR_SUCCESS, "tool.ok" },
		[FYAI_UI_MARK_FAILED] = { FYMD_INDICATOR_FAILURE, "tool.fail" },
	};
	struct ui_mark spec[ARRAY_SIZE(states)];
	struct fyai_panel_list pl;
	char mark[ARRAY_SIZE(states)][UI_MARK_MAX], blank[UI_MARK_MAX];
	const char *marks[ARRAY_SIZE(states)];
	size_t frame, i;
	int mark_cols, rc;

	free(ui->work_source);
	ui->work_source = NULL;
	ui->work_blink = false;
	if (fyai_agent_delegated(ctx) || st->popup_title)
		return 0;
	frame = (size_t)(ui->activity_phase < 0 ? 0 : ui->activity_phase);
	for (i = 0; i < ARRAY_SIZE(states); i++) {
		spec[i].glyph = ui_indicator_frame(ui, states[i].state, frame);
		spec[i].first = ui_indicator_frame(ui, states[i].state, 0);
		spec[i].role = states[i].role;
	}
	if (ui_marks_markup(ui, spec, ARRAY_SIZE(states), mark, marks, blank,
			    &mark_cols))
		return -1;
	/* One list: the agents, then the shells, under one count. */
	fyai_panel_list_init(&pl, marks, mark_cols, blank, cols,
			     ui_work_panel_max(rows));
	rc = fyai_workpane_panel_add(wm, true, &pl) ||
	     ui_live_panel_add(ui, true, &pl) ||
	     fyai_workpane_panel_add(wm, false, &pl) ||
	     ui_live_panel_add(ui, false, &pl) ||
	     ui_mcp_panel_add(ui, &pl);
	ui->work_blink = pl.blinks;
	ui->work_source = fyai_panel_list_finish(&pl);
	if (rc)
		return -1;
	st->work.source = ui->work_source;
	st->work.rows = ui_markup_rows(ui->work_source, cols);
	st->work.shown = ui->work_source != NULL;
	return 0;
}

/* The tiles, the panels and the fit of the page. */
static int ui_page_frame_fit(struct fyai_ui *ui, struct ui_page_frame *f)
{
	struct fyai_page_state *st = &f->st;
	struct fyai_page_tile *tiles = f->tiles;
	int cols = f->cols, rows = f->rows;
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	struct fyai_page_state base;
	const char *typed;
	int rc;

	/* The tiles that hold a surface, which the page draws itself. */
	/* What the user types shows the live rows of a tile of text again. */
	typed = fytim_input(ui->ft);
	if (ui_typed_changed(ui, typed)) {
		fyai_workpane_bands_follow(ctx->screen->workpane);
		/* Typing shows the end of the transcript, where the reply
		 * will stand. */
		ui_view_to_end(ui);
	}
	ui->scrolled = ui->view &&
		       !fyai_transcript_view_at_end(ui->view);
	st->transcript_scrolled = ui->scrolled;
	st->ntiles = fyai_workpane_page_tiles(ctx->screen->workpane, tiles,
					     FYAI_WORKPANE_TILES_MAX);
	st->tiles = tiles;
	/* A short result goes when the user types. */
	typed = fytim_input(ui->ft);
	if (ui->note_nlines &&
	    strcmp(typed ? typed : "", ui->note_input ? ui->note_input : ""))
		ui_note_clear(ui);
	st->note_lines = (const char *const *)ui->note;
	st->note_nlines = ui->note_nlines;
	/* The todo panel follows the panels store. */
	if (fyai_uimodel_seq(ctx, FYAI_UI_PANELS) != ui->todo_seq) {
		ui->todo_seq = fyai_uimodel_seq(ctx, FYAI_UI_PANELS);
		ui_todo_rebuild(ui);
		ui->todo_shown = ui->todo_source != NULL;
		ui_fleet_rebuild(ui);
		ui->frame_pending = true;
	}
	if (ui->todo_source && ui->todo_cols != cols) {
		ui->todo_rows = ui_markup_rows(ui->todo_source, cols);
		ui->todo_cols = cols;
	}
	if (ui->fleet_source && ui->fleet_cols != cols) {
		ui->fleet_rows = ui_markup_rows(ui->fleet_source, cols);
		ui->fleet_cols = cols;
	}
	if (ui->pending_source && ui->pending_cols != cols) {
		ui->pending_rows = ui_markup_rows(ui->pending_source, cols);
		ui->pending_cols = cols;
	}
	st->pending_source = ui->pending_source;
	st->pending_rows = ui->pending_source ? ui->pending_rows : 0;
	st->todo_source = ui->todo_source;
	st->todo_rows = ui->todo_rows;
	st->todo_shown = ui->todo_shown &&
			!fyai_agent_delegated(ctx) &&
			!st->popup_title;
	st->fleet_source = ui->fleet_source;
	st->fleet_rows = ui->fleet_rows;
	st->fleet_shown = ui->fleet_source && !fyai_agent_delegated(ctx) &&
			  !st->popup_title;
	st->glyph_expand = markdown_glyph(ctx->cfg, "tile.maximize", NULL);
	st->glyph_collapse = markdown_glyph(ctx->cfg, "tile.minimize", NULL);
	st->glyph_close = markdown_glyph(ctx->cfg, "tile.close", NULL);
	st->pane_full = ui_tile_full(ui);
	st->popup_title = ui_popup_open(ui) ? ui->popup_title : NULL;
	if (ui_popup_compact(ui)) {
		st->log_title = ui->popup_title;
		st->log_rows = fyai_transcript_view_rows(ui->popup);
		if (st->log_rows > UI_LOG_ROWS)
			st->log_rows = UI_LOG_ROWS;
		if (st->log_rows < 1)
			st->log_rows = 1;
	}
	rc = ui_work_panels(ui, st, cols, rows);
	fyai_error_check(ctx, !rc, err_page,
			 "cannot make the work lines of the live panel");
	/* The calls of the transcript size to what the chrome leaves, the
	 * panels they go to not counted. */
	base = *st;
	base.work.shown = false;
	ui->live_room = rows - fyai_page_chrome_rows(&base);
	ui_pending_fit(ui, st, cols, rows);
	fyai_page_fit(st, rows);
	rc = fyai_page_fit_document(ui->page, st, cols, rows);
	fyai_error_check(ctx, !rc, err_page, "cannot fit the page document");
	if (ui_popup_compact(ui)) {
		ui->popup_rows = st->log_rows;
		st->log_lines = fyai_transcript_view_window(ui->popup,
			st->log_rows, &st->log_nlines);
	}
	if (ui_popup_open(ui)) {
		ui->popup_rows = st->popup_rows;
		st->popup_lines = fyai_transcript_view_window(ui->popup,
			st->popup_rows, &st->popup_nlines);
	}
	return 0;
err_page:
	return -1;
}

/*
 * Send the final rows of the view that stand above a region of @height rows
 * at its end to the scrollback of the terminal, once each and in order; a
 * region of zero rows sends them all. The first frame places the mark: what
 * stood on the screen before is the terminal's already.
 */
/*
 * The height at which the rows of a primary page leave for the scrollback:
 * the region as it stands without a pane in its band, or the tallest it has
 * been since the terminal took its size. A pane, a log or a panel that takes
 * rows of the region for a while hides the rows at its top and does not
 * send them: when it goes, the region shows them again, and a row that the
 * scrollback holds is never on the page too.
 */
static int ui_scroll_rows(struct fyai_ui *ui, const struct fyai_page_state *st,
			  bool side)
{
	int rows = st->transcript_rows;

	if (!side && !st->pane_side && st->pane_rows > 0)
		rows += st->pane_rows;
	if (ui->scroll_term_rows != ui->render_rows) {
		ui->scroll_term_rows = ui->render_rows;
		ui->scroll_rows = 0;
	}
	if (rows > ui->scroll_rows)
		ui->scroll_rows = rows;
	return ui->scroll_rows;
}

static int ui_scroll_out(struct fyai_ui *ui, int height)
{
	struct fyai_buf out = { 0 };
	size_t total, off, final, sent, i;
	int rc = 0;

	if (height < 0)
		return 0;
	total = fyai_transcript_view_rows(ui->view);
	final = fyai_transcript_view_final_rows(ui->view);
	off = total > (size_t)height ? total - (size_t)height : 0;
	if (off > final)
		off = final;
	if (!ui->scrolled_init) {
		ui->scrolled_init = true;
		fyai_transcript_view_set_sent(ui->view, off);
		return 0;
	}
	sent = fyai_transcript_view_sent(ui->view);
	for (i = sent; i < off && !rc; i++)
		rc = fyai_buf_append(&out, fyai_transcript_view_row(ui->view,
								    i)) ||
		     fyai_buf_append(&out, "\n");
	if (!rc && out.len)
		rc = fytim_commit(ui->ft, out.data, out.len) != FYTIM_OK;
	if (!rc && off > sent)
		fyai_transcript_view_set_sent(ui->view, off);
	free(out.data);
	return rc ? -1 : 0;
}

/* The transcript and the pane grids at the fitted rows. */
static int ui_page_frame_content(struct fyai_ui *ui, struct ui_page_frame *f)
{
	struct fyai_page_state *st = &f->st;
	struct fyai_page_layout *layout = &f->layout;
	int cols = f->cols;
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	const char *tail;
	int rc;

	tail = ui->stream_rows.data;

	if (ui->stream_changed) {
		rc = fyai_transcript_view_set_tail(ui->view, tail,
					   ui->stream_rows.len);
		fyai_error_check(ctx, !rc, err_page,
				 "cannot keep the live transcript rows");
		fyai_transcript_view_set_tail_final(ui->view,
			fyai_count_newlines(tail, ui->stream_frozen));
		ui->stream_changed = false;
	}
	/* The view is made at the width presented rows are made at. */
	rc = fyai_transcript_view_refresh(ctx, ui->view,
		ctx->cfg->render_width > 0 ? ctx->cfg->render_width : cols,
		st->transcript_rows);
	fyai_error_check(ctx, !rc, err_page,
			 "cannot refresh the fullscreen transcript");
	ui->view_rows = st->transcript_rows;
	st->transcript_lines = fyai_transcript_view_window(ui->view,
		st->transcript_rows, &st->transcript_nlines);
	/*
	 * A popup or a maximized tile leaves the transcript no rows:
	 * nothing leaves the top then.
	 */
	if (ui->primary && st->transcript_rows > 0) {
		rc = ui_scroll_out(ui, ui_scroll_rows(ui, st, f->side));
		fyai_error_check(ctx, !rc, err_page,
				 "cannot send rows to the scrollback");
	}
	/* Then written at the rows the chrome leaves it. */
	ui->pane_grid.len = 0;
	if (f->side && st->transcript_rows > 0) {
		/* One grid: the transcript beside the column of tiles. */
		rc = fyai_workpane_page_grid(ctx->screen->workpane,
					     st->transcript_rows, ctx->cfg->tile_sep,
					     f->sep_cols, layout,
					     "transcript",
					     &ui->pane_grid, NULL);
		fyai_error_check(ctx, !rc, err_page,
				 "cannot build the f->side column of the page");
		st->pane_source = ui->pane_grid.data;
	} else if (st->pane_rows > 0) {
		rc = fyai_workpane_page_grid(ctx->screen->workpane, st->pane_rows,
					     ctx->cfg->tile_sep, f->sep_cols,
					     NULL, NULL, &ui->pane_grid, NULL);
		fyai_error_check(ctx, !rc, err_page,
				 "cannot build the work pane page source");
		st->pane_source = ui->pane_grid.len ? ui->pane_grid.data : NULL;
	} else if (!fyai_workpane_hidden(ctx->screen->workpane)) {
		/* The chrome uses every row: no tile fits. */
		fyai_workpane_overflow_all(ctx->screen->workpane);
	}
	return 0;
err_page:
	return -1;
}

static void ui_page_update(struct fyai_ui *ui)
{
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	struct ui_page_frame f;
	int rc, i;

	if (!ui->page)
		return;
	ui_inline_keys_hold(ui);
	memset(&f, 0, sizeof(f));
	f.st.ctx = ctx;
	rc = ui_page_frame_header(ui, &f) ||
	     ui_page_frame_ask(ui, &f) ||
	     ui_page_frame_pane(ui, &f) ||
	     ui_page_frame_fit(ui, &f) ||
	     ui_page_frame_content(ui, &f);
	if (!rc)
		rc = fyai_page_publish(ui->page, ui->ft, &f.st, f.cols, f.rows);
	if (rc) {
		/* A frame of the page that cannot be built stops the page. */
		fyai_page_destroy(ui->page);
		ui->page = NULL;
		ui_side_width(ui, 0);
		fytim_page_clear(ui->ft);
		ui_page_keys_clear(ui);
		fyai_warning(ctx, "the page renderer stopped");
	} else {
		ui_page_keys_bind(ui, &f.keys);
		/* What the page gave a tile is the grant of the tile. A popup
		 * hides the tiles, and gives them nothing to size to. */
		for (i = 0; !ui_popup_open(ui) && i < f.st.ntiles; i++) {
			if (f.tiles[i].surface)
				fyai_workpane_tile_set_page_grant(ctx->screen->workpane,
					f.tiles[i].surface,
					f.tiles[i].granted_rows,
					f.tiles[i].granted_cols);
			else
				fyai_workpane_band_set_page_grant(ctx->screen->workpane,
					f.tiles[i].band,
					f.tiles[i].granted_rows,
					f.tiles[i].granted_cols);
		}
	}
	free(f.activity);
}

/*
 * Scroll the tile of text that the page slot @text names, "text:N", by @delta
 * rows. Returns false for any other slot.
 */
static bool ui_band_wheel(struct fyai_ui *ui, const char *text, size_t len,
			  int delta)
{
	char id[FYTIM_PAGE_ID_MAX + 1];
	unsigned long slot;
	char *end;

	if (!text || len < 6 || len > FYTIM_PAGE_ID_MAX ||
	    memcmp(text, "text:", 5))
		return false;
	memcpy(id, text, len);
	id[len] = '\0';
	slot = strtoul(id + 5, &end, 10);
	if (end == id + 5 || *end)
		return false;
	return fyai_workpane_band_scroll(fyai_ui_ctx(ui)->screen->workpane,
					 (unsigned int)slot, delta, false);
}

/* True when the work pane controls take the wheel over a tile. */
static bool ui_tile_scrolls(const struct fyai_ui *ui)
{
	return fyai_chrome_level(fyai_ui_ctx(ui)) != FYAI_CHROME_NONE;
}

/*
 * The tile the page draws in the region @text names: a "head:N", "screen:N"
 * or "tile:N" slot. NULL for any other region, and for no region.
 */
static struct fytim_surface *ui_slot_surface(struct fyai_ui *ui,
					     const char *text, size_t text_len)
{
	static const char *const prefixes[] = { "head:", "screen:", "tile:" };
	struct fytim_surface *sf = NULL;
	char id[FYTIM_PAGE_ID_MAX + 1];
	unsigned long slot;
	size_t len, i, plen;
	char *end;

	if (!text)
		return NULL;
	len = text_len < sizeof(id) - 1 ? text_len : sizeof(id) - 1;
	memcpy(id, text, len);
	id[len] = '\0';
	for (i = 0; i < ARRAY_SIZE(prefixes) && !sf; i++) {
		plen = strlen(prefixes[i]);
		if (strncmp(id, prefixes[i], plen))
			continue;
		slot = strtoul(id + plen, &end, 10);
		if (end != id + plen && !*end)
			sf = fyai_workpane_slot_surface(fyai_ui_ctx(ui)->screen->workpane,
							(unsigned int)slot);
	}
	return sf;
}

/*
 * Handle a click outside library-rendered tiles. Page-rendered tile slots
 * receive focus; all other locations return focus to the prompt.
 */
static void ui_click_off_tiles(struct fyai_ui *ui, const struct fytim_event *ev)
{
	struct fytim_surface *sf;

	sf = ui_slot_surface(ui, ev->text, ev->text_len);
	if (sf && fyai_workpane_minimized(fyai_ui_ctx(ui)->screen->workpane, sf)) {
		ui_tile_act(ui, sf, NULL);
		return;
	}
	if (sf && fyai_tools_focus_tile(fyai_ui_ctx(ui), sf))
		return;
	if (ev->text && ev->text_len == 6 && !memcmp(ev->text, "prompt", 6)) {
		ui_page_focus(fyai_ui_ctx(ui), "prompt");
		/* A click on the input box returns to the end. */
		ui_view_to_end(ui);
	}
	else if (ev->text && ev->text_len > 6 && !memcmp(ev->text, "panel:", 6)) {
		const char *focus = fyai_page_panel_focus(ui->page,
			fy_sprintfa("%.*s", (int)ev->text_len - 6, ev->text + 6));

		if (focus)
			ui_page_focus(fyai_ui_ctx(ui), focus);
	}
	fyai_tools_focus_prompt(fyai_ui_ctx(ui));
}

/*
 * Maximize @sf: in a fullscreen session it takes the whole page and the keys.
 * A second maximize of the same tile gives the page back. Elsewhere it zooms.
 */
static void ui_tile_maximize(struct fyai_ui *ui, struct fytim_surface *sf)
{
	struct fyai_workpane_manager *wm = fyai_ui_ctx(ui)->screen->workpane;
	int rc;

	if (fyai_workpane_zoomed(wm) == sf) {
		ui->tile_full = NULL;
		(void)fyai_ui_surface_zoom(fyai_ui_ctx(ui), NULL);
		ui->frame_pending = true;
		return;
	}
	rc = fyai_ui_surface_zoom(fyai_ui_ctx(ui), sf);
	if (rc) {
		fyai_warning(fyai_ui_ctx(ui), "cannot maximize the tile");
		return;
	}
	ui->tile_full = sf;
	if (!fyai_tools_focus_tile(fyai_ui_ctx(ui), sf))
		fyai_warning(fyai_ui_ctx(ui),
			     "cannot give the maximized tile the keys");
	ui->frame_pending = true;
}

/* Whether a tile holds the whole page. A tile that is no longer zoomed, or
 * that is gone, gives it back. */
static bool ui_tile_full(struct fyai_ui *ui)
{
	if (ui->tile_full &&
	    fyai_workpane_zoomed(fyai_ui_ctx(ui)->screen->workpane) != ui->tile_full)
		ui->tile_full = NULL;
	return ui->tile_full != NULL;
}

/*
 * Handle a click on tile @sf. @id identifies a minimize or maximize button;
 * NULL and "tile:focus" focus the header. Restore a minimized tile first.
 */
static void ui_tile_act(struct fyai_ui *ui, struct fytim_surface *sf,
			const char *id)
{
	struct fyai_workpane_manager *wm = fyai_ui_ctx(ui)->screen->workpane;
	bool minimized = fyai_workpane_minimized(wm, sf);

	if (id && !strcmp(id, "tile:minimize")) {
		(void)fyai_workpane_set_minimized(wm, sf, !minimized);
		return;
	}
	if (minimized)
		(void)fyai_workpane_set_minimized(wm, sf, false);
	if (id && !strcmp(id, "tile:maximize")) {
		ui_tile_maximize(ui, sf);
		return;
	}
	(void)fyai_tools_focus_tile(fyai_ui_ctx(ui), sf);
}

/* A click on the head of @sf that the band stack drew, at its (@row, @col). */
static void ui_head_click(struct fyai_ui *ui, struct fytim_surface *sf,
			  int row, int col)
{
	const char *id;

	if (!sf || row < 0)
		return;
	id = fyai_workpane_tile_region_at(fyai_ui_ctx(ui)->screen->workpane, sf, (size_t)row,
					  col);
	if (id && !strcmp(id, "tile:close"))
		fyai_tools_surface_request(fyai_ui_ctx(ui), sf, 0);
	else
		ui_tile_act(ui, sf, id);
}

/* A drag over the transcript or the popup: copy the text of the rows it went
 * over. */
static void ui_select(struct fyai_ui *ui, const struct fytim_event *ev)
{
	struct fytim_surface *sf;
	enum fytim_result res;
	char *text;

	if (!ev->text)
		return;
	if (ev->text_len == 10 && !memcmp(ev->text, "transcript", 10)) {
		text = fyai_transcript_view_copy(ui->view, ui->view_rows,
						 ev->row, ev->col,
						 ev->end_row, ev->end_col);
	} else if (ui_popup_open(ui) && ev->text_len == 5 &&
		   !memcmp(ev->text, "popup", 5)) {
		text = fyai_transcript_view_copy(ui->popup, ui->popup_rows,
						 ev->row, ev->col,
						 ev->end_row, ev->end_col);
	} else if ((sf = ui_slot_surface(ui, ev->text, ev->text_len))) {
		/* A drag over a tile copies the cells of its screen. A program
		 * that reads the mouse has the drag: nothing is copied. */
		text = fyai_tools_surface_text(fyai_ui_ctx(ui), sf, ev->row,
					       ev->col, ev->end_row,
					       ev->end_col);
		if (!text) {
			fytim_selection_clear(ui->ft);
			return;
		}
	} else {
		fytim_selection_clear(ui->ft);
		return;
	}
	if (!text) {
		fyai_warning(fyai_ui_ctx(ui), "cannot copy the selection");
		return;
	}
	if (*text) {
		res = fytim_copy(ui->ft, text, strlen(text));
		if (res != FYTIM_OK)
			fyai_warning(fyai_ui_ctx(ui), "the terminal did not take the "
				     "selection: %s", fytim_result_string(res));
	}
	free(text);
}

/*
 * Handle a double click on the transcript. On the first row of a fenced block,
 * copy the block as the rows show it. On the title row of a tool call, show
 * the call in full in a pane with fyai_call_pane_open().
 */
static void ui_double_click(struct fyai_ui *ui, const struct fytim_event *ev)
{
	struct fyai_view_mark mark;
	enum fytim_result res;

	if (!ev->text || ev->text_len != 10 || memcmp(ev->text, "transcript", 10))
		return;
	if (!fyai_transcript_view_mark_at(ui->view, ui->view_rows, ev->row,
					  &mark))
		return;
	if (mark.kind == FYAI_VIEW_MARK_FENCE && mark.text) {
		res = fytim_copy(ui->ft, mark.text, strlen(mark.text));
		if (res != FYTIM_OK)
			fyai_warning(fyai_ui_ctx(ui), "the terminal did not take "
				     "the block: %s", fytim_result_string(res));
	} else if (mark.kind == FYAI_VIEW_MARK_CALL && mark.arg) {
		if (fyai_call_pane_open(fyai_ui_ctx(ui), mark.arg))
			fyai_warning(fyai_ui_ctx(ui), "cannot show the call");
		else
			ui->keep_tile_keys = true;
		ui->frame_pending = true;
	}
	fyai_view_mark_release(&mark);
}

/* The frame of the service: the size, the page, the pump and the owners. */
static void ui_pstatus_model(void *data, enum fyai_ui_store store,
			     unsigned long long seq, fy_generic root);

/* The reporter writes through the terminal library, which writes it whole. */
static int ui_pstatus_emit(void *data, const char *buf, size_t len)
{
	struct fyai_ui *ui = data;

	return ui->ft && fytim_emit(ui->ft, buf, len) == FYTIM_OK ? 0 : -1;
}

static enum fyai_event_action ui_service_frame(struct fyai_ui *ui)
{
	bool painted_frame;

	/* Recover a resize the signal path missed. A lost or coalesced
	 * SIGWINCH, or one delivered to a foreground child instead of
	 * this process, never reaches the event below; without a fresh
	 * sample the torn grant it left behind sticks, because nothing
	 * re-triggers the reconcile. The service already runs on the
	 * heal timer, so converge here: an unchanged size is a single
	 * ioctl that records nothing.
	 */
	if (ui->tty_fd >= 0) {
		int rows = 0, width = 0;

		if (terminal_window_size(ui->tty_fd, &rows, &width))
			ui_apply_resize(ui, rows, width);
	}
	fyai_ui_drain_output(fyai_ui_ctx(ui));
	/* The limit held a report: the status in force is sent as time allows. */
	if (ui->pst_held)
		ui_pstatus_model(fyai_ui_ctx(ui), FYAI_UI_SESSION, 0, fy_null);
	if (ui_activity_refresh(ui))
		return FYAIEA_ABORT;
	painted_frame = ui->frame_pending;
	/* Consume this request before callbacks can queue another frame. */
	if (painted_frame)
		ui->frame_pending = false;
	/* A block takes the separation of the rows the frame presents. */
	fyai_tools_inline_refence(fyai_ui_ctx(ui));
	/* Update layout state before reconciliation. */
	fyai_workpane_reconcile(fyai_ui_ctx(ui)->screen->workpane);
	ui_page_update(ui);
	ui_marker_update(ui, false);
	if (fytim_pump(ui->ft) != FYTIM_OK)
		return FYAIEA_ABORT;
	/* Apply grants through each tile owner. */
	fyai_workpane_layout_complete(fyai_ui_ctx(ui)->screen->workpane);
	fyai_tool_surfaces_publish(fyai_ui_ctx(ui));
	fyai_browser_service(fyai_ui_ctx(ui));
	fyai_agents_present(fyai_ui_ctx(ui));
	if (painted_frame) {
		ui->next_frame_ms =
			fyai_event_now_ms() +
			fyai_ui_ctx(ui)->cfg->tool_update_interval_ms;
	}
	return FYAIEA_CONTINUE;
}

/* A line the user typed: a command, a reply to a picker, or a queued turn. */
static void ui_event_line(struct fyai_ui *ui, const struct fytim_event *ev)
{
	/* Reset [image N] placeholder numbering for the next input line. */
	ui->paste_images = 0;
	/*
	 * A submitted line is typed input too. No frame has to show it first,
	 * so the next frame cannot tell by the input that the user typed.
	 */
	if (ui->note_nlines && !ui_line_blank(ev->text))
		ui_note_clear(ui);
	/* A form of this process takes the line first: a command of the view
	 * that asks for input, and the browser. */
	if (fyai_cmd_session_input(fyai_ui_ctx(ui), ev->text))
		return;
	if (fyai_browser_input(fyai_ui_ctx(ui), ev->text))
		return;
	/* A question of the session is answered before the line goes on. */
	if (ui->target_fn && !ui->questions) {
		if (!ui_line_blank(ev->text)) {
			ui->target_fn(ui->target_data, ev->text);
			(void)fytim_history_add(ui->ft, ev->text);
		}
		return;
	}
	/* The rest of a mirror's lines are for the process that owns the
	 * model: they are queued for the client. */
	if (fyai_uimodel_mirrored(fyai_ui_ctx(ui)))
		goto queue;
	if (fyai_agents_input(fyai_ui_ctx(ui), ev->text))
		return;
	if (ui->busy && !strcmp(ev->text, "/branches")) {
		(void)fyai_browser_open(fyai_ui_ctx(ui));
		return;
	}
	if (ui->busy && !strncmp(ev->text, "/branch attach ", 15)) {
		if (!fyai_agents_zoom(fyai_ui_ctx(ui), ev->text + 15, true))
			fyai_report(fyai_ui_ctx(ui), "no reachable live agent named %s", ev->text + 15);
		return;
	}
queue:
	if (!ui_line_blank(ev->text)) {
		ui_queue(ui, ev->text);
		(void)fytim_history_add(ui->ft, ev->text);
	}
}

/* Scroll the popup, a panel, a tile or the view that the wheel is over. */
static void ui_event_scrollback(struct fyai_ui *ui,
				const struct fytim_event *ev)
{
	struct fytim_surface *sf;

	/* An open popup covers the page: every scroll is its.
	 * Else a key, or the wheel over the transcript, scrolls
	 * the view. */
	if (ui_popup_open(ui)) {
		fyai_transcript_view_scroll(ui->popup, ev->delta,
					    ui->popup_rows);
		ui->frame_pending = true;
	} else if (ev->text && ev->text_len > 6 &&
		   !memcmp(ev->text, "panel:", 6)) {
		int step, n = ev->delta < 0 ? -ev->delta : ev->delta;
		const char *arg = fy_sprintfa("%.*s/%s",
			(int)ev->text_len - 6, ev->text + 6,
			ev->delta > 0 ? "up" : "down");

		for (step = 0; step < n; step++)
			ui_panel_scroll_act(fyai_ui_ctx(ui), arg);
	} else if (ui_tile_scrolls(ui) &&
		   ui_band_wheel(ui, ev->text, ev->text_len,
				 ev->delta)) {
		ui->frame_pending = true;
	} else if (ui_tile_scrolls(ui) &&
		   (sf = ui_slot_surface(ui, ev->text,
					 ev->text_len))) {
		/* The wheel over a tile the page draws is
		 * that tile's, as the library gives it the
		 * wheel over a tile it draws. */
		fyai_tools_surface_request(fyai_ui_ctx(ui), sf,
					   ev->delta);
	} else if (!ev->text || (ev->text_len == 10 &&
				 !memcmp(ev->text, "transcript",
					 10))) {
		fyai_transcript_view_scroll(ui->view, ev->delta,
					    ui->view_rows);
		ui->frame_pending = true;
	}
}

/* Act on one event of the terminal library. */
static void ui_event(struct fyai_ui *ui, struct fytim_event *ev)
{
	switch (ev->type) {
	case FYTIM_EVENT_LINE:
		ui_event_line(ui, ev);
		break;
	case FYTIM_EVENT_SCROLLBACK:
		ui_event_scrollback(ui, ev);
		break;
	case FYTIM_EVENT_INTERRUPT:
		if (fyai_tools_btw_dismiss_focused(fyai_ui_ctx(ui)))
			break;
		/* Escape only now; ^C arrives as SIGINT. Both mean
		 * the same thing to the session, except that Escape
		 * first clears a short result of an idle session. */
		if (ui->note_nlines && !ui->busy)
			ui_note_clear(ui);
		else
			(void)ui_interrupt(fyai_ui_ctx(ui), false);
		break;
	case FYTIM_EVENT_QUIT:
		ui->quit = true;
		ui->ready = true;
		fyai_loop_set_interrupted(fyai_ui_ctx(ui)->loop, true);
		break;
	case FYTIM_EVENT_EDIT:
		if (!ui->editor_request)
			(void)ui_edit_begin(ui);
		break;
	case FYTIM_EVENT_FOCUS_NEXT:
		/* Ctrl-Tab or Ctrl-T cycles terminal keyboard focus. */
		(void)fyai_tools_focus_next(fyai_ui_ctx(ui));
		/* What was typed after the key waits for the next
		 * frame, which reads it for the new owner. */
		fyai_ui_wake(fyai_ui_ctx(ui));
		break;
	case FYTIM_EVENT_KEYS_LOST:
		fyai_warning(fyai_ui_ctx(ui), "keys typed after a focus key "
			     "were lost: too many in one frame");
		break;
	case FYTIM_EVENT_ZOOM_ROWS_NEXT:
		fyai_workpane_cycle_disposition(fyai_ui_ctx(ui)->screen->workpane);
		break;
	case FYTIM_EVENT_RESIZE: {
		int rows = ev->height;
		int width = ev->width;

		/* Use one terminal snapshot for both dimensions. */
		(void)terminal_window_size(ui->tty_fd, &rows, &width);
		ui_apply_resize(ui, rows, width);
		fyai_cast_resize(ui->cast, width, rows);
		break;
	}
	case FYTIM_EVENT_REDRAW:
		/* Ctrl-L requests a clean repaint. */
		ui->repaint_pending = true;
		break;
	case FYTIM_EVENT_SCHEME:
		/* The terminal went light or dark: an auto theme follows it.
		 * The configuration adopts the new style as it does for a
		 * setting changed from the prompt. */
		if (fyai_markdown_scheme_changed(fyai_ui_ctx(ui)->cfg,
						 ev->light)) {
			fyai_markdown_load_style(fyai_ui_ctx(ui)->cfg);
			fyai_ui_config_changed(fyai_ui_ctx(ui));
		}
		break;
	case FYTIM_EVENT_CLIPBOARD:
		/*
		 * Reply to an OSC 5522 clipboard read. Late replies after a
		 * timeout arrive with no pending request; ignore them.
		 */
		if (ui->clip_pending)
			ui_clip_finish(ui, ev->clipboard, ev->text,
				       ev->text_len, false);
		break;
	case FYTIM_EVENT_GLYPH_WIDTH:
		/* A glyph is narrower than the rows made with it: make
		 * them again, as a change of width does. */
		fyai_transcript_view_invalidate(ui->view);
		ui->reflow_pending = true;
		ui->repaint_pending = true;
		ui->frame_pending = true;
		break;
	case FYTIM_EVENT_SURFACE_KEYS:
		/* The keys belong to a program, not to the prompt. */
		ui->keys_paste = ev->paste;
		if (ui->inline_focus && ui->inline_keys_fn)
			ui->inline_keys_fn(ui->inline_keys_data,
					   ev->text, ev->text_len);
		else if (ui->keys_fn)
			ui->keys_fn(ui->keys_data, ev->text,
				    ev->text_len);
		else
			(void)fyai_ui_keys_return(fyai_ui_ctx(ui), ev->text,
						  ev->text_len);
		ui->keys_paste = FYTIM_PASTE_NONE;
		break;
	case FYTIM_EVENT_SURFACE_ZOOM:
		/* Toggle zoom for the selected tile. */
		(void)fyai_ui_surface_zoom(fyai_ui_ctx(ui),
			fyai_workpane_zoomed(fyai_ui_ctx(ui)->screen->workpane) ==
				ev->surface ? NULL : ev->surface);
		break;
	case FYTIM_EVENT_SURFACE_CLICK:
		ui_head_click(ui, ev->surface, ev->row, ev->col);
		break;
	case FYTIM_EVENT_SURFACE_FOCUS:
		/* Clicking a tile gives it keyboard focus. */
		(void)fyai_tools_focus_tile(fyai_ui_ctx(ui), ev->surface);
		break;
	case FYTIM_EVENT_FOCUS_PROMPT:
		/* The press of the double click that opened a tile reports as a
		 * click off the tiles: it must not take the keys back. */
		if (!ui->keep_tile_keys)
			ui_click_off_tiles(ui, ev);
		break;
	case FYTIM_EVENT_ACT:
		ui_act(ui, ev);
		break;
	case FYTIM_EVENT_KEY:
		ui_page_key(ui, ev);
		break;
	case FYTIM_EVENT_SELECT:
		ui_select(ui, ev);
		break;
	case FYTIM_EVENT_DOUBLE_CLICK:
		ui_double_click(ui, ev);
		break;
	case FYTIM_EVENT_SURFACE_CLOSE:
	case FYTIM_EVENT_SURFACE_SCROLL:
		/* Route tile controls to the component that owns the work. */
		fyai_tools_surface_request(fyai_ui_ctx(ui), ev->surface,
					   ev->type ==
					   FYTIM_EVENT_SURFACE_CLOSE
						? 0 : ev->delta);
		break;
	default:
		break;
	}
}

/* Repaint or reflow what a resize, a redraw or a glyph change asked for. */
static void ui_service_settle(struct fyai_ui *ui)
{
	/* Delegated agents repaint only their live result. */
	if (ui->repaint_pending && fyai_agent_delegated(fyai_ui_ctx(ui)))
		ui->repaint_pending = false;
	/*
	 * The page has no screen of committed rows to clear: its view is made
	 * again at the new width on the next frame.
	 */
	if (ui->repaint_pending) {
		ui->repaint_pending = false;
		ui->frame_pending = true;
	}
	if (ui->reflow_pending) {
		ui->reflow_pending = false;
		fyai_sink_reflow(fyai_ui_ctx(ui)->out->sink);
		fyai_sink_bands_reflow(fyai_ui_ctx(ui)->out->sink);
		ui->frame_pending = true;
	}
}

static enum fyai_event_action ui_service(struct fyai_ui *ui)
{
	struct fytim_event ev;
	enum fyai_event_action act;

	act = ui_service_frame(ui);
	if (act != FYAIEA_CONTINUE)
		return act;
	while (fytim_next_event(ui->ft, &ev))
		ui_event(ui, &ev);
	ui->keep_tile_keys = false;
	ui_clip_check(ui);
	if (ui->image_paste_wanted) {
		ui->image_paste_wanted = false;
		ui_image_paste(ui);
	}
	ui_service_settle(ui);
	ui_rearm(ui);
	return FYAIEA_CONTINUE;
}

static enum fyai_event_action ui_cb(const struct fyai_event *ev)
{
	return ui_service(ev->userdata);
}

static void ui_complete_cb(void *user, const char *text,
			   struct fytim_completions *comps)
{
	fyai_session_completion(user, text, comps);
}

/*
 * Give the probe result to the UI. The capabilities that the terminal
 * reported replace the guess from the environment, and the keys typed during
 * the probe are read before anything the terminal sends later.
 */
static void ui_adopt_probe(struct fyai_ctx *ctx, struct fyai_ui *ui,
			   const struct fypal_term *term)
{
	enum fytim_result rc;
	unsigned int on = 0, off = 0;

	if (term->flags & FYPAL_TERM_TRUECOLOR)
		on |= FYTIM_CAP_TRUECOLOR;
	/* without the DA1 reply, a missing reply does not mean "no" */
	if (term->flags & FYPAL_TERM_ANSWERED) {
		if (term->flags & FYPAL_TERM_SYNC)
			on |= FYTIM_CAP_SYNC_OUTPUT;
		else
			off |= FYTIM_CAP_SYNC_OUTPUT;
		if (term->flags & FYPAL_TERM_KITTY_KEYS)
			on |= FYTIM_CAP_KITTY_KEYBOARD;
		else
			off |= FYTIM_CAP_KITTY_KEYBOARD;
		if (term->flags & FYPAL_TERM_KITTY_GRAPHICS)
			on |= FYTIM_CAP_KITTY_GRAPHICS;
		else
			off |= FYTIM_CAP_KITTY_GRAPHICS;
		if (term->flags & FYPAL_TERM_SIXEL)
			on |= FYTIM_CAP_SIXEL_GRAPHICS;
		else
			off |= FYTIM_CAP_SIXEL_GRAPHICS;
	}
	ui->gfx = (_Bool)(term->flags & FYPAL_TERM_KITTY_GRAPHICS) &&
		  (_Bool)(term->flags & FYPAL_TERM_ANSWERED);
	ctx->screen->gfx_ui = ui->gfx ? ui : NULL;
	if (term->flags & FYPAL_TERM_CELL_PIXELS) {
		ui->cell_w = term->cell_width;
		ui->cell_h = term->cell_height;
	}
	rc = fytim_set_caps(ui->ft, on, off);
	if (rc != FYTIM_OK)
		fyai_warning(ctx, "cannot set the capabilities the terminal "
			     "reported: %s", fytim_result_string(rc));
	if (ctx->cfg->terminal_input_len) {
		rc = fytim_keys_return(ui->ft, ctx->cfg->terminal_input,
				       ctx->cfg->terminal_input_len);
		if (rc != FYTIM_OK)
			fyai_warning(ctx, "keys typed at startup are lost: %s",
				     fytim_result_string(rc));
	}
	free(ctx->cfg->terminal_input);
	ctx->cfg->terminal_input = NULL;
	ctx->cfg->terminal_input_len = 0;
}

/* The terminal library gives each run of bytes it writes to the recording. */
static void ui_cast_tap(const void *data, size_t len, void *user)
{
	fyai_cast_output(user, data, len);
}

/*
 * --cast names a file for an asciicast of what the terminal shows. It records
 * a session of a person, thus it is a debug aid: the file holds the whole
 * screen. The option is not passed on, so a program that this one starts does
 * not record to the same file.
 */
/*
 * The trace records that tell what the program did while the screen changed:
 * where a turn began and ended, each tool call, each process that started or
 * ended, and each warning and error. They go to the recording as markers.
 */
static void ui_trace_tap(const char *kind, const char *text, void *user)
{
	static const char *const quiet[] = {
		"sinkunit", "flowfence", "page", "workpane",
	};
	struct fyai_ui *ui = user;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(quiet); i++)
		if (!strcmp(kind, quiet[i]))
			return;
	fyai_cast_marker(ui->cast, fy_sprintfa("%s: %.200s", kind, text));
}

/* Tell the worker of a remote session to send, or stop sending, its markers. */
static void ui_cast_worker(struct fyai_ui *ui, bool on)
{
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);

	(void)fyai_uimodel_intent(ctx, "fyai_marks", fy_mapping("fyai",
		fy_mapping("cast", on, "cast_trace", on && !ctx->cfg->cast_compat)));
}

/* Start the recording @path of a screen of @cols by @rows. */
static int ui_cast_start(struct fyai_ui *ui, const char *path, int cols, int rows)
{
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	const struct fypal_term *term;
	char rgb[9];
	fy_generic props;

	/* What the program knew at the start, for the reader of the recording. A plain
	 * asciicast has nothing of ours: the header member and the trace markers stay out. */
	props = fy_invalid;
	if (!ctx->cfg->cast_compat) {
		props = fy_mapping("version", VERSION, "pid", (long long)getpid(),
				   "branch", fyai_ctx_branch(ctx),
				   "model", ctx->cfg->model ? ctx->cfg->model : "",
				   "sandbox_profile", ctx->cfg->sandbox_profile ?
					ctx->cfg->sandbox_profile : "none",
				   "sandbox_scope", ctx->cfg->sandbox_scope);
		/* The colours of the terminal, which the cells do not hold. */
		term = &ctx->cfg->terminal;
		if (term->flags & FYPAL_TERM_BACKGROUND) {
			snprintf(rgb, sizeof(rgb), "#%06x", term->background);
			props = fy_assoc(props, "background", rgb);
		}
		if (term->flags & FYPAL_TERM_FOREGROUND) {
			snprintf(rgb, sizeof(rgb), "#%06x", term->foreground);
			props = fy_assoc(props, "foreground", rgb);
		}
	}
	ui->cast = fyai_cast_open(ctx, path, cols, rows, "fyai", props);
	if (!ui->cast)
		return -1;
	ui->cast_path = strdup(path);
	(void)fytim_set_output_tap(ui->ft, ui_cast_tap, ui->cast);
	if (!ctx->cfg->cast_compat)
		fyai_diag_trace_tap(fyai_ctx_diag(fyai_ui_ctx(ui)), ui_trace_tap, ui);
	return 0;
}

static void ui_cast_open(struct fyai_ui *ui, int cols, int rows)
{
	const char *path = fyai_ui_ctx(ui)->cfg->cast_path;

	if (path && *path)
		(void)ui_cast_start(ui, path, cols, rows);
}

const char *fyai_ui_cast_path(const struct fyai_ctx *ctx)
{
	return ctx && ctx->screen->ui && ctx->screen->ui->cast ?
	       ctx->screen->ui->cast_path : NULL;
}

int fyai_ui_cast_start(struct fyai_ctx *ctx, const char *file, char **pathp)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	char *path;
	int width = 0, height = 0, rc;

	fyai_error_check(ctx, ui && ui->ft, err, "cast: this session has no terminal to record");
	fyai_error_check(ctx, !ui->cast, err, "cast: already recording to %s", ui->cast_path);
	path = fyai_path_next_free(file && *file ? file : ctx->cfg->record_file);
	fyai_error_check(ctx, path, err, "cast: no free name for the recording; "
			 "remove some of %s", ctx->cfg->record_file);
	(void)fytim_size(ui->ft, &width, &height);
	rc = ui_cast_start(ui, path, width, height);
	if (rc) {
		free(path);
		return -1;
	}
	ui_cast_worker(ui, true);
	/*
	 * The recording starts on a blank screen, and a frame writes only what
	 * differs from the last one: draw the page whole, or the recording
	 * holds the cells that changed and none of the rest.
	 */
	(void)fytim_redraw(ui->ft);
	fyai_ui_repaint(ctx);
	fyai_ui_header_refresh(ctx);
	if (pathp)
		*pathp = path;
	else
		free(path);
	return 0;
err:
	return -1;
}

int fyai_ui_cast_stop(struct fyai_ctx *ctx, char **pathp)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	fyai_error_check(ctx, ui && ui->cast, err, "cast: not recording");
	(void)fytim_set_output_tap(ui->ft, NULL, NULL);
	fyai_diag_trace_tap(fyai_ctx_diag(ctx), NULL, NULL);
	ui_cast_worker(ui, false);
	fyai_cast_close(ui->cast);
	ui->cast = NULL;
	if (pathp)
		*pathp = ui->cast_path;
	else
		free(ui->cast_path);
	ui->cast_path = NULL;
	fyai_ui_header_refresh(ctx);
	return 0;
err:
	return -1;
}

void fyai_ui_marker(struct fyai_ctx *ctx, const char *label)
{
	if (ctx && ctx->screen->ui)
		fyai_cast_marker(ctx->screen->ui->cast, label);
	else
		fyai_uistores_marker(ctx, label);
}

/*
 * The session store names the branch to resume. This process owns the
 * terminal, so it reports it: `fyai resume BRANCH` rejoins the live session
 * at its server, or starts it from the store.
 */
static void ui_resume_model(void *data, enum fyai_ui_store store,
			    unsigned long long seq, fy_generic root)
{
	struct fyai_ctx *ctx = data;
	struct fyai_resume_report *r = fyai_ctx_app(ctx)->resume;
	fy_generic v;
	const char *argv[3], *branch, *cwd;
	char exe[PATH_MAX];
	ssize_t n;

	(void)seq;
	if (store != FYAI_UI_SESSION || !r)
		return;
	v = fy_get(root, "resume", fy_null);
	if (!fy_is_mapping(v)) {
		(void)fyai_resume_report_clear(r);
		return;
	}
	branch = fy_get(v, "branch", "");
	cwd = fy_get(v, "cwd", "");
	/* The environment of a new terminal can differ: name the program. */
	n = fyai_host_executable_path(exe, sizeof(exe) - 1);
	if (n > 0) {
		exe[n] = '\0';
		argv[0] = exe;
	} else {
		argv[0] = "fyai";
	}
	argv[1] = "resume";
	argv[2] = branch;
	(void)fyai_resume_report_set(r, argv, 3, *cwd ? cwd : NULL);
}

/* Whether the list @children of the store holds a record named @id. */
static bool ui_pstatus_has(fy_generic children, const char *id)
{
	fy_generic item;

	fy_foreach(item, children)
		if (fy_equal(fy_get(item, "id", fy_invalid), id))
			return true;
	return false;
}

/*
 * Report the child records of the store, and remove those that the store no
 * longer holds: a shell that closed, an agent that ended.
 */
static bool ui_pstatus_children(struct fyai_ui *ui, fy_generic children)
{
	bool held = false;
	char ids[FYAI_PSTATUS_RECORDS][FYAI_PSTATUS_ID_MAX + 1];
	struct fyai_pstatus st;
	fy_generic item;
	size_t i, n;

	fy_foreach(item, children) {
		fyai_pstatus_from_generic(item, &st);
		if (st.id[0] && st.state != FYAI_PSTATUS_NONE &&
		    fyai_pstatus_report(ui->pstatus, &st) == -EAGAIN)
			held = true;
	}
	n = fyai_pstatus_live_ids(ui->pstatus, ids, FYAI_PSTATUS_RECORDS);
	for (i = 0; i < n; i++)
		if (!ui_pstatus_has(children, ids[i]) &&
		    fyai_pstatus_report_clear(ui->pstatus, ids[i]) == -EAGAIN)
			held = true;
	return held;
}

/*
 * The status of the session: what the model set, else what the session
 * itself knows: a question is blocked, a turn is working, the rest is idle.
 * It goes to the terminal and to the row under the prompt.
 */
static void ui_pstatus_model(void *data, enum fyai_ui_store store,
			     unsigned long long seq, fy_generic root)
{
	struct fyai_ctx *ctx = data;
	struct fyai_ui *ui = ctx->screen->ui;
	fy_generic sess;
	struct fyai_pstatus st;

	(void)seq; (void)root;
	if (!ui || (store != FYAI_UI_SESSION && store != FYAI_UI_QUESTIONS))
		return;
	sess = fyai_uimodel_get(ctx, FYAI_UI_SESSION);
	fyai_session_pstatus_current(ctx, &st);
	ui->pst = st;
	if (ui->pstatus) {
		ui->pst_held = fyai_pstatus_report(ui->pstatus, &st) == -EAGAIN;
		if (ui_pstatus_children(ui, fy_get(sess, "pstatus_children",
						   fy_seq_empty)))
			ui->pst_held = true;
	}
}

/*
 * Whether this process may report. A terminal that runs as root should not
 * resume programs, so auto leaves root out; always is the explicit opt-in.
 */
static bool ui_resume_allowed(const struct fyai_ctx *ctx)
{
	const char *mode = ctx->cfg->resume_report;

	if (!mode || !strcmp(mode, "auto"))
		return geteuid() != 0;
	return !strcmp(mode, "always");
}

int fyai_ui_open(struct fyai_ctx *ctx)
{
	const struct fypal_term *term;
	enum fyai_pstatus_mode mode;
	struct fytim_cfg cfg;
	struct fyai_ui *ui;
	struct fyai_event_loop *el;
	int ttyout = -1, rc;

	if (!ctx || !ctx->cfg->interactive || !isatty(STDIN_FILENO) ||
	    !isatty(STDOUT_FILENO))
		return 0;
	/* This process owns the terminal: it may report how to resume it. */
	if (ui_resume_allowed(ctx))
		fyai_resume_report_enable(fyai_ctx_app(ctx)->resume);
	ui = calloc(1, sizeof(*ui));
	if (!ui) return -1;
	ui->ctx = ctx;
	ui->tail = &ui->head;
	ui->out.saved = ui->out.reader = -1;
	ui->err.saved = ui->err.reader = -1;
	ui->tty_fd = -1;
	ctx->screen->ui = ui;
	/* The status follows the session and question stores. */
	ui->pst.progress = -1;
	mode = fyai_pstatus_mode_resolve(ctx->cfg);
	ui->pstatus = fyai_pstatus_reporter_open_emit(mode, ui_pstatus_emit, ui);
	ttyout = dup(STDOUT_FILENO);
	if (ttyout < 0) goto fail;
	fytim_cfg_default(&cfg);
	cfg.output_fd = ttyout;
	cfg.title = "fyai";
	/* Keep Ctrl-C as SIGINT so the watchdog can detect a stopped loop. */
	cfg.intr_signal = true;
	/* Grab the mouse only when work-pane controls require it. */
	cfg.mouse = fyai_workpane_wants_mouse(ctx);
	/* A fullscreen page takes the alternate screen, where its text is
	 * selected and copied. A primary page stands on the normal screen
	 * as a band as tall as the terminal, and the terminal keeps its
	 * scrollback. Both select the text of the transcript view and copy it
	 * through the terminal, as a grabbed mouse takes the selection of the
	 * terminal. */
	ui->primary = ctx->cfg->screen && !strcmp(ctx->cfg->screen, "primary");
	if (!ui->primary)
		cfg.screen = FYTIM_SCREEN_ALT;
	cfg.clipboard = true;
	ui->view = fyai_transcript_view_create();
	if (!ui->view) goto fail;
	/* Probe before the UI reads the terminal: the UI would take the
	 * replies as keys. */
	term = fyai_terminal_probe(ctx->cfg);
	/* A terminal that reports its scheme tells the UI when it changes. */
	cfg.scheme_reports = !!(term->flags & FYPAL_TERM_THEME_REPORT);
	/* Enable OSC 5522 clipboard reads when the probe confirms support. */
	ui->clip_enabled = ui_clip_wanted(ctx->cfg, term);
	cfg.clipboard_read = ui->clip_enabled;
	ui->ft = fytim_create(&cfg);
	if (!ui->ft) goto fail;
	fytim_set_paste_filter(ui->ft, ui_paste_filter, ui);
	fytim_set_legibility(ctx->cfg->legibility);
	/* The terminal library writes the reports: it owns the terminal. The
	 * resume report follows the session store, and starts from what it
	 * holds. */
	fyai_resume_report_set_emit(fyai_ctx_app(ctx)->resume,
				    ui_pstatus_emit, ui);
	if (fyai_uimodel_subscribe(ctx, ui_resume_model, ctx) == 0)
		ui_resume_model(ctx, FYAI_UI_SESSION, 0,
				fyai_uimodel_get(ctx, FYAI_UI_SESSION));
	if (mode != FYAI_PSTATUS_OFF &&
	    fyai_uimodel_subscribe(ctx, ui_pstatus_model, ctx) == 0)
		ui_pstatus_model(ctx, FYAI_UI_SESSION, 0,
				 fyai_uimodel_get(ctx, FYAI_UI_SESSION));
	ui_adopt_probe(ctx, ui, term);
	/* Markdown takes the widths the terminal library measures. */
	fymd_set_glyph_width(ui_glyph_width);
	/* A blank row stands above the header, as it does on the page. */
	(void)fytim_set_header_rows(ui->ft, 2);
	ui->tty_fd = ttyout;
	ttyout = -1;
	ctx->screen->workpane = fyai_workpane_create(ctx, ui->ft);
	if (!ctx->screen->workpane) goto fail;
	{
		int width = 0, height = 0;

		(void)fytim_size(ui->ft, &width, &height);
		ui->render_rows = height;
		ctx->cfg->render_width = width > 1 ? width - 1 : 0;
		/* Record the initial render width. */
		ui->render_cols = ctx->cfg->render_width;
		ui_cast_open(ui, width, height);
	}
	fyai_ui_config_reassert(ctx);
	ui_page_configure(ui);
	rc = fyai_ui_update_prompt_style(ctx);
	fyai_error_check(ctx, !rc, fail,
			 "failed to apply input bubble style");
	el = fyai_ctx_loop(ctx);
	if (!el || fyai_event_add_fd(el, fytim_poll_fd(ui->ft), FYAIEV_READ,
				     ui_cb, ui, &ui->input_src) ||
	    fyai_event_add_timer(el, 1, UI_HEAL_MS, ui_cb, ui, &ui->timer_src))
		goto fail;
	if (spool_open(&ui->out, STDOUT_FILENO) ||
	    spool_open(&ui->err, STDERR_FILENO))
		goto fail;
	/* Wake provider-bound turns when the terminal size changes. */
	(void)fyai_terminal_winch_open(ctx);
	ui_marker_update(ui, true);
	(void)fytim_history_set_max_len(ui->ft, 1000);
	(void)fytim_set_complete_fn(ui->ft, ui_complete_cb, ctx);
	ui_completion_configure(ctx);
	ui_keys_configure(ctx);
	ui_rearm(ui);
	return 0;
fail:
	if (ttyout >= 0) close(ttyout);
	fyai_ui_close(ctx);
	return -1;
}

void fyai_ui_config_reassert(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (!ui)
		return;
	ui->saved_color = ctx->cfg->color;
	if (!ctx->cfg->color || !strcmp(ctx->cfg->color, "auto"))
		ctx->cfg->color = "on";
	ctx->cfg->render_width = ui->side_cols ? ui->side_cols : ui->render_cols;
}

/*
 * Adopt the display configuration again. A live session holds it in the
 * library and in the work-pane manager, so a setting changed from the prompt
 * takes on the next frame and not on the next run.
 */
void fyai_ui_config_changed(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (!ui || !ui->ft)
		return;
	ui_marker_update(ui, true);
	(void)fyai_ui_update_prompt_style(ctx);
	ui_completion_configure(ctx);
	ui_keys_configure(ctx);
	ui_page_configure(ui);
	/* The manager owns pane geometry and configuration adoption. */
	fyai_browser_config_changed(ctx);
	fyai_tools_config_changed(ctx);
	fyai_workpane_adopt_config(ctx->screen->workpane);
	fyai_workpane_configure(ctx->screen->workpane);
	fyai_workpane_reconcile(ctx->screen->workpane);
	/* The rows of the transcript hold the styles of the theme they were
	 * made with: make them again, as a change of width does. */
	fyai_transcript_view_invalidate(ui->view);
	ui->reflow_pending = true;
	ui->repaint_pending = true;
	ui->frame_pending = true;
}

void fyai_ui_prompt_enabled(struct fyai_ctx *ctx, bool enabled)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (!ui || !ui->ft)
		return;
	(void)fytim_set_prompt_enabled(ui->ft, enabled);
}

void fyai_ui_close(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	struct ui_question *q;
	struct ui_line *l, *n;
	if (!ui) return;
	/*
	 * The user ended this terminal program: remove its record. A signal is
	 * the terminal ending, and an exec is this program continuing as the
	 * next image, which reports for itself.
	 */
	if (!ctx->cfg->attach_branch &&
	    !ctx->cfg->next_session && !ctx->cfg->reload_branch)
		(void)fyai_resume_report_clear(fyai_ctx_app(ctx)->resume);
	fyai_browser_close(ctx);
	fyai_agents_detach(ctx);
	fyai_ui_drain_output(ctx);
	/* A result drawn just before the exit is still a pending frame. */
	if (ui->ft && ui->page && ui->frame_pending)
		ui_page_update(ui);
	/* A primary page leaves its transcript on the screen: the band gives
	 * up the page and the rows still on it go to the scrollback above. */
	if (ui->ft && ui->primary && ui->view) {
		/* One blank row is the band that the close erases. */
		if (fytim_page_set(ui->ft, "\n", 1, NULL, 0) != FYTIM_OK ||
		    ui_scroll_out(ui, 0))
			fyai_warning(ctx, "cannot leave the transcript on the screen");
	}
	if (ui->ft)
		(void)fytim_pump(ui->ft);
	fyai_event_source_remove(ui->timer_src);
	ui->timer_src = NULL;
	fyai_event_source_remove(ui->input_src);
	ui->input_src = NULL;
	if (ui->editor_request) {
		fyai_editor_destroy(ui->editor_request);
		ui->editor_request = NULL;
	}
	if (ui->editor_path) {
		(void)unlink(ui->editor_path);
		free(ui->editor_path);
		ui->editor_path = NULL;
	}
	spool_restore(&ui->out, STDOUT_FILENO);
	spool_restore(&ui->err, STDERR_FILENO);
	/* The workpane frees the surfaces; nothing may keep one after it. */
	fyai_tools_display_closed(ctx);
	fyai_workpane_destroy(ctx->screen->workpane);
	ctx->screen->workpane = NULL;
	fyai_page_destroy(ui->page);
	ui->page = NULL;
	fyai_transcript_view_destroy(ui->view);
	ui->view = NULL;
	free(ui->leaving);
	ui->leaving = NULL;
	ui->nleaving = 0;
	ui_popup_close(ui);
	ui_note_clear(ui);
	free(ui->todo_source);
	free(ui->work_source);
	while (ui->live)
		ui_live_forget(ui, ui->live->key);
	free(ui->fleet_source);
	free(ui->pending_source);
	free(ui->pending_fit);
	free(ui->pane_grid.data);
	free(ui->stream_rows.data);
	free(ui->target_marker);
	free(ui->target_draft);
	free(ui->pane_out.data);
	free(ui->pane_span_out.data);
	free(ui->pane_kept);
	free(ui->held.data);
	ui_preview_clear(ui);
	/* Nobody can answer a question now. */
	while (ui->questions) {
		q = ui->questions;
		ui->questions = q->next;
		ui_question_free(q);
	}
	fyai_ask_settle_all(ctx);
	fymd_set_glyph_width(NULL);
	/* The last report removes the records, and needs the terminal. */
	fyai_uimodel_unsubscribe(ctx, ui_pstatus_model, ctx);
	fyai_pstatus_reporter_close(ui->pstatus);
	ui->pstatus = NULL;
	fyai_uimodel_unsubscribe(ctx, ui_resume_model, ctx);
	fyai_resume_report_set_emit(fyai_ctx_app(ctx)->resume, NULL, NULL);
	fyai_display_images_release(ctx);
	ctx->screen->gfx_ui = NULL;
	fytim_destroy(ui->ft);
	fyai_diag_trace_tap(fyai_ctx_diag(ctx), NULL, NULL);
	fyai_cast_close(ui->cast);
	free(ui->cast_path);
	fymd_renderer_destroy(ui->chrome_renderer);
	if (ui->tty_fd >= 0)
		close(ui->tty_fd);
	ui_tool_text_free(ui);
	fyai_imgconv_cancel(ui->clip_job);
	free(ui->clip_name);
	free(ui->clip_req_name);
	free(ui->status_bottom);
	free(ui->status_bottom_row);
	free(ui->status_top);
	free(ui->status_top_source);
	free(ui->panel);
	ctx->cfg->color = ui->saved_color;
	ctx->cfg->render_width = 0;
	for (l = ui->head; l; l = n) { n = l->next; free(l->text); free(l); }
	free(ui);
	ctx->screen->ui = NULL;
}

void fyai_ui_shell_begin(struct fyai_ctx *ctx, const char *title,
			 const char *command)
{
	struct fyai_ui *ui;

	fyai_ui_tool_begin(ctx, title);
	if (!fyai_ui_active(ctx))
		return;
	ui = ctx->screen->ui;
	ui->tool_command = strdup(command ? command : "");
	ui->activity_phase = -1;
	(void)ui_activity_refresh(ui);
}

void fyai_ui_pane_begin(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	/* The span of the command: the log store records its output. */
	fyai_uilog_begin(ctx);
	if (!ui)
		return;
	free(ui->pane_kept);
	ui->pane_kept = NULL;
	fyai_ui_drain_output(ctx);
	ui->pane_out.len = 0;
	fyai_diag_set_bare(fyai_ctx_diag(ctx), true);
	(void)fyai_diag_take_drained_max(fyai_ctx_diag(ctx));
	ui->capture_out = ui->out.off;
	ui->capture_err = ui->err.off;
	ui->capture = true;
}

/* The heading of the output of a command. The caller frees it. */
static char *ui_pane_heading(struct fyai_ui *ui, const char *title, bool error)
{
	struct fyai_cfg *cfg = fyai_ui_ctx(ui) ? fyai_ui_ctx(ui)->cfg : NULL;
	const char *color, *off;
	char *heading;
	size_t len;

	color = error ? markdown_role_on(cfg, "notice.sigil", "\033[31m") :
			markdown_role_on(cfg, "chrome", "\033[36m");
	off = markdown_role_off(cfg, error ? "notice.sigil" : "chrome",
				"\033[0m");
	if (!title)
		title = error ? "error" : "status";
	len = strlen(title) + strlen(color) + strlen(off) + FYAI_GLYPH_MAX + 2;
	heading = malloc(len);
	if (!heading)
		return NULL;
	/* A palette theme marks a diagnostic with ! and a report with ∷. */
	snprintf(heading, len, "%s%s %s%s", color,
		 markdown_glyph(cfg, error ? "gutter.diag" : "gutter.system",
				"●"),
		 title, off);
	return heading;
}

/* Draw the output of a command into the transcript, under the card of the
 * command, which names it, and keep it for the record of the command. */
static void ui_pane_to_transcript(struct fyai_ui *ui,
				  struct fyai_buf *out)
{
	struct fyai_flow *flow = fyai_sink_flow(fyai_ui_ctx(ui)->out->sink);
	struct fyai_buf washed = {0};
	uint32_t bg;
	int rc;

	(void)ui_flow_fence(fyai_ui_ctx(ui), FYAI_FLOW_NOTICE);
	/* The output stands on a ground of its own; the record keeps the rows
	 * without it, so a replay draws the ground of its own settings. */
	if (markdown_command_ground(fyai_ui_ctx(ui)->cfg, &bg)) {
		rc = markdown_ground_rows(fyai_ui_ctx(ui)->cfg, bg, out->data, out->len,
					  &washed);
		if (!rc && washed.len)
			rc = ui_present(ui, washed.data, washed.len);
	} else {
		rc = ui_present(ui, out->data, out->len);
	}
	if (rc || (out->data[out->len - 1] != '\n' && ui_present(ui, "\n", 1)))
		fyai_warning(fyai_ui_ctx(ui), "could not draw the output of a command");
	free(washed.data);
	fyai_flow_emitted(flow, FYAI_FLOW_NOTICE, true);
	free(ui->pane_kept);
	ui->pane_kept = strndup(out->data, out->len);
	if (!ui->pane_kept)
		fyai_warning(fyai_ui_ctx(ui), "could not keep the output of a command");
}

/* Keep an asynchronous notice distinct from conversation prose. */
static void ui_notice_to_transcript(struct fyai_ui *ui,
				    const char *heading,
				    struct fyai_buf *out)
{
	struct fyai_flow *flow = fyai_sink_flow(fyai_ui_ctx(ui)->out->sink);
	int rc;

	/* The published turn replaces earlier live rows on the next frame. */
	if (fyai_transcript_view_refresh(fyai_ui_ctx(ui), ui->view,
			fyai_ui_ctx(ui)->cfg->render_width > 0 ?
			fyai_ui_ctx(ui)->cfg->render_width : ui->render_cols,
			ui->view_rows))
		fyai_warning(fyai_ui_ctx(ui), "could not refresh the transcript for a notice");
	(void)ui_flow_fence(fyai_ui_ctx(ui), FYAI_FLOW_NOTICE);
	rc = ui_present(ui, heading, strlen(heading));
	if (!rc)
		rc = ui_present(ui, "\n", 1);
	if (!rc)
		rc = ui_present(ui, out->data, out->len);
	if (!rc && out->data[out->len - 1] != '\n')
		rc = ui_present(ui, "\n", 1);
	if (rc)
		fyai_warning(fyai_ui_ctx(ui), "could not draw the notice");
	fyai_flow_emitted(flow, FYAI_FLOW_NOTICE, true);
}

/*
 * Place the output @out of a command: in the transcript, above the status, in
 * the popup of the log, or in a notice band. @command: the output of a slash
 * command, which display/command_output places.
 */
static void ui_pane_place(struct fyai_ui *ui, const char *title, bool error,
			  enum fyai_error_type level, bool command,
			  struct fyai_buf *out)
{
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	char *heading;

	if (!out->len)
		return;
	/* A command that waits for input must keep the prompt accessible. */
	if ((ctx->screen->cmd_call && ctx->screen->cmd_call->input) ||
	    (command && !ui->pane_status &&
	     !strcmp(ctx->cfg->command_output, "transcript"))) {
		ui_pane_to_transcript(ui, out);
		return;
	}
	heading = ui_pane_heading(ui, title, error);
	if (!heading) {
		fyai_error(ctx, "could not make the heading of %s",
			   title ? title : "the command");
		return;
	}
	if (!command && !error &&
	    !strcmp(ctx->cfg->notice_output, "transcript")) {
		ui_notice_to_transcript(ui, heading, out);
		free(heading);
		return;
	}
	/* The page shows it above the status, or in its popup. */
	ui_popup_append(ui, level, heading, out->data, out->len);
	free(heading);
}

/*
 * End the span of a command. Its output enters the log store, and the
 * renderer of the model shows the entry through fyai_ui_log_show(). A mirror
 * writes no entry, so it places what the span captured.
 */
static void ui_pane_end(struct fyai_ctx *ctx, const char *title, bool error,
			bool show_output, bool command)
{
	struct fyai_buf out = {0};
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	enum fyai_error_type level = FYAIET_INFO;
	bool shown;

	if (ui) {
		/* The popup shows a diagnostic as its cause, with no module. */
		fyai_diag_set_bare(fyai_ctx_diag(ctx), false);
		level = fyai_diag_take_drained_max(fyai_ctx_diag(ctx));
		if (level < FYAIET_INFO)
			level = FYAIET_INFO;
		if (error && level < FYAIET_ERROR)
			level = FYAIET_ERROR;
	}
	if (!ui || !ui->capture) {
		fyai_uilog_end(ctx, title, error, show_output, command);
		return;
	}
	/* What the sink presented, then what a stray writer spooled. */
	if (ui->pane_out.len &&
	    fyai_buf_append_data(&out, ui->pane_out.data,
					ui->pane_out.len)) {
		fyai_error(ctx, "could not keep the output of %s",
			   title ? title : "the command");
		ui->capture = false;
		fyai_uilog_end(ctx, title, error, show_output, command);
		return;
	}
	ui->pane_out.len = 0;
	fflush(stdout);
	fflush(stderr);
	spool_capture(&ui->out, ui->capture_out, &out);
	spool_capture(&ui->err, ui->capture_err, &out);
	ui->capture = false;
	free(ui->pane_span_out.data);
	ui->pane_span_out = out;
	ui->pane_level = level;
	ui->pane_command = command;
	ui->pane_span = UI_SPAN_ENDING;
	fyai_uilog_end(ctx, title, error, show_output, command);
	shown = ui->pane_span == UI_SPAN_PLACED;
	ui->pane_span = UI_SPAN_NONE;
	/* No entry of the store: a command of a mirror runs here and writes no
	 * store, so its capture is its output. */
	if (!shown && fyai_uimodel_mirrored(ctx))
		ui_pane_place(ui, title, error, level, command, &ui->pane_span_out);
	free(ui->pane_span_out.data);
	memset(&ui->pane_span_out, 0, sizeof(ui->pane_span_out));
}

void fyai_ui_pane_capture(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (!ui)
		return;
	ui->pane_out.len = 0;
	ui->capture = true;
}

char *fyai_ui_pane_captured(struct fyai_ctx *ctx, size_t *lenp)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	char *rows;

	*lenp = 0;
	if (!ui)
		return NULL;
	ui->capture = false;
	rows = malloc(ui->pane_out.len + 1);
	fyai_error_check(ctx, rows, err, "cannot keep the output of a command");
	if (ui->pane_out.len)
		memcpy(rows, ui->pane_out.data, ui->pane_out.len);
	rows[ui->pane_out.len] = '\0';
	*lenp = ui->pane_out.len;
	ui->pane_out.len = 0;
	return rows;
err:
	ui->pane_out.len = 0;
	return NULL;
}

void fyai_ui_log_show(struct fyai_ctx *ctx, const char *title, bool error,
		      enum fyai_error_type level, bool entry_show_output,
		      bool entry_command, const char *rows, size_t len)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	struct fyai_buf out = {0};
	bool command = entry_command;

	/* The page places every result in its log, whatever @entry_show_output. */
	(void)entry_show_output;
	if (!ui)
		return;
	/* The entry of the span that ends: placed as the span says. */
	if (ui->pane_span == UI_SPAN_ENDING) {
		ui->pane_span = UI_SPAN_PLACED;
		command = ui->pane_command;
	}
	if (!len)
		return;
	if (fyai_buf_append_data(&out, rows, len)) {
		fyai_error(ctx, "could not keep the output of %s",
			   title ? title : "the command");
		return;
	}
	ui_pane_place(ui, title, error, level, command, &out);
	free(out.data);
}

void fyai_ui_pane_end(struct fyai_ctx *ctx, const char *title, bool error,
		      bool show_output)
{
	ui_pane_end(ctx, title, error, show_output, true);
}

void fyai_ui_pane_status(struct fyai_ctx *ctx, bool status)
{
	if (ctx && ctx->screen->ui)
		ctx->screen->ui->pane_status = status;
}

char *fyai_ui_pane_take(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	char *kept;

	if (!ui)
		return NULL;
	kept = ui->pane_kept;
	ui->pane_kept = NULL;
	return kept;
}

void fyai_ui_diag_drain(struct fyai_ctx *ctx, const char *title)
{
	struct fyai_diag *diag;
	bool error;

	if (!ctx || !ctx->cfg)
		return;
	diag = fyai_ctx_diag(ctx);
	/* A worker has no screen: the log store carries the error pane to its
	 * client. */
	if ((!fyai_ui_active(ctx) && !fyai_uimodel_consumed(ctx)) ||
	    !fyai_diag_pending(diag)) {
		fyai_diag_drain(diag);
		return;
	}
	/* A notice or a warning belongs to the panel too: drained to the
	 * error spool it would be drawn into the transcript. */
	error = fyai_diag_got_error(diag);
	fyai_ui_pane_begin(ctx);
	fyai_diag_drain(diag);
	ui_pane_end(ctx, error ? (title ? title : "error") : "notice", error,
		    true, false);
}

bool fyai_ui_active(const struct fyai_ctx *ctx) { return ctx && ctx->screen->ui; }

int fyai_ui_external_begin(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	int rc;

	if (!ui)
		return 0;
	fyai_error_check(ctx, !ui->external, err_out,
			 "external editor is already active");
	fyai_ui_drain_output(ctx);
	rc = fytim_suspend(ui->ft);
	fyai_error_check(ctx, rc == FYTIM_OK, err_out,
			 "could not suspend terminal UI");
	spool_restore(&ui->out, STDOUT_FILENO);
	spool_restore(&ui->err, STDERR_FILENO);
	ui->external = true;
	return 0;
err_out:
	return -1;
}

/* Restore the suspended external-editor state after an error. */
int fyai_ui_external_end(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	bool out_open = false;
	bool err_open = false;
	int rc;

	if (!ui)
		return 0;
	fyai_error_check(ctx, ui->external, err_out,
			 "external editor is not active");
	rc = spool_open(&ui->out, STDOUT_FILENO);
	fyai_error_check(ctx, !rc, err_spools,
			 "could not restore UI output spool");
	out_open = true;
	rc = spool_open(&ui->err, STDERR_FILENO);
	fyai_error_check(ctx, !rc, err_spools,
			 "could not restore UI error spool");
	err_open = true;
	if (ui->capture) {
		ui->capture_out = 0;
		ui->capture_err = 0;
	}
	ui->external = false;
	rc = fytim_resume(ui->ft);
	fyai_error_check(ctx, rc == FYTIM_OK, err_resume,
			 "could not resume terminal UI");
	return 0;

err_resume:
	ui->external = true;
err_spools:
	if (err_open)
		spool_restore(&ui->err, STDERR_FILENO);
	if (out_open)
		spool_restore(&ui->out, STDOUT_FILENO);
err_out:
	return -1;
}

/* The prompt stands on the ground a focused tile stands on: one setting
 * says where the keys are, wherever they went. */
static void ui_prompt_ground(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	uint32_t bg = 0;

	if (!ui || !ui->ft)
		return;
	if (!ui_focus_ground(ctx, &bg))
		bg = FYTIM_COLOR_DEFAULT;
	(void)fytim_set_prompt_bg(ui->ft, bg);
}

int fyai_ui_update_prompt_style(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	struct fymd_renderer_cfg rcfg;
	struct fymd_renderer *renderer = NULL;
	enum fytim_result res;
	const char *on, *off = NULL;
	char ground[64];
	char edge[128];
	static const struct {
		enum fymd_style_element element;
		enum fytim_chrome_style slot;
	} styles[] = {
		{ FYMD_STYLE_HEADING, FYTIM_CHROME_HEADER },
		{ FYMD_STYLE_BLOCKQUOTE, FYTIM_CHROME_STATUS },
		{ FYMD_STYLE_RULE, FYTIM_CHROME_WORKBAND },
		{ FYMD_STYLE_STRONG, FYTIM_CHROME_MARKER },
	};
	size_t i;
	int rc = -1, style_rc;

	if (!ui)
		return 0;
	if (!ctx->cfg->markdown) {
		fymd_renderer_destroy(ui->chrome_renderer);
		ui->chrome_renderer = NULL;
		(void)fytim_set_prompt_style(ui->ft, NULL);
		ui_prompt_ground(ctx);
		for (i = 0; i < sizeof(styles) / sizeof(styles[0]); i++)
			(void)fytim_set_chrome_style(ui->ft, styles[i].slot, NULL);
		(void)fytim_set_chrome_style(ui->ft, FYTIM_CHROME_CONTROL, NULL);
		(void)fytim_set_chrome_style(ui->ft, FYTIM_CHROME_POPUP, NULL);
		(void)fytim_set_chrome_style(ui->ft, FYTIM_CHROME_POPUP_SELECTED,
					     NULL);
		(void)fytim_set_chrome_style(ui->ft, FYTIM_CHROME_POPUP_BORDER,
					     NULL);
		(void)fytim_set_chrome_style(ui->ft, FYTIM_CHROME_POPUP_MATCH,
					     NULL);
		(void)fytim_set_completion_mark(ui->ft, NULL);
		(void)fytim_set_prompt_edge(ui->ft, NULL);
		return 0;
	}
	markdown_renderer_cfg(ctx->cfg, &rcfg, true,
			      ctx->cfg->theme_variant, 0);
	renderer = markdown_renderer_new(ctx->cfg, &rcfg);
	if (!renderer)
		return -1;
	style_rc = fymd_renderer_get_reverse_pair(renderer, &on, &off);
	if (style_rc)
		goto out;
	res = fytim_set_prompt_style(ui->ft, on);
	if (res != FYTIM_OK)
		goto out;
	ui_prompt_ground(ctx);
	ground[0] = '\0';
	markdown_fullscreen_ground_sgr(ctx->cfg, ground, sizeof(ground));
	/* A popup stands on the ground of the page it covers. */
	res = fytim_set_chrome_style(ui->ft, FYTIM_CHROME_POPUP,
				     *ground ? ground : NULL);
	if (res != FYTIM_OK)
		goto out;
	for (i = 0; i < sizeof(styles) / sizeof(styles[0]); i++) {
		style_rc = fymd_renderer_get_style_pair(renderer, styles[i].element,
						      &on, &off);
		if (style_rc)
			goto out;
		if (styles[i].slot == FYTIM_CHROME_STATUS && *ground)
			on = fy_sprintfa("%s%s", ground, on);
		res = fytim_set_chrome_style(ui->ft, styles[i].slot, on);
		if (res != FYTIM_OK)
			goto out;
	}
	rc = 0;
	fymd_renderer_destroy(ui->chrome_renderer);
	ui->chrome_renderer = renderer;
	renderer = NULL;
	on = ui_control_sgr(ui);
	res = fytim_set_chrome_style(ui->ft, FYTIM_CHROME_CONTROL, on);
	if (res != FYTIM_OK)
		fyai_warning(ctx, "cannot style the controls of the tiles: %s",
			     fytim_result_string(res));
	res = fytim_set_prompt_edge(ui->ft, ui_edge(ui, edge, sizeof(edge)));
	if (res != FYTIM_OK)
		fyai_warning(ctx, "cannot draw the edge of the prompt: %s",
			     fytim_result_string(res));
	ui_popup_style(ui);
out:
	fymd_renderer_destroy(renderer);
	(void)off;
	return rc;
}

/*
 * The SGR pair of @role of the palette theme, else of @element of the theme of
 * the chrome renderer. Both NULL without a renderer: the element is then not
 * styled. The strings are the theme's and live as long as it does.
 */
static void ui_theme_pair(struct fyai_ui *ui, const char *role,
			  enum fymd_style_element element, const char **onp,
			  const char **offp)
{
	const char *on = NULL, *off = NULL;

	*onp = *offp = NULL;
	if (!ui->chrome_renderer)
		return;
	if (fymd_renderer_get_style_pair(ui->chrome_renderer, element, &on,
					 &off))
		on = off = NULL;
	*onp = markdown_role_on(fyai_ui_ctx(ui)->cfg, role, on);
	*offp = markdown_role_off(fyai_ui_ctx(ui)->cfg, role, off);
}

void fyai_ui_theme_pair(struct fyai_ctx *ctx, const char *role, int element,
			const char **onp, const char **offp)
{
	*onp = *offp = NULL;
	if (ctx && ctx->screen->ui)
		ui_theme_pair(ctx->screen->ui, role, (enum fymd_style_element)element,
			      onp, offp);
}

/*
 * Return the SGR style for tile controls and the header-panel button. Use the
 * palette's text role, or the theme's strong style without a palette.
 */
static const char *ui_control_sgr(struct fyai_ui *ui)
{
	const char *on, *off;

	ui_theme_pair(ui, "text", FYMD_STYLE_STRONG, &on, &off);
	return on;
}

/*
 * Style the completion popup from the theme. Each element takes its popup
 * role, else the role or style of the chrome that says the same thing: the
 * frame is a rule, the selection stands on the ground of focus with the edge
 * mark, and the typed part of a label is the colour of the prompt. A popup
 * that cannot be styled is still drawn, so a failure is a warning.
 */
static void ui_popup_style(struct fyai_ui *ui)
{
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	const char *on, *off, *card = NULL;
	char edge[128];
	enum fytim_result res;

	ui_theme_pair(ui, "chrome.rule", FYMD_STYLE_RULE, &on, &off);
	on = markdown_role_on(ctx->cfg, "popup.border", on);
	res = fytim_set_chrome_style(ui->ft, FYTIM_CHROME_POPUP_BORDER, on);
	if (res == FYTIM_OK) {
		ui_theme_pair(ui, "prompt", FYMD_STYLE_STRONG, &on, &off);
		on = markdown_role_on(ctx->cfg, "popup.match", on);
		res = fytim_set_chrome_style(ui->ft, FYTIM_CHROME_POPUP_MATCH,
					     on);
	}
	if (res == FYTIM_OK) {
		if (fymd_renderer_get_reverse_pair(ui->chrome_renderer, &card,
						   &off))
			card = NULL;
		on = markdown_role_on(ctx->cfg, "pane.focus", card);
		on = markdown_role_on(ctx->cfg, "popup.selected", on);
		res = fytim_set_chrome_style(ui->ft,
					     FYTIM_CHROME_POPUP_SELECTED, on);
	}
	if (res == FYTIM_OK)
		res = fytim_set_completion_mark(ui->ft,
						ui_edge(ui, edge, sizeof(edge)));
	if (res != FYTIM_OK)
		fyai_warning(ctx, "cannot style the completion popup: %s",
			     fytim_result_string(res));
}

/* display/completion: auto opens the popup as the line is typed. */
static void ui_completion_configure(struct fyai_ctx *ctx)
{
	const char *mode = ctx->cfg->completion_mode;

	(void)fytim_set_completion_auto(ctx->screen->ui->ft,
					mode && !strcmp(mode, "auto"));
}

/* The keys of fyai in the surface mode, bound before display/keys: a surface
 * that holds the keys gets every key but these. */
static const struct fytim_keymap_entry ui_surface_keys[] = {
	{ "Ctrl-t", "fytim.focus.next" },
	{ "Ctrl-]", UI_ACT_FOCUS_PROMPT },
};

/* Whether @action is "", a built-in action of the terminal library or an
 * action of fyai. */
static bool ui_key_action_known(const char *action)
{
	size_t i;
	const char *name;

	if (!*action)
		return true;
	if (!strcmp(action, UI_ACT_FOCUS_PROMPT) ||
	    !strcmp(action, UI_ACT_MESSAGES) || !strcmp(action, UI_ACT_CAST) ||
	    !strcmp(action, UI_ACT_IMAGE_PASTE))
		return true;
	for (i = 0; (name = fytim_action_name(i)); i++)
		if (!strcmp(name, action))
			return true;
	return false;
}

/*
 * display/keys: the keys of the three modes of the terminal library. A mode
 * starts from its defaults, and the keys of the configuration go over them.
 * A mode that the library rejects keeps its defaults, and the cause is
 * reported once.
 */
static void ui_keys_configure(struct fyai_ctx *ctx)
{
	static const char *const modes[] = { "prompt", "completion", "surface" };
	struct fytim_keymap_entry entries[FYTIM_MODE_KEYS_MAX];
	fy_generic keys, table, key, action;
	size_t m, n;

	(void)fytim_set_chord_timeout(ctx->screen->ui->ft,
				      (unsigned)ctx->cfg->chord_timeout_ms);
	(void)fytim_set_idle_poll_ms(ctx->screen->ui->ft, ctx->cfg->idle_poll_ms);
	keys = fy_get(fy_get(ctx->cfg->config_doc, "display", fy_invalid),
		      "keys", fy_invalid);
	for (m = 0; m < sizeof modes / sizeof modes[0]; m++) {
		(void)fytim_mode_reset(ctx->screen->ui->ft, modes[m], 1);
		/* The prompt that addresses an agent is given back from here. */
		if (!strcmp(modes[m], "prompt") &&
		    fytim_mode_bind(ctx->screen->ui->ft, "prompt",
				    &ui_surface_keys[1], 1) != FYTIM_OK)
			fyai_warning(ctx, "the terminal library rejected the "
				     "focus key of the prompt");
		if (!strcmp(modes[m], "surface") &&
		    fytim_mode_bind(ctx->screen->ui->ft, "surface", ui_surface_keys,
				    sizeof ui_surface_keys /
				    sizeof ui_surface_keys[0]) != FYTIM_OK)
			fyai_warning(ctx, "the terminal library rejected the "
				     "focus keys of a surface");
		table = fy_get(keys, modes[m], fy_invalid);
		if (!fy_is_mapping(table))
			continue;
		n = 0;
		fy_foreach_key_value(key, action, table) {
			if (n >= FYTIM_MODE_KEYS_MAX)
				break;
			entries[n].key = fy_castp(&key, "");
			entries[n].action = fy_castp(&action, "");
			if (!ui_key_action_known(entries[n].action)) {
				fyai_warning(ctx, "display/keys: the key '%s' "
					     "of the mode '%s' names the "
					     "unknown action '%s'",
					     entries[n].key, modes[m],
					     entries[n].action);
				n = 0;
				break;
			}
			n++;
		}
		if (n && fytim_mode_bind(ctx->screen->ui->ft, modes[m], entries, n) !=
		    FYTIM_OK)
			fyai_warning(ctx, "display/keys: the terminal library "
				     "rejected the keys of the mode '%s'",
				     modes[m]);
	}
}

/* Encoded entries start with ASCII Record Separator and 'M'. */
#define HISTORY_ENCODED_PREFIX "\036M"

void fyai_ui_history_load(struct fyai_ctx *ctx, const char *path)
{
	char *line = NULL;
	char *decoded;
	size_t cap = 0;
	size_t j;
	ssize_t len;
	ssize_t i;
	FILE *fp;

	if (!fyai_ui_active(ctx) || !path || !(fp = fopen(path, "r"))) return;
	while ((len = getline(&line, &cap, fp)) >= 0) {
		while (len && (line[len - 1] == '\n' || line[len - 1] == '\r'))
			line[--len] = '\0';
		if (!len) continue;
		if (len < (ssize_t)(sizeof(HISTORY_ENCODED_PREFIX) - 1) ||
		    memcmp(line, HISTORY_ENCODED_PREFIX,
			   sizeof(HISTORY_ENCODED_PREFIX) - 1)) {
			(void)fytim_history_add(ctx->screen->ui->ft, line);
			continue;
		}
		decoded = malloc((size_t)len);
		if (!decoded) continue;
		j = 0;
		for (i = sizeof(HISTORY_ENCODED_PREFIX) - 1; i < len; i++) {
			if (line[i] == '\\' && i + 1 < len) {
				i++;
				decoded[j++] = line[i] == 'n' ? '\n' : line[i];
			} else {
				decoded[j++] = line[i];
			}
		}
		decoded[j] = '\0';
		(void)fytim_history_add(ctx->screen->ui->ft, decoded);
		free(decoded);
	}
	free(line);
	fclose(fp);
}

void fyai_ui_history_save(struct fyai_ctx *ctx, const char *path,
			  const char *line)
{
	FILE *fp;
	const char *p;
	if (!fyai_ui_active(ctx) || !path || !line || !(fp = fopen(path, "a"))) return;
	if (strchr(line, '\n') ||
	    !strncmp(line, HISTORY_ENCODED_PREFIX,
		     sizeof(HISTORY_ENCODED_PREFIX) - 1)) {
		fputs(HISTORY_ENCODED_PREFIX, fp);
		for (p = line; *p; p++) {
			if (*p == '\n') fputs("\\n", fp);
			else if (*p == '\\') fputs("\\\\", fp);
			else fputc(*p, fp);
		}
		fputc('\n', fp);
	} else {
		fprintf(fp, "%s\n", line);
	}
	fclose(fp);
}

char *fyai_ui_readline(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	if (!ui) return NULL;
	while (!ui->head && !ui->quit) {
		ui->ready = false;
		if (fyai_event_loop_run_until(fyai_ctx_loop(ctx), &ui->ready, -1))
			return NULL;
	}
	return fyai_ui_take_line(ctx);
}

char *fyai_ui_take_line(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	struct ui_line *line;
	char *text;

	if (!ui || ui->quit || !ui->head)
		return NULL;
	line = ui->head; ui->head = line->next;
	if (!ui->head) ui->tail = &ui->head;
	ui_pending_refresh(ui);
	ui->ready = ui->head != NULL;
	text = line->text;
	free(line);
	return text;
}

char *fyai_ui_take_line_nth(struct fyai_ctx *ctx, size_t n)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	struct ui_line **link, *line;
	char *text;

	if (!ui || ui->quit)
		return NULL;
	for (link = &ui->head; *link && n; link = &(*link)->next)
		n--;
	line = *link;
	if (!line)
		return NULL;
	*link = line->next;
	if (!line->next)
		ui->tail = link;
	ui_pending_refresh(ui);
	ui->ready = ui->head != NULL;
	text = line->text;
	free(line);
	return text;
}

/* The head of the input queue. The line stays queued. */
const char *fyai_ui_peek_line(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (!ui || ui->quit || !ui->head)
		return NULL;
	return ui->head->text;
}

const char *fyai_ui_peek_line_nth(struct fyai_ctx *ctx, size_t n)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	struct ui_line *line;

	if (!ui || ui->quit)
		return NULL;
	for (line = ui->head; line && n; line = line->next)
		n--;
	return line ? line->text : NULL;
}

bool fyai_ui_has_line(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	return ui && ui->head;
}

void fyai_ui_quit_request(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (!ui) {
		if (ctx)
			ctx->screen->quit = true;
		return;
	}
	ui->quit = true;
	ui->ready = true;
}

bool fyai_ui_quit_requested(const struct fyai_ctx *ctx)
{
	const struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	return !ui || (ui->quit && !ui->editor_request);
}

/* Schedule a frame to read the new terminal size. */
void fyai_ui_resized(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui;

	if (!fyai_ui_active(ctx))
		return;
	ui = ctx->screen->ui;
	ui_frame_now(ui);
	ui_rearm(ui);
}

bool fyai_ui_gfx(const struct fyai_ctx *ctx, unsigned int *cell_w,
		 unsigned int *cell_h)
{
	const struct fyai_ui *ui = ctx && ctx->screen ? ctx->screen->gfx_ui :
				   NULL;

	if (!ui)
		return false;
	*cell_w = ui->cell_w;
	*cell_h = ui->cell_h;
	return true;
}

int fyai_ui_gfx_emit(struct fyai_ctx *ctx, const char *buf, size_t len)
{
	struct fyai_ui *ui = ctx && ctx->screen ? ctx->screen->gfx_ui : NULL;

	if (!ui || !ui->ft || fytim_emit(ui->ft, buf, len) != FYTIM_OK)
		return -1;
	/* The library taps what it draws, not what the host emits. */
	if (ui->cast)
		fyai_cast_output(ui->cast, buf, len);
	return 0;
}

int fyai_ui_commit(struct fyai_ctx *ctx, const char *buf, size_t len)
{
	struct fyai_flow *flow;
	struct fyai_ui *ui;
	int rc;

	if (!fyai_ui_active(ctx))
		return -1;
	ui = ctx->screen->ui;
	if (ui->capture) {
		rc = fyai_buf_append_data(&ui->pane_out, buf, len);
		fyai_error_check(ctx, !rc, err_out,
				 "could not keep the output of a command");
		return 0;
	}
	if (len) {
		/* Blank rows the render supplies count toward the separation. */
		flow = fyai_sink_flow(ctx->out->sink);
		if (flow)
			flow->blank_rows += fyai_flow_lead_rows(buf, len);
		rc = ui_flow_fence(ctx, FYAI_FLOW_PROSE);
		fyai_error_check(ctx, !rc, err_out,
				 "could not fence resumed prose");
	}
	/* Keep one blank row. The manager supplies any more. */
	len = fyai_flow_trim_tail(buf, len, 1);
	rc = ui_present(ui, buf, len);
	fyai_error_check(ctx, !rc, err_out,
			 "could not commit transcript output");
	fyai_flow_observe(fyai_sink_flow(ctx->out->sink), buf, len);
	return 0;

err_out:
	return -1;
}

/* Keep frozen renderer rows in the fullscreen viewport. */
static int ui_stream_apply(struct fyai_ui *ui,
			   const struct markdown_update *u)
{
	struct fyai_buf *b = &ui->stream_rows;
	size_t pos = b->len, k, frozen;
	const char *nl;

	while (pos > ui->stream_frozen && b->data[pos - 1] != '\n')
		pos--;
	for (k = 0; k < u->backtrack && pos > ui->stream_frozen; k++) {
		pos--;
		while (pos > ui->stream_frozen && b->data[pos - 1] != '\n')
			pos--;
	}
	if (fyai_buf_reserve(b, pos + u->content_len + 1))
		return -1;
	b->len = pos;
	if (u->content_len) {
		memcpy(b->data + pos, u->content, u->content_len);
		b->len += u->content_len;
	}
	b->data[b->len] = '\0';
	frozen = ui->stream_frozen;
	for (k = 0; k < u->freeze && frozen < b->len; k++) {
		nl = memchr(b->data + frozen, '\n', b->len - frozen);
		if (!nl)
			break;
		frozen = (size_t)(nl - b->data) + 1;
	}
	ui->stream_frozen = frozen;
	ui->stream_changed = true;
	return 0;
}

void fyai_ui_tail_reflow_reset(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (!ui)
		return;
	ui->stream_rows.len = 0;
	if (ui->stream_rows.data)
		ui->stream_rows.data[0] = '\0';
	ui->stream_frozen = 0;
	ui->stream_changed = true;
}

int fyai_ui_tail_apply(struct fyai_ctx *ctx, const struct markdown_update *u)
{
	struct fyai_ui *ui;
	int rc;

	if (!fyai_ui_active(ctx))
		return -1;
	ui = ctx->screen->ui;
	/* A rowless push leaves the separation to the push that follows. */
	if (u->content_len || u->freeze) {
		rc = ui_flow_fence(ctx, FYAI_FLOW_PROSE);
		fyai_error_check(ctx, !rc, err_out,
				 "could not fence resumed prose");
	}
	/* A primary page draws the tail in its view and sends the rows that
	 * leave the top to the scrollback itself, in order: the library would
	 * commit the frozen rows of its own tail ahead of them. */
	if (!ui->primary) {
		rc = fytim_tail_apply(ui->ft, u->backtrack, u->content,
				      u->content_len, u->freeze);
		fyai_error_check(ctx, rc == FYTIM_OK, err_out,
				 "could not apply the transcript tail");
	}
	rc = ui_stream_apply(ui, u);
	fyai_error_check(ctx, !rc, err_out,
			 "could not keep the streaming transcript");
	ui->frame_pending = true;
	return 0;

err_out:
	return -1;
}

void fyai_ui_tail_finish(struct fyai_ctx *ctx, const char *buf, size_t len,
			 const char *md)
{
	struct fyai_ui *ui;
	size_t mark;

	if (!fyai_ui_active(ctx)) return;
	ui = ctx->screen->ui;
	mark = fyai_transcript_view_live_mark(ui->view);
	/*
	 * The rows the renderer froze are not in the healed render. The
	 * page keeps them in the stream rows, and they join the live rows
	 * here.
	 */
	if (ui->stream_frozen) {
		(void)ui_flow_fence(ctx, FYAI_FLOW_PROSE);
		(void)ui_present(ui, ui->stream_rows.data, ui->stream_frozen);
		fyai_flow_observe(fyai_sink_flow(ctx->out->sink),
				  ui->stream_rows.data, ui->stream_frozen);
	}
	/* The same fence: a healed render lands here when the tail drains. */
	if (len) {
		(void)ui_flow_fence(ctx, FYAI_FLOW_PROSE);
		(void)ui_present(ctx->screen->ui, buf, len);
		fyai_flow_observe(fyai_sink_flow(ctx->out->sink), buf, len);
	}
	/* The frozen rows and the healed rows are the render of @md. */
	ui_source_live(ui, mark, md, true);
	(void)fytim_tail_set(ctx->screen->ui->ft, NULL, 0);
	ctx->screen->ui->stream_rows.len = 0;
	if (ctx->screen->ui->stream_rows.data)
		ctx->screen->ui->stream_rows.data[0] = '\0';
	ctx->screen->ui->stream_frozen = 0;
	ctx->screen->ui->stream_changed = true;
}

int fyai_ui_prompt_target(struct fyai_ctx *ctx, const char *name,
			  fyai_ui_target_fn fn, void *data)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	char *marker = NULL, *draft;

	if (!ui)
		return -1;
	if (!name) {
		if (!ui->target_fn)
			return 0;
		ui->target_fn = NULL;
		ui->target_data = NULL;
		free(ui->target_marker);
		ui->target_marker = NULL;
		fyai_ui_input_set(ctx, ui->target_draft);
		free(ui->target_draft);
		ui->target_draft = NULL;
		/* A program that holds the keys keeps its own hint. */
		if (!ui->inline_keys_fn)
			fyai_ui_set_hint(ctx, NULL);
		goto out;
	}
	fyai_error_check(ctx, fn, err, "the prompt has nobody to address");
	if (asprintf(&marker, "%s %s", name, ui_ready_marker(ui)) < 0) {
		marker = NULL;
		goto err_keep;
	}
	draft = ui->target_fn ? NULL : fyai_ui_input_copy(ctx);
	if (!ui->target_fn && !draft)
		goto err_keep;
	if (draft)
		ui->target_draft = draft;
	ui->target_fn = fn;
	ui->target_data = data;
	free(ui->target_marker);
	ui->target_marker = marker;
	fyai_ui_input_set(ctx, "");
	fyai_ui_set_hint(ctx, "Ctrl-] returns to the prompt \xc2\xb7 "
			 "Ctrl-Tab/Ctrl-T moves focus");
out:
	ui_marker_update(ui, true);
	ui->frame_pending = true;
	fyai_ui_wake(ctx);
	return 0;
err_keep:
	free(marker);
	fyai_warning(ctx, "the prompt cannot address %s", name);
err:
	return -1;
}

char *fyai_ui_input_copy(struct fyai_ctx *ctx)
{
	char *draft;

	if (!ctx || !ctx->screen->ui)
		return NULL;
	draft = strdup(fytim_input(ctx->screen->ui->ft));
	if (!draft)
		fyai_warning(ctx, "cannot keep the typed line");
	return draft;
}

void fyai_ui_input_set(struct fyai_ctx *ctx, const char *text)
{
	if (!ctx || !ctx->screen->ui)
		return;
	/* The draft is the user's: a line that does not go back is lost. */
	if (fytim_set_input(ctx->screen->ui->ft, text))
		fyai_warning(ctx, "the typed line was not restored");
}

bool fyai_ui_busy(const struct fyai_ctx *ctx)
{
	return ctx && ctx->screen->ui && ctx->screen->ui->busy;
}

void fyai_ui_repaint(struct fyai_ctx *ctx)
{
	if (!ctx || !ctx->screen->ui)
		return;
	ctx->screen->ui->repaint_pending = true;
	fyai_ui_wake(ctx);
}

void fyai_ui_set_busy(struct fyai_ctx *ctx, bool busy)
{
	struct fyai_ui *ui;

	if (!fyai_ui_active(ctx)) return;
	ui = ctx->screen->ui;
	ui->busy = busy;
	/* The turn presented what it had: a block that waits goes. */
	if (!busy)
		ui_blocks_leave(ui);
	if (busy) {
		/* A turn starts: what it replaces is its own to show again. */
		ui->held.len = 0;
		ui->held_shown = false;
		ui->activity_phase = -1;
		ui->busy_since_ms = fyai_event_now_ms();
		(void)ui_activity_refresh(ui);
	}
	ui_rearm(ui);
}

/* Process Escape or SIGINT. */
/*
 * @quit: an idle session with an empty input ends. ^C does that; Escape does
 * not, because it is too easy to press by mistake, and at an idle empty
 * input it does nothing.
 */
static bool ui_interrupt(struct fyai_ctx *ctx, bool quit)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	const char *input;

	if (!ui)
		return false;
	if (fyai_browser_cancel_input(ctx))
		return true;
	if (ui->target_fn && !ui->questions) {
		ui->target_fn(ui->target_data, NULL);
		return true;
	}
	/* A tile that holds the keys holds this ^C too: give it to the
	 * program the user was typing into instead of stopping the turn. */
	if (fyai_workpane_keys_deliver(ctx->screen->workpane, "\x03", 1))
		return true;
	if (ui->inline_focus && ui->inline_keys_fn) {
		ui->inline_keys_fn(ui->inline_keys_data, "\x03", 1);
		return true;
	}
	/* A question of the input area is left without an answer, and the
	 * turn that asked it goes on. */
	if (ui->questions) {
		ui_question_finish(ui, false);
		return true;
	}
	input = fytim_input(ui->ft);
	if (!ui->busy && !ui->head && !ui->editor_request) {
		if (input && *input)
			(void)fytim_set_input(ui->ft, NULL);
		else if (quit) {
			ui->quit = true;
			ui->ready = true;
		} else
			return false;
	}
	fyai_loop_set_interrupted(ctx->loop, true);
	fyai_waiters_kick(ctx);
	if (ui->busy)
		ui_recall_pending(ui);
	return false;
}

bool fyai_ui_interrupt(struct fyai_ctx *ctx)
{
	fyai_ui_marker(ctx, "interrupt");
	return ui_interrupt(ctx, true);
}

void fyai_ui_signal(struct fyai_ctx *ctx, int signo)
{
	if (!fyai_ui_active(ctx)) return;
	if (signo != SIGINT) {
		/* The terminal is ending: its record is what brings this back. */
		fyai_resume_report_lost(fyai_ctx_app(ctx)->resume);
		ctx->screen->ui->quit = true;
		ctx->screen->ui->ready = true;
		fyai_editor_cancel(ctx->screen->ui->editor_request);
	}
}

void fyai_ui_panel_update(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	struct fyai_buf out = {0};
	struct fyai_chrome_panel_info info;
	int rc, messages;

	if (!ui || !ui->ft)
		return;
	free(ui->panel);
	ui->panel = NULL;
	ui->panel_cols = 0;
	ui->panel_nacts = 0;
	messages = ui_log_count(ui, ui->log_min);
	rc = fyai_chrome_panel(ctx, &out, messages, ui_log_worst(ui), &info);
	if (rc < 0) {
		fyai_warning(ctx, "cannot write the panel of the input header");
		return;
	}
	if (rc > 0) {
		ui->panel = out.data;
		ui->panel_cols = info.cols;
		if (info.button_cols > 0) {
			ui->panel_acts[ui->panel_nacts].id =
				FYAI_CHROME_PANEL_PANE;
			ui->panel_acts[ui->panel_nacts].col = 0;
			ui->panel_acts[ui->panel_nacts++].width =
				info.button_cols;
		}
		if (info.messages_cols > 0) {
			ui->panel_acts[ui->panel_nacts].id =
				FYAI_CHROME_PANEL_MESSAGES;
			ui->panel_acts[ui->panel_nacts].col = info.messages_col;
			ui->panel_acts[ui->panel_nacts++].width =
				info.messages_cols;
		}
	}
	ui->frame_pending = true;
}

/*
 * Present the header and the status from the session store of the UI model,
 * at the layout of the last frame.
 */
int fyai_ui_header_room(struct fyai_ctx *ctx)
{
	int room;

	if (!fyai_ui_active(ctx) || ctx->screen->ui->header_cols <= 0)
		return 0;
	room = ctx->screen->ui->header_cols - (int)strlen(UI_SCROLLED_WORD);
	return room > 0 ? room : 0;
}

void fyai_ui_header_refresh(struct fyai_ctx *ctx)
{
	char *top = NULL, *bottom = NULL, *top_md, *bottom_md;

	/* The header and the status are Markdown: without it there are none,
	 * in a local session and in the client of a remote one. */
	if (!fyai_ui_active(ctx) || !ctx->cfg->markdown)
		return;
	if (fyai_session_header_format(ctx,
			fy_get(fyai_uimodel_get(ctx, FYAI_UI_SESSION),
			       "header", fy_invalid),
			fyai_ui_page_layout(ctx), &top, &bottom)) {
		free(top);
		free(bottom);
		return;
	}
	top_md = fyai_prompt_row_markdown(ctx->cfg, top);
	bottom_md = fyai_prompt_row_markdown(ctx->cfg, bottom);
	fyai_ui_update_banner(ctx, top_md ? top_md : top, top, bottom,
			      bottom_md ? bottom_md : bottom);
	free(top_md);
	free(bottom_md);
	free(top);
	free(bottom);
}

void fyai_ui_update_banner(struct fyai_ctx *ctx, const char *top,
			   const char *top_source, const char *bottom,
			   const char *bottom_row)
{
	struct fyai_ui *ui;
	char *copy, *row, *header, *source;

	if (!fyai_ui_active(ctx)) return;
	ui = ctx->screen->ui;
	copy = strdup(bottom ? bottom : "");
	row = strdup(bottom_row ? bottom_row : "");
	header = strdup(top ? top : "");
	source = strdup(top_source ? top_source : "");
	if (!copy || !row || !header || !source) {
		free(copy);
		free(row);
		free(header);
		free(source);
		fyai_error(ctx, "cannot copy the input pane banner");
		return;
	}
	free(ui->status_bottom);
	ui->status_bottom = copy;
	free(ui->status_bottom_row);
	ui->status_bottom_row = row;
	free(ui->status_top);
	ui->status_top = header;
	free(ui->status_top_source);
	ui->status_top_source = source;
}

/* Select the tile width for a band render and return the previous width. */
static int ui_band_width_begin(struct fyai_ctx *ctx,
			       const struct fytim_workband *band)
{
	int saved = ctx->cfg->render_width;
	int cols = fyai_ui_work_tile_cols(ctx, band);

	/* Zero denotes full width or an unpainted band. */
	if (cols > 0)
		ctx->cfg->render_width = cols;
	return saved;
}

static void ui_band_width_end(struct fyai_ctx *ctx, int saved)
{
	ctx->cfg->render_width = saved;
}

bool fyai_ui_tools_inline(const struct fyai_ctx *ctx)
{
	const struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	/* The page draws a block in its transcript view. */
	return ui && ui->view != NULL &&
	       ctx->cfg && ctx->cfg->tool_display &&
	       !strcmp(ctx->cfg->tool_display, "inline");
}

/* The start of the last @rows rows of @body, which @len bytes hold. */
static size_t ui_last_rows(const char *body, size_t len, int rows)
{
	size_t end = len;

	if (rows < 1)
		return 0;
	if (end && body[end - 1] == '\n')
		end--;
	while (end > 0) {
		if (body[end - 1] == '\n' && --rows == 0)
			return end;
		end--;
	}
	return 0;
}

/*
 * Present the rows of a band that the transcript holds at the position of its
 * call: @head, then @body. A live block shows the last @max_rows rows of the
 * body under the separation the flow would draw for it. A commit drops the
 * block and presents the whole band as a tile commit does. @fenced says that
 * the separation was drawn when the band opened.
 */
static struct ui_live *ui_live_find(struct fyai_ui *ui, uintptr_t key)
{
	struct ui_live *l;

	for (l = ui ? ui->live : NULL; l; l = l->next)
		if (l->key == key)
			return l;
	return NULL;
}

static int ui_live_note(struct fyai_ui *ui, uintptr_t key, const char *title,
			enum fyai_ui_mark mark, bool agent)
{
	struct ui_live *l;
	char *copy;

	if (!ui || !key)
		return 0;
	l = ui_live_find(ui, key);
	if (!l) {
		l = calloc(1, sizeof(*l));
		if (!l)
			return -1;
		l->key = key;
		l->next = ui->live;
		ui->live = l;
	}
	copy = strndup(title ? title : "", title ? strcspn(title, "\n") : 0);
	if (!copy)
		return -1;
	free(l->title);
	l->title = copy;
	l->mark = mark;
	l->agent = agent;
	return 0;
}

static void ui_live_forget(struct fyai_ui *ui, uintptr_t key)
{
	struct ui_live **pp, *l;

	for (pp = ui ? &ui->live : NULL; pp && *pp; pp = &(*pp)->next) {
		if ((*pp)->key != key)
			continue;
		l = *pp;
		*pp = l->next;
		free(l->title);
		free(l->last);
		free(l);
		return;
	}
}

static int ui_live_text_rows(const char *text, size_t len)
{
	int rows = 0;
	size_t i;

	for (i = 0; i < len; i++)
		rows += text[i] == '\n';
	return rows + (len && text[len - 1] != '\n');
}

/* The last row of @text that holds more than blanks, without its escapes. */
static char *ui_plain_last_row(const char *text, size_t len)
{
	size_t end = len, start, i, n;
	char *out;
	bool blank;

	while (end) {
		for (start = end; start && text[start - 1] != '\n'; start--)
			;
		out = malloc(end - start + 1);
		if (!out)
			return NULL;
		for (i = start, n = 0, blank = true; i < end; i++) {
			if (text[i] == '\x1b') {
				/* CSI and OSC sequences draw nothing. */
				i++;
				if (i < end && text[i] == '[')
					while (i + 1 < end &&
					       !(text[i + 1] >= '@' &&
						 text[i + 1] <= '~'))
						i++;
				else if (i < end && text[i] == ']')
					while (i + 1 < end &&
					       text[i + 1] != '\x07' &&
					       text[i + 1] != '\x1b')
						i++;
				i++;
				continue;
			}
			if (text[i] != ' ' && text[i] != '\r')
				blank = false;
			out[n++] = text[i];
		}
		out[n] = '\0';
		if (!blank)
			return out;
		free(out);
		end = start ? start - 1 : 0;
	}
	return NULL;
}

/* The rows that the calls of the transcript may take: what the chrome of the
 * last frame left, else the work pane height of display/work_zoom_rows. */
static int ui_live_room(struct fyai_ui *ui)
{
	struct fyai_ctx *ctx = fyai_ui_ctx(ui);
	int rows = ui->render_rows > 0 ? ui->render_rows : 24;

	if (ui->live_room > 0)
		return ui->live_room;
	return fyai_workpane_ceiling(ctx->screen->workpane, rows);
}

/*
 * The live rows that the block @key may show under its head @head, at most
 * @max_rows of its output @body: all of them while every call that runs
 * fits in the work rows; else display/tile_live_rows; else -1, and the call
 * takes a line in a panel instead.
 */
static int ui_live_level(struct fyai_ui *ui, uintptr_t key, const char *head,
			 size_t hlen, const char *body, size_t blen,
			 int max_rows)
{
	struct fyai_cfg *cfg = fyai_ui_ctx(ui)->cfg;
	struct ui_live *l = ui_live_find(ui, key), *o;
	int room, live, full = 0, least = 0, shown;
	char *last;

	if (!l)
		return max_rows;
	l->head_rows = ui_live_text_rows(head, hlen);
	l->rows = ui_live_text_rows(body, blen);
	last = ui_plain_last_row(body, blen);
	if (last) {
		free(l->last);
		l->last = last;
	}
	live = cfg->tile_live_rows > 0 ? cfg->tile_live_rows : 1;
	for (o = ui->live; o; o = o->next) {
		shown = max_rows > 0 && o->rows > max_rows ? max_rows : o->rows;
		full += o->head_rows + shown;
		least += o->head_rows + (shown < live ? shown : live);
	}
	room = ui_live_room(ui);
	l->collapsed = full > room && least > room;
	if (l->collapsed)
		return -1;
	if (full > room && (max_rows <= 0 || max_rows > live))
		return live;
	return max_rows;
}

static int ui_inline_set(struct fyai_ui *ui, uintptr_t key, const char *head,
			 size_t hlen, const char *body, size_t blen,
			 int max_rows, bool commit, bool fenced)
{
	struct fyai_buf out = {0};
	struct fyai_flow_sep sep;
	struct fyai_flow *flow;
	size_t from;
	unsigned i;
	int rc = -1;

	flow = fyai_sink_flow(fyai_ui_ctx(ui)->out->sink);
	if (!commit) {
		/* The calls that run share the work rows: each one keeps
		 * fewer live rows, or leaves the transcript for a panel. */
		max_rows = ui_live_level(ui, key, head, hlen, body, blen,
					 max_rows);
		if (max_rows < 0) {
			fyai_transcript_view_block_drop(ui->view,
							key);
			ui->frame_pending = true;
			return 0;
		}
	} else {
		ui_live_forget(ui, key);
	}
	if (commit) {
		if (ui->inline_focus == key)
			(void)fyai_ui_inline_keys(fyai_ui_ctx(ui), 0, NULL, NULL);
		fyai_transcript_view_block_drop(ui->view, key);
		if (!fenced && ui_flow_fence(fyai_ui_ctx(ui), FYAI_FLOW_TOOL_HEAD))
			goto out;
	} else if (flow && !fenced) {
		sep = fyai_flow_before(flow, FYAI_FLOW_TOOL_HEAD);
		if (sep.markdown &&
		    (fyai_buf_append_data(&out, sep.markdown,
						  strlen(sep.markdown)) ||
		     fyai_buf_append_data(&out, "\n", 1)))
			goto out;
		for (i = 0; i < sep.rows; i++)
			if (fyai_buf_append_data(&out, "\n", 1))
				goto out;
	}
	if (hlen && fyai_buf_append_data(&out, head, hlen))
		goto out;
	if (blen) {
		from = commit ? 0 : ui_last_rows(body, blen, max_rows);
		if (hlen && head[hlen - 1] != '\n' &&
		    fyai_buf_append_data(&out, "\n", 1))
			goto out;
		if (fyai_buf_append_data(&out, body + from, blen - from))
			goto out;
	}
	if (out.len && out.data[out.len - 1] != '\n' &&
	    fyai_buf_append_data(&out, "\n", 1))
		goto out;
	if (commit) {
		rc = out.len ? ui_present(ui, out.data, out.len) : 0;
		if (!rc && flow)
			fyai_flow_observe(flow, out.data, out.len);
		goto out;
	}
	ui_block_stays(ui, key);
	rc = fyai_transcript_view_block_set(ui->view, key, out.data,
					    out.len);
	if (rc)
		goto out;
	ui_frame_throttled(ui);
	ui_rearm(ui);
out:
	free(out.data);
	return rc;
}

/*
 * Render a band: to the tile @band, or with @key to the transcript block of
 * that key. @commit, with @key, presents the band in the transcript.
 */
static int ui_band_update(struct fyai_ctx *ctx, struct fytim_workband *band,
			  uintptr_t key, bool commit, int max_rows,
			  const char *title,
			  const char *body, size_t len,
			  const char *first_margin)
{
	struct fyai_ui *ui;
	struct fyai_buf out = { 0 };
	size_t title_len;
	char *margin = NULL;
	int saved_width, rc = -1;

	if (!fyai_ui_active(ctx) || (!band && !key))
		return 0;
	ui = ctx->screen->ui;
	saved_width = ui_band_width_begin(ctx, band);
	title = title ? title : "tool";
	title_len = strlen(title);
	margin = first_margin ? strdup(first_margin) :
		ui_indicator(ui, FYMD_INDICATOR_PENDING, 0, NULL);
	if (!margin)
		goto out;
	if (markdown_render_margins(ctx->cfg, title,
				    title_len ? title_len : 4, &out,
				    margin, markdown_gutter_blank(ctx->cfg)))
		goto out;
	if (key) {
		fyai_buf_trim(&out);
		if (max_rows < 1)
			max_rows = ctx->cfg->tool_preview_lines > 0 ?
				   ctx->cfg->tool_preview_lines : 1;
		rc = ui_inline_set(ui, key, out.data, out.len, body, len,
				   max_rows, commit, false);
		goto out;
	}
	if (len) {
		if (out.len && out.data[out.len - 1] != '\n') {
			if (fyai_buf_reserve(&out, out.len + 2))
				goto out;
			out.data[out.len++] = '\n';
			out.data[out.len] = '\0';
		}
		if (fyai_buf_reserve(&out, out.len + len + 1))
			goto out;
		memcpy(out.data + out.len, body, len);
		out.len += len;
		out.data[out.len] = '\0';
	}
	fyai_buf_trim(&out);
	if (fytim_workband_set(band, out.data, out.len) != FYTIM_OK)
		goto out;
	/* Defer the frame. A render callback must not read terminal input. */
	ui_frame_throttled(ui);
	ui_rearm(ui);
	rc = 0;
out:
	ui_band_width_end(ctx, saved_width);
	free(margin);
	free(out.data);
	return rc;
}

void fyai_ui_workband_update(struct fyai_ctx *ctx,
			     struct fytim_workband *band,
			     const char *title, const char *body, size_t len,
			     const char *first_margin)
{
	(void)ui_band_update(ctx, band, 0, false, 0, title, body, len,
			     first_margin);
}

/* Render a shell band: to the tile @band, or with @key to the transcript
 * block of that key. */
static int ui_shell_band_update(struct fyai_ctx *ctx,
				struct fytim_workband *band, uintptr_t key,
				bool commit, int max_rows, const char *title,
				const char *command, const char *body,
				size_t len, const char *first_margin)
{
	struct fyai_ui *ui;
	struct fyai_buf top = {0};
	struct fyai_buf head = {0};
	struct fyai_buf out = {0};
	char *margin = NULL;
	size_t start;
	size_t end;
	int saved_width, rc = -1;

	if (!fyai_ui_active(ctx) || (!band && !key))
		return 0;
	ui = ctx->screen->ui;
	saved_width = ui_band_width_begin(ctx, band);
	title = title ? title : "shell";
	margin = first_margin ? strdup(first_margin) :
		ui_indicator(ui, FYMD_INDICATOR_PENDING, 0, NULL);
	if (!margin)
		goto out;
	if (markdown_render_margins(ctx->cfg, title, strlen(title), &top,
				    margin, markdown_gutter_blank(ctx->cfg)))
		goto out;
	start = 0;
	while (start < top.len && (top.data[start] == '\n' ||
				   top.data[start] == '\r'))
		start++;
	end = top.len;
	while (end > start && (top.data[end - 1] == '\n' ||
				 top.data[end - 1] == '\r'))
		end--;
	if (fyai_buf_reserve(&head, end - start + 2))
		goto out;
	memcpy(head.data, top.data + start, end - start);
	head.len = end - start;
	head.data[head.len++] = '\n';
	head.data[head.len] = '\0';
	if (fyai_ui_append_shell_command(ctx->cfg, &head, command))
		goto out;
	fyai_buf_trim(&head);
	/* Remove the renderer's leading row below separate chrome. */
	while (len && (*body == '\n' || *body == '\r')) {
		body++;
		len--;
	}
	if (key) {
		if (max_rows < 1)
			max_rows = ctx->cfg->tool_preview_lines > 0 ?
				   ctx->cfg->tool_preview_lines : 1;
		rc = ui_inline_set(ui, key, head.data, head.len, body, len,
				   max_rows, commit, false);
		goto out;
	}
	/* Keep the call title and command in persistent chrome. */
	if (fytim_workband_set_top(band, head.len ? head.data : NULL) !=
	    FYTIM_OK)
		goto out;
	if (fytim_workband_set_max_rows(band,
			ctx->cfg->tool_preview_lines > 0 ?
			ctx->cfg->tool_preview_lines : 1) != FYTIM_OK)
		goto out;
	if (fytim_workband_set(band, body, len) != FYTIM_OK)
		goto out;
	/* Commit chrome and output together. */
	if (fyai_buf_reserve(&out, head.len + len + 2))
		goto out;
	memcpy(out.data, head.data, head.len);
	out.len = head.len;
	if (len) {
		out.data[out.len++] = '\n';
		memcpy(out.data + out.len, body, len);
		out.len += len;
	}
	out.data[out.len] = '\0';
	fyai_buf_trim(&out);
	if (ctx)
		fyai_flow_observe(fyai_sink_flow(ctx->out->sink), out.data, out.len);
	if (fytim_workband_set_commit(band, out.data, out.len) != FYTIM_OK)
		goto out;
	ui_frame_throttled(ui);
	ui_rearm(ui);
	rc = 0;
out:
	ui_band_width_end(ctx, saved_width);
	free(margin);
	free(top.data);
	free(head.data);
	free(out.data);
	return rc;
}

void fyai_ui_shell_workband_update(struct fyai_ctx *ctx,
				   struct fytim_workband *band,
				   const char *title, const char *command,
				   const char *body, size_t len,
				   const char *first_margin)
{
	(void)ui_shell_band_update(ctx, band, 0, false, 0, title, command,
				   body, len, first_margin);
}

int fyai_ui_inline_update(struct fyai_ctx *ctx, uintptr_t key, bool commit,
			  const char *title, const char *command,
			  const char *body, size_t len,
			  const char *first_margin)
{
	if (!fyai_ui_tools_inline(ctx) || !key)
		return -1;
	if (ui_live_note(ctx->screen->ui, key, title, FYAI_UI_MARK_RUNNING,
			 false))
		return -1;
	if (command)
		return ui_shell_band_update(ctx, NULL, key, commit, 0, title,
					    command, body, len, first_margin);
	return ui_band_update(ctx, NULL, key, commit, 0, title, body, len,
			      first_margin);
}

int fyai_ui_inline_terminal(struct fyai_ctx *ctx, uintptr_t key,
			    const char *title, const char *command,
			    const char *screen, size_t len, int rows,
			    size_t frame, bool done, bool ok, bool agent)
{
	char *margin;
	int rc;

	if (!fyai_ui_tools_inline(ctx) || !key)
		return -1;
	rc = ui_live_note(ctx->screen->ui, key, title,
			  !done ? FYAI_UI_MARK_RUNNING :
			  ok ? FYAI_UI_MARK_OK : FYAI_UI_MARK_FAILED, agent);
	fyai_error_check(ctx, !rc, err_out,
			 "cannot keep the state of a call in the transcript");
	margin = fyai_ui_indicator(ctx, !done ? FYAI_UI_MARK_RUNNING :
				   ok ? FYAI_UI_MARK_OK : FYAI_UI_MARK_FAILED,
				   done ? 0 : frame, NULL);
	fyai_error_check(ctx, margin, err_out,
			 "cannot draw the mark of a terminal session");
	rc = command ?
	     ui_shell_band_update(ctx, NULL, key, done, rows, title, command,
				  screen, len, margin) :
	     ui_band_update(ctx, NULL, key, done, rows, title, screen, len,
			    margin);
	free(margin);
	return rc;
err_out:
	return -1;
}

/* Give the canvas of the page the keys while a block holds them; a new
 * canvas takes them again. */
static void ui_inline_keys_hold(struct fyai_ui *ui)
{
	struct fytim_surface *canvas = fyai_page_canvas(ui->page);

	if (ui->inline_focus && ui->inline_keys_fn && canvas &&
	    !fytim_surface_has_keys(canvas) &&
	    fytim_surface_set_keys(canvas, true) != FYTIM_OK)
		fyai_warning(fyai_ui_ctx(ui), "a call in the transcript cannot take the keys");
}

int fyai_ui_inline_keys(struct fyai_ctx *ctx, uintptr_t key,
			fyai_ui_keys_fn cb, void *user)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	struct fytim_surface *canvas;

	if (!ui)
		return -1;
	canvas = fyai_page_canvas(ui->page);
	if (!key) {
		if (!ui->inline_focus)
			return 0;
		ui->inline_focus = 0;
		ui->inline_keys_fn = NULL;
		ui->inline_keys_data = NULL;
		if (canvas)
			(void)fytim_surface_set_keys(canvas, false);
		fyai_ui_set_hint(ctx, NULL);
		ui->frame_pending = true;
		return 0;
	}
	if (!fyai_ui_tools_inline(ctx) || !canvas ||
	    !fyai_transcript_view_has_block(ui->view, key))
		return -1;
	/* A tile that held the keys gives them up. */
	fyai_workpane_clear_focus(ctx->screen->workpane);
	ui->inline_focus = key;
	ui->inline_keys_fn = cb;
	ui->inline_keys_data = user;
	/* Without @cb the keys stay at the prompt, which addresses the block. */
	if (cb) {
		ui_inline_keys_hold(ui);
		fyai_ui_set_hint(ctx, "Ctrl-] returns to the prompt \xc2\xb7 "
				 "Ctrl-Tab/Ctrl-T moves focus");
	} else if (canvas) {
		(void)fytim_surface_set_keys(canvas, false);
	}
	fyai_transcript_view_show_block(ui->view, key, ui->view_rows);
	ui->frame_pending = true;
	return 0;
}

int fyai_ui_inline_index(struct fyai_ctx *ctx, uintptr_t key)
{
	return ctx && ctx->screen->ui ?
	       fyai_transcript_view_block_index(ctx->screen->ui->view,
						key) : -1;
}

bool fyai_ui_inline_pos(struct fyai_ctx *ctx, uintptr_t key, int *rowp,
			int *colp)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	int row, col, height, top;

	if (!ui || !ui->page)
		return false;
	if (!fyai_page_region(ui->page, "transcript", &row, &col,
			      &height) ||
	    !fyai_transcript_view_block_top(ui->view, key, height, &top))
		return false;
	*rowp = row + top;
	*colp = col;
	return true;
}

bool fyai_ui_tile_pos(struct fyai_ctx *ctx, struct fytim_surface *sf,
		      int *rowp, int *colp)
{
	static const char *const kinds[] = { "head", "tile", "screen", "text" };
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	char id[32];
	unsigned int slot;
	size_t k;
	int row, col;
	bool found = false;

	if (!ui || !ui->page ||
	    !fyai_workpane_surface_slot(ctx->screen->workpane, sf, &slot))
		return false;
	/* The tile starts at the first row of any of its slots. */
	for (k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++) {
		snprintf(id, sizeof(id), "%s:%u", kinds[k], slot);
		if (!fyai_page_region(ui->page, id, &row, &col, NULL))
			continue;
		if (!found || row < *rowp || (row == *rowp && col < *colp)) {
			*rowp = row;
			*colp = col;
		}
		found = true;
	}
	return found;
}

uintptr_t fyai_ui_inline_focused(const struct fyai_ctx *ctx)
{
	return ctx && ctx->screen->ui ? ctx->screen->ui->inline_focus : 0;
}

const char *fyai_ui_inline_margin(struct fyai_ctx *ctx, const char *margin,
				  char *buf, size_t size)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	char edge[128];
	int n;

	/* Replace only a leading column of a blank margin. */
	if (!ui || !margin || !*margin || margin[0] != ' ' ||
	    !ui_edge(ui, edge, sizeof(edge)))
		return margin;
	n = snprintf(buf, size, "%s%s", edge, margin + 1);
	return n > 0 && (size_t)n < size ? buf : margin;
}

void fyai_ui_inline_discard(struct fyai_ctx *ctx, uintptr_t key)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (!ui)
		return;
	if (ui->inline_focus == key)
		(void)fyai_ui_inline_keys(ctx, 0, NULL, NULL);
	ui_live_forget(ui, key);
	ui_block_stays(ui, key);
	fyai_ui_trace(ctx, "block ends");
	fyai_transcript_view_block_drop(ui->view, key);
	ui->frame_pending = true;
}

void fyai_ui_inline_drop(struct fyai_ctx *ctx, uintptr_t key)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	uintptr_t *leaving;

	if (!ui)
		return;
	if (ui->inline_focus == key)
		(void)fyai_ui_inline_keys(ctx, 0, NULL, NULL);
	ui_live_forget(ui, key);
	/*
	 * The rows of a call that ended are presented after its block goes:
	 * the block keeps its place until they come, or the turn ends.
	 */
	if (ui->busy && fyai_transcript_view_has_block(ui->view, key)) {
		ui_block_stays(ui, key);
		leaving = realloc(ui->leaving,
				  (ui->nleaving + 1) * sizeof(*leaving));
		if (leaving) {
			ui->leaving = leaving;
			ui->leaving[ui->nleaving++] = key;
			fyai_ui_trace(ctx, "block ends, waits for its rows");
			return;
		}
	}
	fyai_ui_trace(ctx, "block ends");
	fyai_transcript_view_block_drop(ui->view, key);
	ui->frame_pending = true;
}

void fyai_ui_tool_begin(struct fyai_ctx *ctx, const char *title)
{
	struct fyai_ui *ui;
	if (!fyai_ui_active(ctx)) return;
	/* Drain the previous result before the next invocation. */
	fyai_ui_drain_output(ctx);
	/*
	 * Draw the separation when the band opens. A band fenced at commit
	 * has no blank row above it while it runs.
	 */
	(void)ui_flow_fence(ctx, FYAI_FLOW_TOOL_HEAD);
	ui = ctx->screen->ui;
	ui_band_close(ui, &ui->tool_band);
	if (ui->tool_mode == UI_TOOL_INLINE)
		fyai_transcript_view_block_drop(ui->view,
						(uintptr_t)&ui->tool_band);
	ui->tool_mode = UI_TOOL_IDLE;
	ui_tool_text_free(ui);
	ui->tool_title = strdup(title ? title : "tool");
	/* A call drawn in the transcript stands where it was called. */
	if (fyai_ui_tools_inline(ctx)) {
		ui->tool_mode = UI_TOOL_INLINE;
		ui->activity_phase = -1;
		(void)ui_activity_refresh(ui);
		return;
	}
	ui->tool_band = ui_band_open(ui, FYAI_WORKPANE_TILE_TEXT,
				     ctx->cfg->tool_preview_lines + 2);
	if (!ui->tool_band) {
		ui_tool_text_free(ui);
		return;
	}
	ui->tool_mode = UI_TOOL_BAND;
	ui->activity_phase = -1;
	(void)ui_activity_refresh(ui);
}

void fyai_ui_tool_update(struct fyai_ctx *ctx, const char *body, size_t len)
{
	struct fyai_ui *ui;
	char *margin;
	if (!fyai_ui_active(ctx) || ctx->screen->ui->tool_mode == UI_TOOL_IDLE)
		return;
	ui = ctx->screen->ui;
	free(ui->tool_body);
	ui->tool_body = len ? malloc(len) : NULL;
	ui->tool_body_len = ui->tool_body ? len : 0;
	if (ui->tool_body)
		memcpy(ui->tool_body, body, len);
	margin = ui_indicator(ui, FYMD_INDICATOR_PENDING,
			      (size_t)ui->activity_phase, NULL);
	if (margin) {
		(void)ui_tool_render(ui, margin, false);
		free(margin);
	}
}

void fyai_ui_tool_end(struct fyai_ctx *ctx, bool ok, const char *cause,
		      const struct fyai_tool_meter *meter)
{
	struct fyai_ui *ui;
	char *margin;
	if (!fyai_ui_active(ctx) || ctx->screen->ui->tool_mode == UI_TOOL_IDLE)
		return;
	ui = ctx->screen->ui;
	free(ui->tool_error);
	ui->tool_error = (!ok && cause && *cause) ? strdup(cause) : NULL;
	memset(&ui->tool_meter, 0, sizeof(ui->tool_meter));
	if (meter)
		ui->tool_meter = *meter;
	margin = ui_indicator(ui, ok ? FYMD_INDICATOR_SUCCESS :
			      FYMD_INDICATOR_FAILURE, 0, NULL);
	if (margin) {
		(void)ui_tool_render(ui, margin, true);
		free(margin);
	}
	/* The committed transcript owns the band after its tile retires. */
	if (ui->tool_band) {
		fyai_workpane_unregister_band(fyai_ui_ctx(ui)->screen->workpane, ui->tool_band);
		ui_band_commit(ui, ui->tool_band);
		ui->tool_band = NULL;
		fyai_workpane_release(fyai_ui_ctx(ui)->screen->workpane);
	}
	ui->tool_mode = UI_TOOL_IDLE;
	/* The flow keeps the tool unit. The next prose commit fences it. */
	ui_tool_text_free(ui);
}

bool fyai_ui_truecolor(const struct fyai_ctx *ctx)
{
	if (!fyai_ui_active(ctx) || !ctx->screen->ui->ft)
		return true;
	return fytim_truecolor(ctx->screen->ui->ft);
}

/* ---- surfaces ----------------------------------------------------------- */

/* Convert one view cell to the display library's cell format. */
static void surface_cell(const struct fyai_term_cell *src,
			 struct fytim_cell *dst)
{
	int i;

	memset(dst, 0, sizeof(*dst));
	for (i = 0; i < FYAI_TERM_CELL_CHARS && i < FYTIM_CELL_CHARS; i++)
		dst->chars[i] = src->chars[i];
	dst->fg = fyai_term_color_value(&src->fg);
	dst->bg = fyai_term_color_value(&src->bg);
	if (src->bold)
		dst->attrs |= FYTIM_ATTR_BOLD;
	if (src->italic)
		dst->attrs |= FYTIM_ATTR_ITALIC;
	if (src->underline)
		dst->attrs |= FYTIM_ATTR_UNDERLINE;
	if (src->reverse)
		dst->attrs |= FYTIM_ATTR_REVERSE;
	if (src->strike)
		dst->attrs |= FYTIM_ATTR_STRIKE;
	dst->width = (unsigned char)(src->width > 1 ? 2 : 1);
}

/*
 * Open a band as a tile of the work pane. Every band this program draws is a
 * tile: a report and a screen belong to one region, and the manager decides
 * where each goes.
 */
static struct fytim_workband *ui_band_open(struct fyai_ui *ui,
					   enum fyai_workpane_tile_kind kind,
					   int max_rows)
{
	struct fytim_workpane *pane;
	struct fytim_workband *band;

	pane = fyai_workpane_acquire(fyai_ui_ctx(ui)->screen->workpane);
	if (!pane)
		return NULL;
	band = fytim_workband_create_in(pane);
	if (!band) {
		fyai_workpane_release(fyai_ui_ctx(ui)->screen->workpane);
		return NULL;
	}
	(void)fytim_workband_set_max_rows(band, max_rows);
	(void)fyai_workpane_register_band(fyai_ui_ctx(ui)->screen->workpane, band, kind, NULL);
	return band;
}

/* Retire a band tile. */
static void ui_band_close(struct fyai_ui *ui, struct fytim_workband **bandp)
{
	if (!*bandp)
		return;
	fyai_workpane_unregister_band(fyai_ui_ctx(ui)->screen->workpane, *bandp);
	fytim_workband_destroy(*bandp);
	*bandp = NULL;
	fyai_workpane_release(fyai_ui_ctx(ui)->screen->workpane);
}

struct fytim_workband *fyai_ui_work_tile_create(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	struct fytim_workband *band;

	struct fytim_workpane *pane;

	if (!ui || !ui->ft)
		return NULL;
	pane = fyai_workpane_acquire(ctx->screen->workpane);
	if (!pane)
		return NULL;
	band = fytim_workband_create_in(pane);
	if (!band) {
		fyai_workpane_release(ctx->screen->workpane);
		return NULL;
	}
	(void)fytim_workband_set_max_rows(band,
					  ctx->cfg->tool_preview_lines + 2);
	(void)fyai_workpane_register_band(ctx->screen->workpane, band,
					  FYAI_WORKPANE_TILE_TEXT, NULL);
	return band;
}

/* Return the last granted tile width, or zero before layout. */
int fyai_ui_work_tile_cols(struct fyai_ctx *ctx,
			   const struct fytim_workband *band)
{
	int rows = 0, cols = 0;

	if (!band)
		return 0;
	/* A tile the page draws is granted what the page gave it. */
	if (ctx && ctx->screen->ui && ctx->screen->ui->page &&
	    fyai_workpane_band_page_grant(ctx->screen->workpane, band, &rows, &cols))
		return cols;
	if (fytim_workband_granted_cols(band, &cols) != FYTIM_OK)
		return 0;
	return cols;
}

/* Retire a tile band and optionally commit it. */
void fyai_ui_work_tile_destroy(struct fyai_ctx *ctx,
			       struct fytim_workband *band, bool commit)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (!band)
		return;
	if (commit) {
		/* An independent tile takes the separation of a shared band. */
		(void)ui_flow_fence(ctx, FYAI_FLOW_TOOL_HEAD);
		if (ui)
			ui_band_commit(ui, band);
		else
			(void)fytim_workband_commit(band);
	} else {
		fytim_workband_destroy(band);
	}
	if (ui) {
		fyai_workpane_unregister_band(ctx->screen->workpane, band);
		fyai_workpane_release(ctx->screen->workpane);
	}
}

struct fytim_surface *fyai_ui_surface_open(struct fyai_ctx *ctx, int rows,
					   int cols)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	struct fytim_surface *sf;

	struct fytim_workpane *pane;

	if (!ui || !ui->ft)
		return NULL;
	pane = fyai_workpane_acquire(ctx->screen->workpane);
	if (!pane)
		return NULL;
	sf = fytim_surface_open_in(pane, rows, cols);
	if (!sf) {
		fyai_workpane_release(ctx->screen->workpane);
		return NULL;
	}
	(void)fytim_surface_set_cursor(sf, 0, 0, false);
	(void)fytim_surface_set_bottom(sf, fyai_chrome_text(ctx->cfg->tile_frame));
	return sf;
}

void fyai_ui_surface_close(struct fyai_ctx *ctx, struct fytim_surface *sf)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (!sf)
		return;
	if (ui && fytim_surface_has_keys(sf)) {
		ui->keys_fn = NULL;
		ui->keys_data = NULL;
	}
	fyai_workpane_unregister(ctx->screen->workpane, sf);
	fytim_surface_close(sf);
	if (ui)
		fyai_workpane_release(ctx->screen->workpane);
}

/* Read the terminal size from the active display. */
/* Return the display terminal descriptor. */
int fyai_ui_tty_fd(const struct fyai_ctx *ctx)
{
	const struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	return ui ? ui->tty_fd : -1;
}

int fyai_ui_size(struct fyai_ctx *ctx, int *cols, int *rows)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (!ui || !ui->ft)
		return -1;
	return fytim_size(ui->ft, cols, rows) == FYTIM_OK ? 0 : -1;
}

/*
 * The candidates of a completion came after the popup asked for them. Ask
 * the popup again for the line that is typed, and draw it.
 */
void fyai_ui_completion_refresh(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx && ctx->screen ? ctx->screen->ui : NULL;
	enum fytim_result rc;

	if (!ui || !ui->ft)
		return;
	rc = fytim_completion_refresh(ui->ft);
	if (rc != FYTIM_OK) {
		fyai_warning(ctx, "cannot refresh the completion popup");
		return;
	}
	fyai_ui_wake(ctx);
}

/* Schedule a frame after a producer changes a surface. */
void fyai_ui_wake(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (!ui || !ui->ft)
		return;
	ui_frame_now(ui);
	ui_rearm(ui);
}

/* Take a frame that a producer requested without a wake into the timer. */
void fyai_ui_settle(struct fyai_ctx *ctx)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (ui && ui->ft && ui->frame_pending)
		ui_rearm(ui);
}

void fyai_ui_surface_commit(struct fyai_ctx *ctx, struct fytim_surface *sf)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (!sf)
		return;
	if (ui && fytim_surface_has_keys(sf)) {
		ui->keys_fn = NULL;
		ui->keys_data = NULL;
	}
	fyai_workpane_unregister(ctx->screen->workpane, sf);
	(void)fytim_surface_commit(sf);
	if (ui)
		fyai_workpane_release(ctx->screen->workpane);
}

/*
 * Retire the tile of a program that ended. A page holds the block of the call
 * in its transcript, and the last screen of the program is not written to the
 * terminal again, where it would stand twice; without a page it is.
 */
void fyai_ui_surface_retire(struct fyai_ctx *ctx, struct fytim_surface *sf)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (ui && ui->page)
		fyai_ui_surface_close(ctx, sf);
	else
		fyai_ui_surface_commit(ctx, sf);
}

int fyai_ui_surface_resize(struct fytim_surface *sf, int rows, int cols)
{
	if (!sf)
		return -1;
	return fytim_surface_resize(sf, rows, cols) == FYTIM_OK ? 0 : -1;
}

int fyai_ui_surface_set_collapsed(struct fytim_surface *sf, bool collapsed)
{
	if (!sf)
		return -1;
	return fytim_surface_set_collapsed(sf, collapsed) == FYTIM_OK ? 0 : -1;
}

int fyai_ui_surface_request_rows(struct fytim_surface *sf, int rows)
{
	if (!sf || rows < 0)
		return -1;
	return fytim_surface_request_rows(sf, rows) == FYTIM_OK ? 0 : -1;
}

int fyai_ui_surface_granted_rows(struct fyai_ctx *ctx,
				 const struct fytim_surface *sf)
{
	int rows = 0, cols = 0;

	if (!sf)
		return 0;
	/* A tile the page draws is granted what the page gave it. */
	if (ctx && ctx->screen->ui && ctx->screen->ui->page &&
	    fyai_workpane_tile_page_grant(ctx->screen->workpane, sf, &rows, &cols))
		return rows;
	if (fytim_surface_granted_rows(sf, &rows) != FYTIM_OK)
		return 0;
	return rows;
}


/* The scroll act @id of the tile of text in @slot. False if it is not one. */
static bool ui_band_scroll_act(struct fyai_ui *ui, unsigned int slot,
			       const char *id)
{
	static const struct {
		const char *id;
		int delta;
		bool pages;
	} acts[] = {
		{ "tile:scroll-up", 1, false },
		{ "tile:scroll-down", -1, false },
		{ "tile:page-up", 1, true },
		{ "tile:page-down", -1, true },
	};
	size_t i;

	for (i = 0; i < ARRAY_SIZE(acts); i++) {
		if (strcmp(id, acts[i].id))
			continue;
		if (fyai_workpane_band_scroll(fyai_ui_ctx(ui)->screen->workpane, slot,
					      acts[i].delta, acts[i].pages))
			ui->frame_pending = true;
		return true;
	}
	return false;
}

/* A click on an act of a tile page: the head gives the tile the keys, and
 * the controls zoom or close it. */
static void ui_act(struct fyai_ui *ui, const struct fytim_event *ev)
{
	struct fyai_workpane_manager *wm = fyai_ui_ctx(ui)->screen->workpane;
	struct fytim_surface *sf = ev->surface;
	char id[FYTIM_PAGE_ID_MAX + 1];
	unsigned long slot;
	char *end;
	size_t len;
	int page;

	if (!ev->text)
		return;
	len = ev->text_len < sizeof(id) - 1 ? ev->text_len : sizeof(id) - 1;
	memcpy(id, ev->text, len);
	id[len] = '\0';
	if (!strcmp(id, FYAI_CHROME_PANEL_PANE)) {
		fyai_workpane_set_hidden(wm, !fyai_workpane_hidden(wm));
		return;
	}
	if (!strcmp(id, FYAI_CHROME_PANEL_MESSAGES)) {
		ui_popup_toggle(ui);
		return;
	}
	/* Any other act of the page names an action of the document. */
	if (!sf && strncmp(id, "tile:", 5)) {
		ui_page_action(ui, id);
		return;
	}
	/* An act of a head on the page names its tile: "tile:N:act". */
	if (!sf && !strncmp(id, "tile:", 5)) {
		slot = strtoul(id + 5, &end, 10);
		if (end != id + 5 && *end == ':') {
			sf = fyai_workpane_slot_surface(wm, (unsigned int)slot);
			memmove(id + 5, end + 1, strlen(end + 1) + 1);
			/* A tile of text has no surface: its bar scrolls rows
			 * of the manager. */
			if (!sf && ui_band_scroll_act(ui, (unsigned int)slot, id))
				return;
		}
	}
	if (!sf)
		return;
	if (!strcmp(id, "tile:focus") || !strcmp(id, "tile:minimize") ||
	    !strcmp(id, "tile:maximize")) {
		ui_tile_act(ui, sf, id);
	} else if (!strcmp(id, "tile:zoom")) {
		(void)fyai_ui_surface_zoom(fyai_ui_ctx(ui),
				fyai_workpane_zoomed(wm) == sf ? NULL : sf);
	} else if (!strcmp(id, "tile:close")) {
		fyai_tools_surface_request(fyai_ui_ctx(ui), sf, 0);
	} else if (!strcmp(id, "tile:scroll-up") ||
		   !strcmp(id, "tile:scroll-down")) {
		fyai_tools_surface_request(fyai_ui_ctx(ui), sf,
					   strcmp(id, "tile:scroll-up") ? -1 : 1);
	} else if (!strcmp(id, "tile:page-up") ||
		   !strcmp(id, "tile:page-down")) {
		page = fyai_ui_surface_granted_rows(fyai_ui_ctx(ui), sf);
		if (page < 1)
			page = 1;
		fyai_tools_surface_request(fyai_ui_ctx(ui), sf,
					   strcmp(id, "tile:page-up") ? -page : page);
	}
}

int fyai_ui_surface_granted_cols(struct fyai_ctx *ctx,
				 const struct fytim_surface *sf)
{
	int rows = 0, cols = 0;

	if (!sf)
		return 0;
	if (ctx && ctx->screen->ui && ctx->screen->ui->page &&
	    fyai_workpane_tile_page_grant(ctx->screen->workpane, sf, &rows, &cols))
		return cols;
	if (fytim_surface_granted_cols(sf, &cols) != FYTIM_OK)
		return 0;
	return cols;
}

int fyai_ui_surface_clear(struct fytim_surface *sf)
{
	if (!sf)
		return -1;
	return fytim_surface_clear(sf) == FYTIM_OK ? 0 : -1;
}

void fyai_ui_tile_bind(struct fytim_surface *sf, struct fytim_workband *band,
		       unsigned int slot)
{
	char id[32];

	/* The page places each tile in a slot of its own. */
	snprintf(id, sizeof(id), "tile:%u", slot);
	if (sf)
		(void)fytim_surface_bind(sf, id);
	else if (band)
		(void)fytim_workband_bind(band, id);
}

int fyai_ui_tile_rows(const struct fytim_surface *sf,
		      const struct fytim_workband *band)
{
	return sf ? fytim_surface_rows(sf) : fytim_workband_rows(band);
}

void fyai_ui_surface_chrome(const struct fytim_surface *sf,
			    const char **marginp, int *colsp, uint32_t *bgp,
			    int *mixp)
{
	*marginp = NULL;
	*colsp = 0;
	*bgp = FYTIM_COLOR_DEFAULT;
	*mixp = 0;
	if (!sf)
		return;
	*marginp = fytim_surface_margin(sf, colsp);
	if (fytim_surface_bg(sf, bgp, mixp) != FYTIM_OK) {
		*bgp = FYTIM_COLOR_DEFAULT;
		*mixp = 0;
	}
}

void fyai_ui_surface_set_view(struct fytim_surface *sf, int present)
{
	/* The view of a tile page: what the page draws of the surface. */
	(void)fytim_surface_set_page_view(sf,
			(enum fytim_page_view)fyai_page_view_for(present));
}

int fyai_ui_surface_set_max_rows(struct fytim_surface *sf, int rows)
{
	if (!sf || rows < 0)
		return -1;
	return fytim_surface_set_max_rows(sf, rows) == FYTIM_OK ? 0 : -1;
}

int fyai_ui_surface_cursor_visible(struct fytim_surface *sf, bool visible)
{
	if (!sf)
		return -1;
	return fytim_surface_set_cursor(sf, 0, 0, visible) == FYTIM_OK ? 0 : -1;
}

int fyai_ui_surface_set_title(struct fytim_surface *sf, const char *top,
			      const char *bottom)
{
	if (!sf)
		return -1;
	if (fytim_surface_set_top(sf, top) != FYTIM_OK)
		return -1;
	return fytim_surface_set_bottom(sf, bottom) == FYTIM_OK ? 0 : -1;
}

/*
 * The ground of a focused tile, as 0xRRGGBB or the word `reverse` for the
 * one the terminal draws text in. Returns false for an empty or malformed
 * value, which leaves the focus mark as it was.
 */
bool fyai_ui_ground_parse(const char *text, uint32_t *out)
{
	if (text && !strcmp(text, "reverse")) {
		*out = FYTIM_COLOR_REVERSED;
		return true;
	}
	return fyai_ui_color_parse(text, out);
}

bool fyai_ui_color_parse(const char *text, uint32_t *out)
{
	unsigned long v;
	char *end;

	if (!text || !*text)
		return false;
	if (*text == '#')
		text++;
	if (strlen(text) != 6)
		return false;
	v = strtoul(text, &end, 16);
	if (*end)
		return false;
	*out = (uint32_t)v & 0xFFFFFFu;
	return true;
}

/*
 * Write the one-column keyboard-focus marker to @buf. Use the pane.edge role,
 * or the theme's strong style. Return NULL if it is unavailable or too wide.
 */
static const char *ui_edge(struct fyai_ui *ui, char *buf, size_t size)
{
	const char *glyph, *on, *off;
	int n;

	glyph = markdown_glyph(fyai_ui_ctx(ui)->cfg, "pane.edge", "\xe2\x96\x8c");
	if (!glyph || fymd_str_width(glyph, strlen(glyph)) != 1)
		return NULL;
	ui_theme_pair(ui, "pane.edge", FYMD_STYLE_STRONG, &on, &off);
	if (!on)
		return NULL;
	n = snprintf(buf, size, "%s%s%s", on, glyph, off ? off : "");
	return n > 0 && (size_t)n < size ? buf : NULL;
}

/*
 * Replace the first blank margin column with the keyboard-focus marker. Keep
 * the margin width unchanged. Return the original margin if it is unsuitable
 * or the result does not fit in @buf.
 */
static const char *ui_focus_margin(struct fyai_ui *ui, char *buf, size_t size)
{
	const char *margin = fyai_ui_ctx(ui)->cfg->session_margin;
	char edge[128];
	int cols, n;

	cols = margin ? fymd_str_width(margin, strlen(margin)) : 0;
	/* Replace only a leading column in an all-space margin. */
	if (cols < 1 || strspn(margin, " ") != strlen(margin) ||
	    !ui_edge(ui, edge, sizeof(edge)))
		return margin;
	n = snprintf(buf, size, "%s%s", edge, margin + 1);
	return n > 0 && (size_t)n < size ? buf : margin;
}

bool fyai_ui_focus_ground(const struct fyai_ctx *ctx, bool focused,
			  uint32_t *bgp)
{
	return ui_tile_ground(ctx, focused, bgp);
}

const char *fyai_ui_focus_margin(struct fyai_ctx *ctx, char *buf, size_t size)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	return ui ? ui_focus_margin(ui, buf, size) :
		    ctx->cfg->session_margin;
}

void fyai_ui_set_hint(struct fyai_ctx *ctx, const char *hint)
{
	if (ctx && ctx->screen->ui)
		ctx->screen->ui->status_hint = hint;
}

int fyai_ui_surface_publish(struct fytim_surface *sf,
			    struct fyai_terminal_view *view)
{
	struct fyai_term_cell src;
	struct fytim_cell *row;
	bool visible = false;
	int rows = 0, cols = 0;
	int first, last, r, c;
	int crow = 0, ccol = 0;
	int total = 0, top = 0;

	if (!sf || !view || !fyai_terminal_view_dirty(view))
		return 0;

	fyai_terminal_view_size(view, &rows, &cols);
	row = calloc((size_t)cols, sizeof(*row));
	if (!row)
		return -1;

	/* Only the rows the program changed are copied; the library then
	 * writes only the cells that differ from what the terminal shows. */
	if (!fyai_terminal_view_take_damage(view, &first, &last)) {
		first = 0;
		last = -1;
	}
	for (r = first; r <= last && r < rows; r++) {
		for (c = 0; c < cols; c++) {
			if (!fyai_terminal_view_cell(view, r, c, &src))
				memset(&src, 0, sizeof(src));
			surface_cell(&src, &row[c]);
		}
		(void)fytim_surface_put_row(sf, r, row, cols);
	}
	free(row);

	fyai_terminal_view_cursor(view, &crow, &ccol, &visible);
	(void)fytim_surface_set_cursor(sf, crow, ccol, visible);
	/* Publish the terminal's scroll extent for the tile scroll bar. */
	fyai_terminal_view_scroll_extent(view, &total, &top);
	(void)fytim_surface_set_scroll_extent(sf, total, top);
	return 1;
}

int fyai_ui_copy(struct fyai_ctx *ctx, const char *text, size_t len)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (!ui || !ui->ft || !text || !len)
		return -1;
	return fytim_copy(ui->ft, text, len) == FYTIM_OK ? 0 : -1;
}

/* Zoom @sf to the full pane; NULL restores the grid. */
int fyai_ui_surface_zoom(struct fyai_ctx *ctx, struct fytim_surface *sf)
{
	if (!ctx || !ctx->screen->workpane)
		return -1;
	if (sf)
		return fyai_workpane_set_zoom(ctx->screen->workpane, sf);
	fyai_workpane_clear_zoom(ctx->screen->workpane);
	return 0;
}

int fyai_ui_surface_keys(struct fyai_ctx *ctx, struct fytim_surface *sf,
			 bool take, fyai_ui_keys_fn cb, void *user)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (!ui || !sf)
		return -1;
	if (fytim_surface_set_keys(sf, take) != FYTIM_OK)
		return -1;
	ui->keys_fn = take ? cb : NULL;
	ui->keys_data = take ? user : NULL;
	return 0;
}

bool fyai_ui_keys_paste(struct fyai_ctx *ctx, bool *startp, bool *endp)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;
	enum fytim_paste_part part = ui ? ui->keys_paste : FYTIM_PASTE_NONE;

	if (startp)
		*startp = part == FYTIM_PASTE_WHOLE || part == FYTIM_PASTE_FIRST;
	if (endp)
		*endp = part == FYTIM_PASTE_WHOLE || part == FYTIM_PASTE_LAST;
	return part != FYTIM_PASTE_NONE;
}

int fyai_ui_keys_return(struct fyai_ctx *ctx, const char *data, size_t len)
{
	struct fyai_ui *ui = ctx ? ctx->screen->ui : NULL;

	if (!ui || !ui->ft || !data || !len)
		return -1;
	if (fytim_keys_return(ui->ft, data, len) != FYTIM_OK)
		return -1;
	/* Schedule a frame to read the returned bytes. */
	fyai_ui_wake(ctx);
	return 0;
}
