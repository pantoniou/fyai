/* SPDX-License-Identifier: MIT */
#define FYAI_MODULE FYAIEM_UNKNOWN

#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include "fyai_browser.h"
#include "fyai_branch.h"
#include "fyai_agents.h"
#include "fyai_config.h"
#include "fyai_display.h"
#include "fyai_event.h"
#include "fyai_foreign_import.h"
#include "fyai_merge.h"
#include "fyai_render.h"
#include "fyai_session.h"
#include "fyai_sink.h"
#include "fyai_markdown.h"
#include "fyai_terminal.h"
#include "fyai_storage.h"
#include "fyai_tools.h"
#include "fyai_turn.h"
#include "fyai_ui.h"
#include "fyai_uimodel.h"
#include "fyai_query.h"
#include "fyai_workpane.h"
#include "fyai_remote.h"

struct browser_row {
	char *name;
	char *cwd;		/* the directory the session started in */
	char *path;		/* source transcript for an unimported session */
	char *title;
	/* What the page draws of a branch: the owner of the arena gives it, so
	 * that this process reads no entry. */
	char *model;
	char *description;
	char *import_title;	/* imported session title */
	char *import_source, *import_id;	/* import provenance */
	char *state;		/* the state of a live agent, or "" */
	bool agent;		/* a sub-agent branch, stored or live */
	bool live;		/* hosted on server: attach, do not load */
	uint64_t updated;	/* the time of its last entry */
	long long turns;
	long long tokens;
	enum fyai_foreign_source source;
	bool branch;
	bool foreign;
	bool collapsed;
};

/*
 * What the prompt collects. The keys of the tree are read only while it is
 * none, and the filter and an action form are never open together.
 */
enum browser_input {
	BROWSER_INPUT_NONE,
	BROWSER_INPUT_FILTER,	/* the text that selects the rows */
	BROWSER_INPUT_ACTION,	/* the form of the action named by @action */
};

/*
 * The listing of the foreign sessions. OFF hides them. Each scan reads one
 * source: CLAUDE and CODEX name the source that the next scan reads, and
 * LOADED says that both were read. The phase moves forward from CLAUDE to
 * LOADED. Showing the sessions or a refresh starts it again at CLAUDE, and
 * hiding them sets OFF.
 */
enum browser_foreign {
	BROWSER_FOREIGN_OFF,
	BROWSER_FOREIGN_CLAUDE,
	BROWSER_FOREIGN_CODEX,
	BROWSER_FOREIGN_LOADED,
};

struct fyai_browser {
	struct fyai_ctx *ctx;
	struct fytim_surface *surface;
	struct browser_row *rows;
	size_t count, selected, top, offset;
	fy_generic root, branches;
	/* The branch tree comes from the owner of the arena by a query. */
	long long rev;		/* of the tree shown; valid when @rev_known */
	bool rev_known;
	char *head;		/* the branch that HEAD names */
	unsigned long long query;	/* the query in flight, or 0 */
	bool querying;		/* a page of the tree is being asked for */
	bool loaded;		/* the tree came at least once */
	unsigned long long command;	/* pending action ID, or 0 */
	char command_action;	/* its action */
	/* A render that the owner of the arena makes: the preview beside the
	 * list, and the card of an action. One of each is in flight. */
	struct browser_ask {
		unsigned long long id;	/* the query in flight, or 0 */
		char branch[FYAI_BRANCH_NAME_MAX + 1];
		char action;
		int cols, rows;
		uint64_t updated;
		long long rev;
	} preview_ask, details_ask;
	struct fy_generic_builder *tree_gb;	/* the pages that came */
	fy_generic tree;
	int64_t refreshed;
	unsigned long generation;
	bool dirty, closing;
	enum browser_input input_mode;
	unsigned int view, configured_view;
	/* The resume picker. At the start of an invocation the session to
	 * continue is the only thing being chosen, so Escape ends the
	 * invocation instead of returning to a prompt that has no session
	 * behind it (@quit_on_cancel). In a session, Escape returns to it. */
	bool resume, resume_all, picked, quit_on_cancel;
	bool navigated;
	enum browser_foreign foreign;
	/* A deferred scan is queued on the event loop. */
	bool foreign_scheduled;
	char filter[256], input[1024], target[FYAI_BRANCH_NAME_MAX + 1];
	char reference[1024];
	char action;	/* the letter of the form; set in the action mode only */
	char pending;	/* a command that the loop runs next */
	unsigned int field;
	char escape[16];
	size_t escape_len;
	char *details;
	char *message;
	/* The diagram of the last paint, the width it was drawn at, and the
	 * rows it drew, in the order it drew them. A move is answered against
	 * that drawing, so it must be the one on the screen. */
	char *diagram;
	int diagram_cols;
	/* The fit of the last paint: the largest row count the pane held and
	 * the smallest it did not, for the geometry they were measured in. */
	size_t fit_lo, fit_hi;
	int fit_rows, fit_cols, fit_avail;
	unsigned int fit_view;
	int pan;		/* the first row of the drawing on the pane */
	size_t *drawn, drawn_count;
	char *draft;
	char *preview;
	char preview_branch[FYAI_BRANCH_NAME_MAX + 1];
	unsigned long preview_generation;
	fy_generic preview_root;
	long long preview_rev;
	uint64_t preview_updated;
	int preview_rows, preview_cols;
	enum fyai_sink_split preview_split;
	unsigned int preview_mode, configured_preview;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *fyai_browser_ctx(const struct fyai_browser *o)
{
	return o->ctx;
}

/*
 * The name of @text for a heading of rendered rows: the bytes as they are,
 * with no Markdown escape, less the control bytes. The caller frees it.
 */
static char *browser_heading_text(const char *text)
{
	const unsigned char *p;
	char *out, *q;

	out = malloc(strlen(text ? text : "") + 1);
	if (!out)
		return NULL;
	q = out;
	for (p = (const unsigned char *)(text ? text : ""); *p; p++)
		if (*p >= 32 && *p != 127)
			*q++ = (char)*p;
	*q = '\0';
	return out;
}

/* Cycled by p; index into the branch_preview enum order. */
static const char *const browser_preview_names[] = { "off", "right", "bottom", "auto" };
static const char browser_resume_footer[] =
	"**Enter** resume · **/** filter · **f** toggle foreign sessions  \n"
	"**↑/↓** select · **←/→** fold · **p** preview · **i** inspect · **Esc** cancel\n";
static int browser_present(struct fyai_browser *b, const char *md,
			   const char *diagram, const char *selection,
			   int pan, size_t offset);
static void browser_paint(struct fyai_browser *b);

static unsigned int browser_preview_mode(const char *name)
{
	unsigned int i;

	for (i = 0; i < sizeof(browser_preview_names) / sizeof(*browser_preview_names); i++)
		if (name && !strcmp(name, browser_preview_names[i]))
			return i;
	return 3;
}

static void browser_message(struct fyai_browser *b, const char *message)
{
	free(b->message);
	b->message = strdup(message);
	if (!b->message)
		fyai_warning(fyai_browser_ctx(b), "cannot show \"%s\" in the browser", message);
	b->dirty = true;
}

static int browser_compare(const void *a, const void *b)
{
	const struct browser_row *ra = a, *rb = b;
	const unsigned char *pa = (const unsigned char *)ra->name;
	const unsigned char *pb = (const unsigned char *)rb->name;

	while (*pa && *pa == *pb) {
		pa++;
		pb++;
	}
	if (!*pa || !*pb)
		return (int)*pa - (int)*pb;
	if (*pa == '/' || *pb == '/')
		return *pa == '/' ? -1 : 1;
	return (int)*pa - (int)*pb;
}

/* The same for a render that has no browser: it names the context. */
#define capture_warn_check(_ctx, _cond, _label, _fmt, ...) \
	do { \
		if (!(_cond)) { \
			fyai_warning((_ctx), (_fmt) , ## __VA_ARGS__); \
			goto _label; \
		} \
	} while (0)

/*
 * The browser draws a page. A failure here costs rows on that page and not
 * the turn, so it is reported as a warning and the page is drawn without
 * them.
 */
#define browser_warn_check(_b, _cond, _label, _fmt, ...) \
	do { \
		if (!(_cond)) { \
			fyai_warning(fyai_browser_ctx(_b), (_fmt) , ## __VA_ARGS__); \
			goto _label; \
		} \
	} while (0)

static bool browser_session_title_usable(const char *title)
{
	static const char *const injected[] = {
		"<local-command-caveat>", "<command-name>",
		"<command-message>", "<local-command-stdout>",
	};
	size_t i;

	if (!title || !*title)
		return false;
	for (i = 0; i < sizeof(injected) / sizeof(*injected); i++)
		if (!strncmp(title, injected[i], strlen(injected[i])))
			return false;
	return true;
}

static long long browser_session_tokens(fy_generic head)
{
	fy_generic turn, meta;
	long long tokens = 0;

	fyai_turn_foreach(turn, head) {
		meta = fyai_turn_meta(turn);
		tokens += fy_get(fy_get(meta, "usage"), "total", 0LL);
	}
	return tokens;
}

static void browser_row_clear(struct browser_row *row)
{
	free(row->name);
	free(row->cwd);
	free(row->path);
	free(row->title);
	free(row->model);
	free(row->description);
	free(row->import_title);
	free(row->import_source);
	free(row->import_id);
	free(row->state);
}

static const char *browser_foreign_id(const struct browser_row *row)
{
	const char *id;

	id = strrchr(row->name, '/');
	return id ? id + 1 : row->name;
}

static char *browser_foreign_diagram_label(const struct browser_row *row)
{
	const char *title;
	char *label, *p;

	title = row->title && *row->title ? row->title : browser_foreign_id(row);
	if (asprintf(&label, "%s", title) < 0)
		return NULL;
	for (p = label; *p; p++)
		if (strchr("\"<>#%", *p))
			*p = '-';
	return label;
}

static char *browser_import_diagram_label(const char *title)
{
	char *label, *p;

	if (!title || !*title)
		return NULL;
	if (asprintf(&label, "%s", title) < 0)
		return NULL;
	for (p = label; *p; p++)
		if (strchr("\"<>#%", *p))
			*p = '-';
	return label;
}

static char *browser_native_diagram_label(const struct browser_row *row)
{
	char *label, *p;

	if (!row->title || !*row->title)
		return NULL;
	if (asprintf(&label, "%s", row->title) < 0)
		return NULL;
	for (p = label; *p; p++)
		if (strchr("\"<>#%", *p))
			*p = '-';
	return label;
}

static int browser_add(struct fyai_browser *b, const char *name, bool branch)
{
	struct browser_row *rows;
	size_t i;
	char *copy;

	for (i = 0; i < b->count; i++) {
		if (strcmp(b->rows[i].name, name))
			continue;
		b->rows[i].branch |= branch;
		return 0;
	}
	copy = strdup(name);
	browser_warn_check(b, copy, err_out, "cannot name branch row %s", name);
	rows = realloc(b->rows, (b->count + 1) * sizeof(*rows));
	if (!rows) {
		fyai_warning(fyai_browser_ctx(b), "cannot grow the branch row table");
		free(copy);
		return -1;
	}
	b->rows = rows;
	rows[b->count++] = (struct browser_row){ .name = copy, .branch = branch };
	return 0;

err_out:
	return -1;
}

static int browser_add_path(struct fyai_browser *b, const char *name,
			    bool branch, size_t *rowp)
{
	char *copy, *p;
	size_t i;
	int rc;

	copy = strdup(name);
	if (!copy)
		return -1;
	rc = browser_add(b, copy, branch);
	for (p = copy; !rc && (p = strchr(p, '/')); p++) {
		*p = '\0';
		rc = browser_add(b, copy, false);
		*p = '/';
	}
	free(copy);
	if (rc)
		return -1;
	if (rowp)
		for (i = 0; i < b->count; i++)
			if (!strcmp(b->rows[i].name, name)) {
				*rowp = i;
				break;
			}
	return 0;
}

/*
 * Add each resumable session and its branch-name ancestors. The source order
 * identifies the initial session before the shared tree order is applied.
 */
/* What the page draws of a stored branch, from its entry. */
static void browser_row_entry(struct browser_row *row,
			      const struct fyai_branch *branch)
{
	fy_generic title = fy_get(branch->import, "title", fy_invalid);

	free(row->model);
	free(row->description);
	free(row->import_title);
	row->model = strdup(fy_get(branch->config, "model", ""));
	row->description = strdup(fy_castp((fy_generic *)&branch->description, ""));
	row->import_title = fy_is_string(title) ?
		strdup(fy_castp(&title, "")) : NULL;
	row->agent = fy_is_valid(branch->agent);
}

static void browser_refresh_sessions(struct fyai_browser *b, char **newest)
{
	struct fy_generic_builder_cfg gbcfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fy_generic_builder *gb;
	struct fyai_branch branch;
	fy_generic rows, row, name, stored, description, live, session;
	char cwd[PATH_MAX];
	const char *dir, *current_dir, *title_text;
	size_t n;

	gb = fy_generic_builder_create(&gbcfg);
	if (!gb)
		return;
	current_dir = getcwd(cwd, sizeof(cwd)) ? cwd : NULL;
	rows = fyai_branch_select_rows(fyai_browser_ctx(b), gb, b->branches, current_dir,
				       b->resume_all);
	live = b->resume ? fyai_remote_live_sessions(fyai_browser_ctx(b), gb) :
	       fy_seq_empty;
	/* Each string is read through its own stored generic: a by-value cast
	 * of a short string has no storage outside this frame to point at. */
	fy_foreach(row, rows) {
		name = fy_get(row, "branch", fy_invalid);
		if (!*newest)
			*newest = strdup(fy_castp(&name, ""));
		if (browser_add_path(b, fy_castp(&name, ""), true, &n))
			break;
		b->rows[n].updated = (uint64_t)fy_get(row, "updated", 0LL);
		b->rows[n].turns = fy_get(row, "turns", 0LL);
		if (fyai_branch_lookup(b->branches, b->rows[n].name, &branch)) {
			b->rows[n].tokens = browser_session_tokens(branch.head);
			browser_row_entry(&b->rows[n], &branch);
		}
		/* Annotate sessions currently hosted by the project server. */
		fy_foreach(session, live) {
			if (!fy_equal(fy_get(session, "branch", ""), name))
				continue;
			free(b->rows[n].state);
			b->rows[n].state = strdup(fy_sprintfa(" [live · %s]",
				fyai_remote_live_state(session)));
			b->rows[n].live = true;
		}
		stored = fy_get(row, "cwd", fy_invalid);
		dir = fy_castp(&stored, "");
		b->rows[n].cwd = dir && *dir ? strdup(dir) : NULL;
		description = fy_get(row, "description", fy_invalid);
		title_text = fy_castp(&description, "");
		b->rows[n].title = fy_is_string(description) &&
			browser_session_title_usable(title_text) ?
			strdup(title_text) : NULL;
		if (dir && *dir && !b->rows[n].cwd)
			fyai_warning(fyai_browser_ctx(b), "cannot show the directory of %s",
				     b->rows[n].name);
	}
	fy_generic_builder_destroy(gb);
}

static bool browser_has_row(const struct fyai_browser *b, const char *name)
{
	size_t i;

	for (i = 0; i < b->count; i++)
		if (!strcmp(b->rows[i].name, name))
			return true;
	return false;
}

static void browser_select_visible(struct fyai_browser *b);

static void browser_foreign_scan(void *userdata)
{
	struct fyai_browser *b = userdata;
	struct fy_generic_builder_cfg gbcfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fy_generic_builder *gb;
	struct fyai_branch existing;
	fy_generic foreign_rows, row, name, stored, path, title, source;
	enum fyai_foreign_source requested;
	char cwd[PATH_MAX];
	const char *dir;
	char *selected;
	size_t i, n;

	if (!b->resume || b->closing)
		return;
	switch (b->foreign) {
	case BROWSER_FOREIGN_CLAUDE:
		requested = FYAI_FOREIGN_CLAUDE_CODE;
		b->foreign = BROWSER_FOREIGN_CODEX;
		break;
	case BROWSER_FOREIGN_CODEX:
		requested = FYAI_FOREIGN_CODEX;
		b->foreign = BROWSER_FOREIGN_LOADED;
		break;
	default:
		return;
	}
	b->foreign_scheduled = false;
	gb = fy_generic_builder_create(&gbcfg);
	if (!gb)
		return;
	dir = getcwd(cwd, sizeof(cwd)) ? cwd : NULL;
	selected = b->selected < b->count ?
		strdup(b->rows[b->selected].name) : NULL;
	foreign_rows = fyai_foreign_sessions(fyai_browser_ctx(b), gb, requested, dir,
					       b->resume_all);
	fy_foreach(row, foreign_rows) {
		name = fy_get(row, "branch", fy_invalid);
		if (!fy_is_string(name) ||
		    fyai_branch_lookup(b->branches, fy_castp(&name, ""), &existing) ||
		    (fyai_uimodel_mirrored(fyai_browser_ctx(b)) &&
		     browser_has_row(b, fy_castp(&name, ""))))
			continue;
		if (browser_add_path(b, fy_castp(&name, ""), true, &n))
			break;
		b->rows[n].foreign = true;
		b->rows[n].updated = (uint64_t)fy_get(row, "updated", 0LL);
		b->rows[n].turns = fy_get(row, "turns", 0LL);
		b->rows[n].tokens = fy_get(row, "tokens", 0LL);
		stored = fy_get(row, "cwd", fy_invalid);
		dir = fy_castp(&stored, "");
		b->rows[n].cwd = dir && *dir ? strdup(dir) : NULL;
		path = fy_get(row, "path", fy_invalid);
		b->rows[n].path = fy_is_string(path) ?
			strdup(fy_castp(&path, "")) : NULL;
		title = fy_get(row, "title", fy_invalid);
		b->rows[n].title = fy_is_string(title) ?
			strdup(fy_castp(&title, "")) : NULL;
		source = fy_get(row, "source", fy_invalid);
		b->rows[n].source = fy_equal(source, "claude-code") ?
			FYAI_FOREIGN_CLAUDE_CODE : FYAI_FOREIGN_CODEX;
	}
	qsort(b->rows, b->count, sizeof(*b->rows), browser_compare);
	if (selected)
		for (i = 0; i < b->count; i++)
			if (!strcmp(b->rows[i].name, selected)) {
				b->selected = i;
				break;
			}
	free(selected);
	if (*b->filter)
		browser_select_visible(b);
	fy_generic_builder_destroy(gb);
	b->dirty = true;
	fyai_ui_wake(fyai_browser_ctx(b));
	if (b->foreign == BROWSER_FOREIGN_CODEX) {
		if (!fyai_event_defer(fyai_ctx_loop(fyai_browser_ctx(b)), browser_foreign_scan, b))
			b->foreign_scheduled = true;
	} else if (b->message &&
		   !strcmp(b->message, "Loading foreign sessions.")) {
		free(b->message);
		b->message = NULL;
	}
}

/*
 * The rows are made, in the order of the names: keep the selection and the
 * folds of the rows that were there, and free those.
 */
static void browser_rows_finish(struct fyai_browser *b, struct browser_row *old,
				size_t old_count, const char *selected,
				const char *newest)
{
	size_t i, j;
	bool restored = false;

	for (i = 0; i < b->count; i++) {
		if (!strcmp(b->rows[i].name, selected)) {
			b->selected = i;
			restored = true;
		}
		for (j = 0; j < old_count; j++)
			if (!strcmp(b->rows[i].name, old[j].name))
				b->rows[i].collapsed = old[j].collapsed;
	}
	if (b->resume && !restored && newest)
		for (i = 0; i < b->count; i++)
			if (!strcmp(b->rows[i].name, newest)) {
				b->selected = i;
				break;
			}
	if (*b->filter)
		browser_select_visible(b);
	for (i = 0; i < old_count; i++)
		browser_row_clear(&old[i]);
	free(old);
	b->dirty = true;
}

/* The name of the row that is selected, which the new rows look for. */
static const char *browser_selected_name(struct fyai_browser *b)
{
	return b->selected < b->count ? b->rows[b->selected].name :
	       b->resume ? "" : fyai_ctx_branch(fyai_browser_ctx(b));
}

/* The picker of sessions, read from the arena of this process. */
static void browser_sessions_ask(struct fyai_browser *b);

static void browser_refresh_resume(struct fyai_browser *b)
{
	struct browser_row *old = b->rows;
	size_t old_count = b->count;
	const char *selected;
	fy_generic root;
	char *newest = NULL;

	/* A client that has no arena asks for the sessions. */
	if (fyai_uimodel_mirrored(fyai_browser_ctx(b))) {
		browser_sessions_ask(b);
		return;
	}
	root = fyai_branches_snapshot(fyai_browser_ctx(b));
	b->refreshed = fyai_event_now_ms();
	if (fy_is_valid(root) && root.v == b->root.v &&
	    !fyai_browser_ctx(b)->cfg->transient && b->generation == fyai_agents_generation(fyai_browser_ctx(b)))
		return;
	b->generation = fyai_agents_generation(fyai_browser_ctx(b));
	b->root = root;
	b->branches = fy_is_valid(root) && !fyai_browser_ctx(b)->cfg->transient ?
		fy_get(root, "branches", fy_invalid) : fyai_browser_ctx(b)->bstate->branches;
	free(b->head);
	b->head = strdup(fy_get(root, "HEAD", ""));
	/* The picker opens on the newest session: the branch HEAD names is not
	 * what a user resuming a session is choosing between. */
	selected = browser_selected_name(b);
	b->rows = NULL;
	b->count = b->selected = 0;
	browser_refresh_sessions(b, &newest);
	qsort(b->rows, b->count, sizeof(*b->rows), browser_compare);
	browser_rows_finish(b, old, old_count, selected, newest);
	free(newest);
}

/* Build picker rows from the session query response. */
static void browser_sessions_answer(void *arg, fy_generic answer)
{
	struct fyai_browser *b = arg;
	struct browser_row *old = b->rows;
	size_t old_count = b->count, n;
	fy_generic row, name, v;
	const char *selected, *text;
	char *newest = NULL, *kept;

	b->query = 0;
	b->querying = false;
	if (fy_is_mapping(fy_get(answer, "error", fy_invalid))) {
		fyai_warning(fyai_browser_ctx(b), "the sessions: %s",
			     (const char *)fy_get(fy_get(answer, "error",
				fy_invalid), "message", "no cause"));
		return;
	}
	/* The rows stay as they are while the table does: the foreign
	 * sessions that were read are among them. */
	if (b->rev_known && b->rev == fy_get(answer, "rev", 0LL))
		return;
	b->rev = fy_get(answer, "rev", 0LL);
	b->rev_known = true;
	selected = browser_selected_name(b);
	kept = strdup(selected);
	b->rows = NULL;
	b->count = b->selected = 0;
	fy_foreach(row, fy_get(answer, "rows", fy_seq_empty)) {
		name = fy_get(row, "branch", fy_invalid);
		if (!fy_is_string(name))
			continue;
		if (!newest)
			newest = strdup(fy_castp(&name, ""));
		if (browser_add_path(b, fy_castp(&name, ""), true, &n))
			break;
		b->rows[n].updated = (uint64_t)fy_get(row, "updated", 0LL);
		b->rows[n].turns = fy_get(row, "turns", 0LL);
		b->rows[n].tokens = fy_get(row, "tokens", 0LL);
		free(b->rows[n].model);
		b->rows[n].model = strdup(fy_get(row, "model", ""));
		b->rows[n].agent = fy_get(row, "agent", false);
		v = fy_get(row, "description", fy_invalid);
		text = fy_castp(&v, "");
		free(b->rows[n].description);
		b->rows[n].description = strdup(text);
		b->rows[n].title = fy_is_string(v) &&
			browser_session_title_usable(text) ? strdup(text) : NULL;
		v = fy_get(row, "cwd", fy_invalid);
		text = fy_castp(&v, "");
		b->rows[n].cwd = *text ? strdup(text) : NULL;
		v = fy_get(row, "live", fy_invalid);
		b->rows[n].live = fy_is_string(v);
		if (b->rows[n].live) {
			free(b->rows[n].state);
			b->rows[n].state = strdup(fy_sprintfa(" [live · %s]",
							      fy_castp(&v, "")));
		}
		v = fy_get(row, "import_title", fy_invalid);
		b->rows[n].import_title = fy_is_string(v) ?
			strdup(fy_castp(&v, "")) : NULL;
		v = fy_get(fy_get(row, "import", fy_invalid), "source", fy_invalid);
		b->rows[n].import_source = fy_is_string(v) ?
			strdup(fy_castp(&v, "")) : NULL;
		v = fy_get(fy_get(row, "import", fy_invalid), "session_id",
			   fy_invalid);
		b->rows[n].import_id = fy_is_string(v) ?
			strdup(fy_castp(&v, "")) : NULL;
	}
	qsort(b->rows, b->count, sizeof(*b->rows), browser_compare);
	browser_rows_finish(b, old, old_count, kept ? kept : "", newest);
	free(kept);
	free(newest);
	b->loaded = true;
}

static void browser_sessions_ask(struct fyai_browser *b)
{
	struct fy_generic_builder *gb;
	fy_generic request;
	int rc;

	if (b->querying)
		return;
	gb = fy_generic_builder_create(NULL);
	if (!gb) {
		fyai_warning(fyai_browser_ctx(b), "cannot ask for the sessions");
		return;
	}
	request = fy_mapping(gb, "what", "sessions", "params",
			     fy_mapping(gb, "all", b->resume_all));
	b->refreshed = fyai_event_now_ms();
	b->querying = true;
	rc = fyai_uimodel_query(fyai_browser_ctx(b), request,
				browser_sessions_answer, b, &b->query);
	if (rc) {
		b->querying = false;
		b->query = 0;
	}
	fy_generic_builder_destroy(gb);
}

/* Make a row of the tree: the name, and what the page draws of it. */
static void browser_row_tree(struct browser_row *row, fy_generic from)
{
	const char *text;

	free(row->model);
	free(row->description);
	free(row->import_title);
	free(row->state);
	row->updated = (uint64_t)fy_get(from, "updated", 0LL);
	row->agent = fy_get(from, "agent", false);
	text = fy_get(from, "model", "");
	row->model = strdup(text);
	text = fy_get(from, "description", "");
	row->description = strdup(text);
	text = fy_get(fy_get(from, "import", fy_invalid), "title", "");
	row->import_title = *text ? strdup(text) : NULL;
	text = fy_get(from, "state", "");
	row->state = *text ? strdup(text) : NULL;
}

/* Build browser rows after all tree pages arrive. */
static void browser_tree_apply(struct fyai_browser *b, fy_generic tree,
			       const char *head)
{
	struct browser_row *old = b->rows;
	size_t old_count = b->count, n;
	fy_generic row, name;
	const char *selected;
	char *kept;

	selected = browser_selected_name(b);
	/* Copy the selection before freeing the old rows. */
	kept = strdup(selected);
	free(b->head);
	b->head = strdup(head);
	b->rows = NULL;
	b->count = b->selected = 0;
	/* A row that cannot be made leaves a branch off the page, so the walk
	 * stops at the first one rather than drawing a table that silently
	 * omits it. */
	fy_foreach(row, tree) {
		name = fy_get(row, "branch", fy_invalid);
		/* browser_add_path() copies the name to split it. */
		if (browser_add_path(b, fy_castp(&name, ""), true, &n))
			break;
		browser_row_tree(&b->rows[n], row);
	}
	qsort(b->rows, b->count, sizeof(*b->rows), browser_compare);
	browser_rows_finish(b, old, old_count, kept ? kept : "", NULL);
	free(kept);
	b->loaded = true;
}

static void browser_tree_ask(struct fyai_browser *b, const char *after);

/* A page of the tree came, or the answer that it did not change. */
static void browser_tree_answer(void *arg, fy_generic answer)
{
	struct fyai_browser *b = arg;
	fy_generic row, next, error = fy_get(answer, "error", fy_invalid);
	const char *code;

	b->query = 0;
	if (fy_is_mapping(error)) {
		b->querying = false;
		code = fy_get(error, "code", "failed");
		/* Restart pagination if the tree revision changes. */
		if (!strcmp(code, "stale_cursor")) {
			b->rev_known = false;
			browser_tree_ask(b, NULL);
			return;
		}
		fyai_warning(fyai_browser_ctx(b), "the branch tree: %s: %s", code,
			     (const char *)fy_get(error, "message", "no cause"));
		return;
	}
	if (fy_get(answer, "unchanged", false)) {
		b->querying = false;
		return;
	}
	fy_foreach(row, fy_get(answer, "rows", fy_seq_empty))
		b->tree = fy_append(b->tree_gb, b->tree,
				    fy_gb_internalize(b->tree_gb, row));
	next = fy_get(answer, "next", fy_null);
	if (fy_is_string(next)) {
		browser_tree_ask(b, fy_castp(&next, ""));
		return;
	}
	b->rev = fy_get(answer, "rev", 0LL);
	b->rev_known = true;
	browser_tree_apply(b, b->tree, fy_get(answer, "head", ""));
	b->querying = false;
	fy_generic_builder_reset(b->tree_gb);
	b->tree = fy_seq_empty;
}

/*
 * Ask the owner of the arena for the tree: the first page, or the one that
 * follows @after. A tree that is still as the rev says comes as a word, and
 * a tree that comes in pages is shown when the last one is here.
 */
static void browser_tree_ask(struct fyai_browser *b, const char *after)
{
	struct fy_generic_builder *gb;
	fy_generic request;
	int rc;

	if (b->querying && !after)
		return;
	if (!b->tree_gb) {
		b->tree_gb = fy_generic_builder_create(NULL);
		if (!b->tree_gb) {
			fyai_warning(fyai_browser_ctx(b), "cannot ask for the branch tree");
			return;
		}
	}
	gb = fy_generic_builder_create(NULL);
	if (!gb) {
		fyai_warning(fyai_browser_ctx(b), "cannot ask for the branch tree");
		return;
	}
	if (!after) {
		fy_generic_builder_reset(b->tree_gb);
		b->tree = fy_seq_empty;
	}
	request = fy_mapping(gb, "what", "branch_tree", "limit",
			     (long long)FYAI_QUERY_LIMIT_MAX);
	if (after)
		request = fy_assoc(gb, request, "after", after);
	else if (b->rev_known)
		request = fy_assoc(gb, request, "if_rev", b->rev);
	b->refreshed = fyai_event_now_ms();
	b->querying = true;
	rc = fyai_uimodel_query(fyai_browser_ctx(b), request, browser_tree_answer,
				b, &b->query);
	if (rc)			/* the model says why */
		b->querying = false;
	fy_generic_builder_destroy(gb);
}

static void browser_refresh(struct fyai_browser *b)
{
	if (b->resume)
		browser_refresh_resume(b);
	else
		browser_tree_ask(b, NULL);
}

/* Invalidate the data so the next refresh reloads it. */
static void browser_invalidate(struct fyai_browser *b)
{
	b->root = fy_invalid;
	b->rev_known = false;
}

static bool browser_visible(struct fyai_browser *b, size_t n)
{
	size_t i;

	if (*b->filter)
		return strstr(b->rows[n].name, b->filter) != NULL;
	for (i = 0; i < n; i++)
		if (b->rows[i].collapsed &&
		    fyai_branch_is_below(b->rows[n].name, b->rows[i].name))
			return false;
	return true;
}

/* Select the first visible row if the current selection is hidden. */
static void browser_select_visible(struct fyai_browser *b)
{
	size_t i;

	if (b->selected < b->count && browser_visible(b, b->selected))
		return;
	for (i = 0; i < b->count; i++) {
		if (browser_visible(b, i)) {
			b->selected = i;
			return;
		}
	}
}

static void browser_move(struct fyai_browser *b, int delta)
{
	size_t i = b->selected;

	while (delta && b->count) {
		if ((delta < 0 && !i) || (delta > 0 && i + 1 >= b->count))
			break;
		i = delta < 0 ? i - 1 : i + 1;
		if (browser_visible(b, i)) {
			b->selected = i;
			delta += delta < 0 ? 1 : -1;
		}
	}
	b->dirty = true;
	b->navigated = true;
}

static void browser_close_group(struct fyai_browser *b)
{
	size_t i, selected = b->selected;

	if (selected + 1 < b->count &&
	    fyai_branch_is_below(b->rows[selected + 1].name,
				 b->rows[selected].name)) {
		b->rows[selected].collapsed = true;
		return;
	}
	for (i = selected; i-- > 0;)
		if (fyai_branch_is_below(b->rows[selected].name,
					 b->rows[i].name)) {
			b->rows[i].collapsed = true;
			b->selected = i;
			b->navigated = true;
			return;
		}
}

/* Move the selection by where the renderer drew the diagram, so a move reads
 * the way the drawing looks. Returns false when the move arrives nowhere:
 * there is no drawing, or the destination is off the page the drawing holds.
 * The caller then moves through the rows, which also scrolls the page. */
static bool browser_navigate(struct fyai_browser *b, enum fyai_diagram_move dir)
{
	char from[32];
	char *to;
	size_t i;
	long n;

	if (!b->diagram || !b->drawn_count || b->details)
		return false;
	for (i = 0; i < b->drawn_count && b->drawn[i] != b->selected; i++)
		;
	if (i >= b->drawn_count)
		return false;
	snprintf(from, sizeof(from), "%s/%zu",
		 b->view == 1 ? "commits" : "entries", i);
	to = fyai_sink_diagram_navigate(fyai_browser_ctx(b)->cfg, b->diagram, from, dir,
					b->diagram_cols);
	if (!to)
		return false;
	n = strtol(strrchr(to, '/') + 1, NULL, 10);
	free(to);
	if (n < 0 || (size_t)n >= b->drawn_count)
		return false;
	b->selected = b->drawn[n];
	b->dirty = true;
	b->navigated = true;
	return true;
}

static const char *browser_form(struct fyai_browser *b)
{
	switch (b->action) {
	case 'n': case 'N':
		return b->field ? "Start reference (empty uses current branch):" :
			"New branch name:";
	case 'r': return b->field ? "Rename branch and descendants? Type yes:" :
		"New branch name (descendants move with it):";
	case 'e': return "Description (empty clears it):";
	case 'x': return b->field ? "Reset current branch? Type yes:" : "Reset current branch to reference:";
	case 'd': return "Delete this branch and reparent descendants? Type yes:";
	case 'm': return "Merge selected branch into current branch? Type yes:";
	case 'b': return "Rebase current branch onto selected branch? Type yes:";
	default: return "";
	}
}

char *fyai_browser_gitgraph_source(fy_generic rows)
{
	struct fy_generic_builder_cfg gbcfg = { .flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED };
	struct fy_generic_builder *gb;
	fy_generic config, row, name, label;
	const char *encoded, *child, *parent;
	char *source = NULL;
	FILE *fp;
	size_t len = 0, i, j, count = fy_len(rows);
	long *parents;

	if (!count)
		return strdup("gitGraph\n");
	gb = fy_generic_builder_create(&gbcfg);
	parents = malloc(count * sizeof(*parents));
	fp = open_memstream(&source, &len);
	if (!gb || !parents || !fp)
		goto out;	/* The caller draws the list instead. */
	config = fy_mapping(gb, "gitGraph", fy_mapping(gb,
		"mainBranchName", "b0", "showBranches", false));
	encoded = fyut_emit_json_string(gb, config);
	if (!encoded)
		goto out;
	fprintf(fp, "%%%%{init: %s}%%%%\ngitGraph\n", encoded);
	for (i = 0; i < count; i++) {
		row = fy_get(rows, i);
		child = fy_get(row, "name", "");
		parents[i] = -1;
		for (j = 0; j < i; j++) {
			parent = fy_get(fy_get(rows, j), "name", "");
			if (fyai_branch_is_below(child, parent))
				parents[i] = (long)j;
		}
		/* Root lanes start before any marker, so they have no shared parent. */
		if (i && parents[i] < 0)
			fprintf(fp, "branch b%zu\n", i);
	}
	for (i = 0; i < count; i++) {
		if (parents[i] >= 0)
			fprintf(fp, "checkout b%ld\nbranch b%zu\n", parents[i], i);
		else
			fprintf(fp, "checkout b%zu\n", i);
		row = fy_get(rows, i);
		name = fy_get(row, "name", fy_invalid);
		label = fy_get(row, "label", name);
		label = fy_stringf(gb, "%s%s%s%s%s%s%s", fy_castp(&label, ""),
			fy_get(row, "current", false) ? " [current]" : "",
			fy_get(row, "head", false) ? " [HEAD]" : "",
			fy_get(row, "collapsed", false) ? " [+]" : "",
			fy_get(row, "group", false) ? " [group]" : "",
			*fy_get(row, "state", "") ? " - " : "",
			fy_get(row, "state", ""));
		encoded = fyut_emit_json_string(gb, label);
		if (!encoded)
			goto out;
		fprintf(fp, "commit id: %s\n", encoded);
	}
out:
	if (fp)
		fclose(fp);
	free(parents);
	fy_generic_builder_destroy(gb);
	return source;
}

static enum fyai_sink_split browser_split(const struct fyai_browser *b);

/* One built page: the list, the diagram source drawn in its place, and how
 * much of the view it holds. */
struct browser_page {
	char *md;
	size_t header_len;
	char *tree;		/* the diagram source, or NULL for the list */
	long selected;		/* the ordinal of the selection, or -1 */
	size_t drawn;		/* the visible rows the page holds */
	size_t more;		/* the visible rows it left out */
	int rows;		/* the rows the drawing takes */
	bool fallback;		/* a name the diagram cannot carry */
};

static void browser_page_free(struct browser_page *p)
{
	free(p->md);
	free(p->tree);
	memset(p, 0, sizeof(*p));
}

/* The grid the page itself is given, which is what a diagram must fit in. The
 * aside probe stands for the preview this pass is about to build. */
static void browser_pane(struct fyai_browser *b, int *rowsp, int *colsp)
{
	struct fyai_sink_page probe = {
		.markdown = "",
		.aside = "?",
		.split = browser_split(b),
		.extent = fyai_browser_ctx(b)->cfg->branch_preview_size,
	};
	int rows = fyai_ui_surface_granted_rows(fyai_browser_ctx(b), b->surface);
	int cols = fyai_ui_surface_granted_cols(fyai_browser_ctx(b), b->surface);
	int footer_rows;

	*rowsp = fyai_sink_page_rows(&probe, rows, cols);
	*colsp = fyai_sink_page_cols(&probe, rows, cols);
	if (b->resume) {
		footer_rows = fyai_sink_markdown_measure(fyai_browser_ctx(b)->out->sink,
				browser_resume_footer, *colsp);
		if (footer_rows > 0 && footer_rows + 1 < *rowsp)
			*rowsp -= footer_rows + 1;
	}
}

static void browser_session_detail(struct fyai_browser *b, FILE *fp)
{
	struct browser_row *row;
	struct fyai_branch branch;
	fy_generic source, id;
	char when[64];
	char *model = NULL, *dir = NULL;
	const char *source_text, *id_text;
	size_t i, sessions = 0;

	if (!b->resume || b->selected >= b->count)
		return;
	row = &b->rows[b->selected];
	if (!row->branch) {
		for (i = b->selected + 1; i < b->count &&
		     fyai_branch_is_below(b->rows[i].name, row->name); i++)
			sessions += b->rows[i].branch;
		dir = fyai_prompt_literal(row->name);
		fprintf(fp, "> **Group · %s**  \n", dir ? dir : "");
		fprintf(fp, "> %zu session%s  \n", sessions,
			sessions == 1 ? "" : "s");
		free(dir);
		return;
	}
	fyai_render_time(when, sizeof(when), (long long)row->updated);
	if (row->foreign) {
		source_text = fyai_foreign_source_name(row->source);
		id_text = browser_foreign_id(row);
	} else {
		if (fyai_uimodel_mirrored(fyai_browser_ctx(b))) {
			/* The rows came with what the header says. */
			source_text = row->import_source ? row->import_source :
				      "fyai";
			id_text = row->import_id ? row->import_id : row->name;
			model = fyai_prompt_literal(row->model ? row->model : "");
		} else {
			if (!fyai_branch_lookup(b->branches, row->name, &branch))
				return;
			source = fy_get(branch.import, "source", fy_invalid);
			id = fy_get(branch.import, "session_id", fy_invalid);
			source_text = fy_is_string(source) ? fy_castp(&source, "") :
				      "fyai";
			id_text = fy_is_string(id) ? fy_castp(&id, "") : row->name;
			model = fyai_prompt_literal(fy_get(branch.config, "model", ""));
		}
	}
	dir = b->resume_all && row->cwd ? fyai_prompt_literal(row->cwd) : NULL;
	fprintf(fp, "> **%s · %.8s**%s%s  \n",
		source_text, id_text, *when ? " · " : "", when);
	if (b->message)
		fprintf(fp, "> %s  \n", b->message);
	else if (!row->foreign)
		fprintf(fp, "> %lld turn%s · %lld tokens%s%s%s%s  \n", row->turns,
			row->turns == 1 ? "" : "s", row->tokens,
			model && *model ? " · " : "",
			model ? model : "", dir ? " · " : "", dir ? dir : "");
	else
		fprintf(fp, "> %lld turn%s · %lld tokens%s%s  \n",
			row->turns, row->turns == 1 ? "" : "s", row->tokens,
			" · ", dir ? dir : "unimported");
	free(model);
	free(dir);
}

/* Build the page from at most @limit visible rows. The map from an element
 * ordinal to a row is kept on @b, because a move is answered against the page
 * that is presented. */
static void browser_build(struct fyai_browser *b, size_t limit,
			  struct browser_page *p)
{
	struct fy_generic_builder_cfg gbcfg = { .flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED };
	struct fy_generic_builder *gb = NULL;
	fy_generic graph_rows = fy_invalid;
	char *name, *model, *description, *input, *diagram_label;
	const char *leaf, *head, *state;
	FILE *fp, *diagram = NULL;
	size_t len = 0, tree_len = 0, i, j, shown, total, depth;
	bool child;

	memset(p, 0, sizeof(*p));
	p->selected = -1;
	fp = open_memstream(&p->md, &len);
	browser_warn_check(b, fp, out, "cannot build the branch page");
	if (b->selected < b->top)
		b->top = b->selected;
	shown = 0;
	for (i = b->top; i < b->selected; i++)
		shown += browser_visible(b, i);
	while (shown >= limit && b->top < b->selected)
		shown -= browser_visible(b, b->top++);
	for (i = b->top, total = 0; i < b->count; i++)
		total += browser_visible(b, i);
	if (!b->resume) {
		input = fyai_prompt_literal(b->filter);
		fprintf(fp, "**Branches** · %s · / filter%s%s",
			b->view == 1 ? "gitgraph overview" : "tree",
			*b->filter || b->input_mode == BROWSER_INPUT_FILTER ? ": " : "",
			input ? input : "");
		free(input);
	}
	/* The page states what it left out, so a view that holds a part of a
	 * long list does not read as the whole of it. */
	p->more = total > limit ? total - limit : 0;
	if (p->more && !b->resume)
		fprintf(fp, " · %zu more", p->more);
	if (!b->resume)
		fprintf(fp, "  \n%s  \n",
			fyai_ui_surface_granted_cols(fyai_browser_ctx(b), b->surface) < 50 ?
			"Enter switch · i info" :
			"Enter switch · i info · g view · p preview · "
			"a actions · Esc close");
	browser_session_detail(b, fp);
	if (b->count) {
		free(b->drawn);
		/* Without it a move has no drawing to read; the page still
		 * draws and the keys fall back to the row order. */
		b->drawn = malloc(b->count * sizeof(*b->drawn));
		if (!b->drawn)
			fyai_warning(fyai_browser_ctx(b), "cannot follow the drawn branches");
		b->drawn_count = 0;
		diagram = open_memstream(&p->tree, &tree_len);
		if (diagram)
			fprintf(diagram, "treeView-beta\n");
		else
			fyai_warning(fyai_browser_ctx(b), "cannot build the branch drawing");
		if (b->view == 1) {
			gb = fy_generic_builder_create(&gbcfg);
			if (gb)
				graph_rows = fy_sequence(gb);
		}
	}
	if (b->message && !b->resume) {
		input = fyai_prompt_literal(b->message);
		fprintf(fp, "%s  \n", input ? input : "");
		free(input);
	}
	fflush(fp);
	p->header_len = len;
	head = b->head ? b->head : "";
	for (i = b->top, shown = 0; i < b->count && shown < limit; i++) {
		if (!browser_visible(b, i))
			continue;
		/* The renderer names an element by its ordinal in the model,
		 * which is the order the rows are emitted in. */
		if (i == b->selected)
			p->selected = (long)shown;
		if (b->drawn)
			b->drawn[shown] = i;
		shown++;
		if (gb)
			graph_rows = fy_append(gb, graph_rows, fy_mapping(gb,
				"name", b->rows[i].name, "group", !b->rows[i].branch,
				"label", b->rows[i].title && *b->rows[i].title ?
					b->rows[i].title : b->rows[i].name,
				"current", !strcmp(b->rows[i].name, fyai_ctx_branch(fyai_browser_ctx(b))),
				"head", !strcmp(b->rows[i].name, head),
				"collapsed", b->rows[i].collapsed,
				"state", b->rows[i].state ? b->rows[i].state : ""));
		name = fyai_prompt_literal(b->rows[i].title && *b->rows[i].title ?
			b->rows[i].title : b->rows[i].name);
		child = i + 1 < b->count &&
			fyai_branch_is_below(b->rows[i + 1].name, b->rows[i].name);
		/* A grouping row stores no branch and reads as an empty one. */
		state = b->rows[i].foreign ? NULL : b->rows[i].state;
		model = b->rows[i].foreign ?
			fyai_prompt_literal(fyai_foreign_source_name(b->rows[i].source)) :
			fyai_prompt_literal(b->rows[i].model ? b->rows[i].model : "");
		description = b->rows[i].foreign ||
			(b->resume && b->rows[i].title) ?
			fyai_prompt_literal(browser_foreign_id(&b->rows[i])) :
			fyai_prompt_literal(b->rows[i].description ?
					    b->rows[i].description : "");
		if (b->rows[i].foreign && description && strlen(description) > 8)
			description[8] = '\0';
		fprintf(fp, "%s%s %s%s%s%s%s%s%s%s%s  \n",
			i == b->selected ? "**> " : "  ",
			child ? (b->rows[i].collapsed ? "+" : "−") : "·",
			name ? name : "", i == b->selected ? "**" : "",
			!strcmp(b->rows[i].name, fyai_ctx_branch(fyai_browser_ctx(b))) ? " [current]" : "",
			!strcmp(b->rows[i].name, head) ? " [HEAD]" : "",
			b->rows[i].foreign ? "" : !b->rows[i].branch ? " [group]" :
			state ? state : b->rows[i].agent ? " [agent · stored]" : "",
			model && *model ? " · " : "", model ? model : "",
			description && *description ? " · " : "",
			description && *description ? description : "");
		if (diagram) {
			depth = 0;
			for (j = b->top; j < i; j++)
				depth += browser_visible(b, j) &&
					fyai_branch_is_below(b->rows[i].name, b->rows[j].name);
			leaf = strrchr(b->rows[i].name, '/');
			diagram_label = b->rows[i].foreign ?
				browser_foreign_diagram_label(&b->rows[i]) :
				browser_import_diagram_label(b->rows[i].import_title);
			if (!diagram_label && b->resume)
				diagram_label = browser_native_diagram_label(&b->rows[i]);
			/* treeView has no literal-label escape for these delimiters. */
			if (strstr(b->rows[i].name, "##") || strstr(b->rows[i].name, "%%") ||
			    strpbrk(b->rows[i].name, "\"<>")) {
				fclose(diagram);
				diagram = NULL;
				p->fallback = true;
				free(name);
				free(model);
				free(description);
				free(diagram_label);
				continue;
			}
			fprintf(diagram, "%*s- %s%s%s%s%s\n", (int)(depth * 2), "",
				diagram_label ? diagram_label :
					(leaf ? leaf + 1 : b->rows[i].name),
				child && b->rows[i].collapsed ? " [+]" : "",
				!strcmp(b->rows[i].name, fyai_ctx_branch(fyai_browser_ctx(b))) ? " [current]" : "",
				!strcmp(b->rows[i].name, head) ? " [HEAD]" : "",
				b->rows[i].foreign ? "" :
				!b->rows[i].branch ? " [group]" : state ? state :
				b->rows[i].agent ? " [agent]" : "");
			free(diagram_label);
		}
		free(name);
		free(model);
		free(description);
	}
	p->drawn = shown;
	b->drawn_count = b->drawn ? shown : 0;
	if (!shown) {
		fprintf(fp, b->resume ? "No sessions to resume.  \n" :
			!b->loaded ? "Loading branches.  \n" :
			"No matching branches.  \n");
		if (diagram)
			fprintf(diagram, b->loaded || b->resume ?
				"No matching branches.\n" : "Loading branches.\n");
	}
	fclose(fp);
	if (diagram) {
		fclose(diagram);
		if (b->view == 1) {
			free(p->tree);
			p->tree = gb ? fyai_browser_gitgraph_source(graph_rows) : NULL;
		}
	} else {
		free(p->tree);
		p->tree = NULL;
	}
	fy_generic_builder_destroy(gb);
out:
	return;
}

/* The panes of rows a page holds. The viewport pans on the window; a window
 * of one pane is the page that fits, which never pans. */
#define FYAI_BROWSER_WINDOW 4

/* Fit the diagram to the pane. The rows one row of the view costs are an
 * estimate: the fit policy can add a legend the estimate does not carry, and a
 * drawing short of the pane leaves rows nobody uses. The measure is the
 * render, so take it and settle on the largest page the pane holds. */
static void browser_fit(struct fyai_browser *b, struct browser_page *p)
{
	size_t limit, cur, lo = 0, hi;
	char *header;
	int rows, cols, avail, budget, used, attempt;
	bool fits = false, legend = false;

	browser_pane(b, &rows, &cols);
	/* The header stands above the drawing, and it wraps, so the rows it
	 * takes are measured and not assumed. */
	avail = rows > 4 ? rows - 4 : 1;
	/* The drawing is a window over the view, and the pane is a viewport
	 * that pans on it, so the page holds several panes of rows. */
	budget = avail * FYAI_BROWSER_WINDOW;
	limit = (size_t)budget;
	if (b->view == 1)
		limit = budget > 3 ? (size_t)budget / 3 : 1;
	/* What the pane held on the last paint is the better first guess: the
	 * view moves by one row at a time. A geometry that changes drops it. */
	if (b->fit_rows != rows || b->fit_cols != cols || b->fit_view != b->view) {
		b->fit_lo = b->fit_hi = 0;
		b->pan = 0;
		b->fit_rows = rows;
		b->fit_cols = cols;
		b->fit_view = b->view;
	}
	hi = b->fit_hi;
	if (b->fit_lo)
		limit = b->fit_lo;
	for (attempt = 0; attempt < 4; attempt++) {
		if (attempt)
			browser_page_free(p);
		browser_build(b, limit, p);
		cur = limit;
		if (p->md) {
			header = strndup(p->md, p->header_len);
			used = header ? fyai_sink_markdown_measure(fyai_browser_ctx(b)->out->sink,
								   header, cols) : -1;
			free(header);
			if (used > 0 && used < rows) {
				avail = rows - used;
				budget = avail * FYAI_BROWSER_WINDOW;
			}
		}
		/* A source that cannot be measured is presented as built. */
		if (!p->tree || !p->drawn ||
		    fyai_sink_diagram_measure(fyai_browser_ctx(b)->cfg, p->tree, cols, &used,
					      &legend) ||
		    used < 1)
			return;
		p->rows = used;
		/* The window grows while the drawing stays legible: a legend
		 * means the labels no longer fit beside the drawing, and the
		 * page that names its branches is worth more than the page
		 * that holds more of them. */
		fits = used <= budget && !legend;
		if (fits) {
			lo = cur;
			/* The whole view is on the page, or the page above it
			 * is known not to fit. */
			if (!p->more || (hi && hi <= cur + 1))
				goto out;
			/* The rows to spare carry this many rows of the view;
			 * between a page that fits and one that does not,
			 * halve what is left. */
			limit = hi ? cur + (hi - cur) / 2 :
				cur + 1 + (size_t)(budget - used) * p->drawn / (size_t)used;
		} else {
			hi = cur;
			if (cur <= 1)
				goto out;
			/* Rows overrun by a measurable amount; a legend says
			 * only that this many lanes are too many. */
			if (lo)
				limit = lo + (cur - lo) / 2;
			else if (used > budget)
				limit = (size_t)budget * p->drawn / (size_t)used;
			else
				limit = cur / 2;
			if (!limit)
				limit = 1;
			if (limit >= cur)
				limit = cur - 1;
		}
		if (limit == cur)
			break;
	}
	/* The last try need not be the best one: present the largest page the
	 * measure accepted. */
	if (!fits && lo && lo != cur) {
		browser_page_free(p);
		browser_build(b, lo, p);
		fits = true;
	}
out:
	b->fit_lo = fits ? lo : 0;
	b->fit_hi = hi;
	b->fit_avail = avail;
}

/* Pan the viewport so the whole selected element is on the pane. The origin
 * is kept otherwise, so a move that stays on the pane moves nothing under
 * it. */
static int browser_pan(struct fyai_browser *b, const struct browser_page *p,
		       const char *selection)
{
	int row = 0, height = 1, margin, origin = b->pan, avail = b->fit_avail;

	if (!selection || avail < 1 || p->rows <= avail ||
	    fyai_sink_diagram_locate(fyai_browser_ctx(b)->cfg, p->tree, selection,
				     b->fit_cols, &row, &height)) {
		b->pan = 0;
		return 0;
	}
	if (height < 1)
		height = 1;
	/* A row of context beyond the element, where the pane has one to
	 * give: an element on the edge of the pane reads as the end of the
	 * drawing. */
	margin = avail > height + 2 ? 1 : 0;
	if (origin > p->rows - avail)
		origin = p->rows - avail;
	if (row - margin < origin)
		origin = row - margin;
	if (row + height + margin > origin + avail)
		origin = row + height + margin - avail;
	if (origin > p->rows - avail)
		origin = p->rows - avail;
	if (origin < 0)
		origin = 0;
	b->pan = origin;
	return origin;
}

static void browser_paint(struct fyai_browser *b)
{
	struct browser_page page;
	char selection[32];
	char *md = NULL, *name, *input;
	size_t len = 0, i, shown;
	FILE *fp;
	int rc;

	if (!b->dirty || !b->surface)
		return;
	b->dirty = false;
	if (b->details && b->input_mode == BROWSER_INPUT_NONE) {
		rc = browser_present(b, b->details, NULL, NULL, 0, b->offset);
		browser_warn_check(b, !rc, out, "the branch details did not render");
		return;
	}
	if (b->input_mode == BROWSER_INPUT_ACTION) {
		fp = open_memstream(&md, &len);
		browser_warn_check(b, fp, out, "cannot build the branch action form");
		name = fyai_prompt_literal(b->target);
		input = fyai_prompt_literal(b->input);
		fprintf(fp, "**%s**  \n%s  \n%s\n\nType in the prompt · Enter accepts · Escape cancels\n",
			name ? name : "", browser_form(b), input ? input : "");
		free(name);
		free(input);
		if (b->field && (b->action == 'r' || b->action == 'x')) {
			input = fyai_prompt_literal(b->reference);
			fprintf(fp, "Destination: %s  \n", input ? input : "");
			free(input);
		}
		if (b->action == 'r' || b->action == 'd') {
			shown = 0;
			for (i = 0; i < b->count; i++) {
				if (!strcmp(b->rows[i].name, b->target) ||
				    !fyai_branch_is_below(b->rows[i].name, b->target))
					continue;
				if (shown++ >= 3)
					continue;
				name = fyai_prompt_literal(b->rows[i].name);
				fprintf(fp, "Affected descendant: %s  \n", name ? name : "");
				free(name);
			}
			if (shown > 3)
				fprintf(fp, "%zu more descendants are affected.\n", shown - 3);
		}
		if (b->message) {
			input = fyai_prompt_literal(b->message);
			fprintf(fp, "\n%s\n", input ? input : "");
			free(input);
		}
		fclose(fp);
		rc = md ? browser_present(b, md, NULL, NULL, 0, 0) : -1;
		free(md);
		browser_warn_check(b, !rc, out, "the branch action form did not render");
		return;
	}
	browser_fit(b, &page);
	if (!page.md) {
		browser_page_free(&page);
		browser_warn_check(b, false, out, "cannot build the branch page");
		return;
	}
	if (page.tree) {
		snprintf(selection, sizeof(selection), "%s/%ld",
			 b->view == 1 ? "commits" : "entries", page.selected);
		input = strndup(page.md, page.header_len);
		rc = input ? browser_present(b, input, page.tree,
					     page.selected >= 0 ? selection : NULL,
					     browser_pan(b, &page,
							 page.selected >= 0 ? selection : NULL),
					     0) : -1;
		free(input);
		if (rc) {
			/* The drawing did not render; the plain rows say the same
			 * thing and are what the reader gets instead. */
			/* fy_sprintfa() is stack storage: it lives to the end
			 * of this frame and is not freed. */
			input = fy_sprintfa("Diagram unavailable; showing plain rows.\n\n%s",
					    page.md);
			rc = browser_present(b, input, NULL, NULL, 0, 0);
		}
	} else if (page.fallback) {
		input = fy_sprintfa("Literal branch labels require plain rows.\n\n%s",
				    page.md);
		rc = browser_present(b, input, NULL, NULL, 0, 0);
	} else
		rc = browser_present(b, page.md, NULL, NULL, 0, 0);
	browser_page_free(&page);
	browser_warn_check(b, !rc, out, "the branch page did not render");
out:
	return;
}


static void browser_grant(void *owner, int rows, int cols)
{
	struct fyai_browser *b = owner;

	(void)fyai_ui_surface_resize(b->surface, rows, cols);
	fyai_workpane_grid_resized(fyai_browser_ctx(b)->screen->workpane, b->surface, rows, cols);
	b->dirty = true;
	browser_paint(b);
}

static const struct fyai_workpane_tile_ops browser_ops = {
	.apply_grant = browser_grant,
};

bool fyai_browser_surface(struct fyai_ctx *ctx, const struct fytim_surface *sf)
{
	return ctx && ctx->screen->browser && ctx->screen->browser->surface == sf;
}

/*
 * Open the browser, as the branch browser or as the resume picker. The picker
 * asks layout for the whole pane, because choosing the session is the only
 * thing the invocation is doing yet.
 */
static int browser_open(struct fyai_ctx *ctx, bool resume, bool all,
			bool quit_on_cancel)
{
	struct fyai_browser *b;
	int rc;

	if (!fyai_ui_active(ctx))
		return fyai_branch_list(ctx, NULL, true);
	b = ctx->screen->browser;
	if (!b) {
		b = calloc(1, sizeof(*b));
		fyai_error_check(ctx, b, err_out, "cannot open the branch browser");
		b->ctx = ctx;
		b->resume = resume;
		b->resume_all = all;
		b->quit_on_cancel = quit_on_cancel;
		b->view = ctx->cfg->branch_view &&
			!strcmp(ctx->cfg->branch_view, "gitgraph") ? 1 : 0;
		b->configured_view = b->view;
		b->preview_mode = browser_preview_mode(ctx->cfg->branch_preview);
		b->configured_preview = b->preview_mode;
		if (resume)
			b->view = 0;
		b->root = b->branches = fy_invalid;
		b->preview_root = fy_invalid;
		ctx->screen->browser = b;
		b->surface = fyai_ui_surface_open(ctx, 16, 80);
		if (!b->surface)
			goto fail;
		rc = fyai_workpane_register(ctx->screen->workpane, b->surface,
			resume ? FYAI_WORKPANE_TILE_PICKER :
				 FYAI_WORKPANE_TILE_BROWSER, b, &browser_ops,
			resume ? FYAI_WORKPANE_FILL : 16, 0);
		if (rc)
			goto fail;
		if (resume)
			fyai_workpane_set_zoom(ctx->screen->workpane, b->surface);
		browser_refresh(b);
	}
	fyai_tools_focus_next(ctx);
	fyai_workpane_set_focus(ctx->screen->workpane, b->surface);
	fyai_ui_wake(ctx);
	return 0;
fail:
	fyai_browser_close(ctx);
err_out:
	return -1;
}

int fyai_browser_open(struct fyai_ctx *ctx)
{
	return browser_open(ctx, false, false, false);
}

int fyai_browser_open_resume(struct fyai_ctx *ctx, bool all)
{
	return browser_open(ctx, true, all, true);
}

int fyai_browser_open_switch(struct fyai_ctx *ctx, bool all)
{
	/* The branch browser and the picker share the one browser. */
	if (ctx->screen->browser && !ctx->screen->browser->resume)
		fyai_browser_close(ctx);
	return browser_open(ctx, true, all, false);
}

void fyai_browser_close(struct fyai_ctx *ctx)
{
	struct fyai_browser *b = ctx ? ctx->screen->browser : NULL;
	size_t i;

	if (!b)
		return;
	fyai_event_defer_cancel(fyai_ctx_loop(ctx), browser_foreign_scan, b);
	if (b->resume && b->quit_on_cancel && !b->picked)
		fyai_ui_quit_request(ctx);
	fyai_ui_surface_close(ctx, b->surface);
	if (b->query)
		fyai_uimodel_query_cancel(ctx, b->query);
	if (b->command)
		fyai_uimodel_query_cancel(ctx, b->command);
	if (b->preview_ask.id)
		fyai_uimodel_query_cancel(ctx, b->preview_ask.id);
	if (b->details_ask.id)
		fyai_uimodel_query_cancel(ctx, b->details_ask.id);
	for (i = 0; i < b->count; i++)
		browser_row_clear(&b->rows[i]);
	fy_generic_builder_destroy(b->tree_gb);
	free(b->head);
	free(b->rows);
	free(b->drawn);
	free(b->diagram);
	free(b->details);
	free(b->message);
	free(b->preview);
	if (b->draft)
		fyai_ui_input_set(ctx, b->draft);
	free(b->draft);
	free(b);
	ctx->screen->browser = NULL;
	/* Restore the client header after closing the browser. */
	if (fyai_uimodel_mirrored(ctx))
		fyai_ui_header_refresh(ctx);
	fyai_ui_wake(ctx);
}

void fyai_browser_service(struct fyai_ctx *ctx)
{
	struct fyai_browser *b = ctx->screen->browser;

	if (!b)
		return;
	if (fyai_event_now_ms() - b->refreshed >= 1000)
		browser_refresh(b);
	/* Read-only views and live controls do not start an engine loop. */
	if (b->pending && strchr("itlczAK", b->pending))
		fyai_browser_step(ctx);
	browser_paint(b);
	if (b->resume &&
	    (b->foreign == BROWSER_FOREIGN_CLAUDE ||
	     b->foreign == BROWSER_FOREIGN_CODEX) &&
	    !b->foreign_scheduled &&
	    !fyai_event_defer(fyai_ctx_loop(ctx), browser_foreign_scan, b))
		b->foreign_scheduled = true;
}

static void browser_accept(struct fyai_browser *b)
{
	if ((b->action == 'x' || b->action == 'r') && !b->field) {
		memcpy(b->reference, b->input, strlen(b->input) + 1);
		b->input[0] = '\0';
		b->field = 1;
	} else if ((b->action == 'n' || b->action == 'N') && !b->field) {
		if (strlen(b->input) >= sizeof(b->target) || !fyai_branch_name_valid(b->input)) {
			browser_message(b, "Enter a valid branch name.");
			return;
		}
		memcpy(b->target, b->input, strlen(b->input) + 1);
		b->input[0] = '\0';
		b->field = 1;
	} else if ((b->action == 'd' || b->action == 'm' || b->action == 'b' ||
		    b->action == 'x' || b->action == 'r') &&
		   strcmp(b->input, "yes")) {
		browser_message(b, "Type yes to confirm, or Escape to cancel.");
	} else {
		b->pending = b->action;
		b->action = 0;
		b->input_mode = BROWSER_INPUT_NONE;
	}
}

static void browser_edit(struct fyai_browser *b)
{
	free(b->draft);
	b->draft = fyai_ui_input_copy(fyai_browser_ctx(b));
	fyai_workpane_clear_focus(fyai_browser_ctx(b)->screen->workpane);
	fyai_ui_input_set(fyai_browser_ctx(b), b->input_mode == BROWSER_INPUT_FILTER ?
			  b->filter : "");
}

static void browser_edit_end(struct fyai_browser *b)
{
	fyai_ui_input_set(fyai_browser_ctx(b), b->draft);
	free(b->draft);
	b->draft = NULL;
	fyai_workpane_set_focus(fyai_browser_ctx(b)->screen->workpane, b->surface);
	b->dirty = true;
	fyai_ui_wake(fyai_browser_ctx(b));
}

bool fyai_browser_cancel_input(struct fyai_ctx *ctx)
{
	struct fyai_browser *b = ctx->screen->browser;

	if (!b || b->input_mode == BROWSER_INPUT_NONE)
		return false;
	b->action = 0;
	b->input_mode = BROWSER_INPUT_NONE;
	browser_edit_end(b);
	return true;
}

bool fyai_browser_input(struct fyai_ctx *ctx, const char *line)
{
	struct fyai_browser *b = ctx->screen->browser;
	size_t len = strlen(line);

	if (!b || b->input_mode == BROWSER_INPUT_NONE)
		return false;
	if (len >= (b->input_mode == BROWSER_INPUT_FILTER ? sizeof(b->filter) :
		    sizeof(b->input))) {
		browser_message(b, "The value is too long. Enter a shorter value.");
		fyai_ui_input_set(ctx, line);
		return true;
	}
	if (b->input_mode == BROWSER_INPUT_FILTER) {
		memcpy(b->filter, line, len + 1);
		b->input_mode = BROWSER_INPUT_NONE;
		b->selected = b->top = 0;
		browser_select_visible(b);
	} else {
		memcpy(b->input, line, len + 1);
		browser_accept(b);
	}
	if (b->input_mode == BROWSER_INPUT_NONE)
		browser_edit_end(b);
	else
		fyai_ui_input_set(ctx, "");
	b->dirty = true;
	fyai_ui_wake(ctx);
	return true;
}

static void browser_key(struct fyai_browser *b, unsigned char c)
{
	b->dirty = true;
	if (c == 27 || c == 3) {
		if (b->input_mode != BROWSER_INPUT_NONE) {
			b->action = 0;
			b->input_mode = BROWSER_INPUT_NONE;
		} else if (b->details) {
			free(b->details);
			b->details = NULL;
		} else
			b->closing = true;
		return;
	}
	if (c == 'j' || c == 'k') {
		if (b->details) {
			if (c == 'j') b->offset++;
			else if (b->offset) b->offset--;
		} else if (b->view != 1 ||
			   !browser_navigate(b, c == 'j' ? FYAI_DIAGRAM_DOWN :
						 FYAI_DIAGRAM_UP))
			browser_move(b, c == 'j' ? 1 : -1);
		return;
	}
	if (c == '/') {
		b->input_mode = BROWSER_INPUT_FILTER;
		browser_edit(b);
		return;
	}
	if (c == 'a') {
		free(b->details);
		b->details = strdup("**Branch actions**\n\n"
			"Enter switch and close · i info · s switch  \n"
			"n create · N create and switch  \n"
			"r rename · d delete · e describe  \n"
			"m merge · b rebase · x reset current branch  \n"
			"t transcript · l reflog · c configuration  \n"
			"z zoom · A attach · K stop live agent  \n"
			"p session preview · R refresh  \n"
			"Escape returns to the branch tree.\n");
		b->offset = 0;
		return;
	}
	if (c == 'g') {
		if (!b->resume)
			b->view = !b->view;
		return;
	}
	if (c == 'f' && b->resume) {
		if (b->foreign == BROWSER_FOREIGN_OFF) {
			b->foreign = BROWSER_FOREIGN_CLAUDE;
			b->foreign_scheduled = false;
			browser_message(b, "Loading foreign sessions.");
		} else {
			b->foreign = BROWSER_FOREIGN_OFF;
			b->foreign_scheduled = false;
			fyai_event_defer_cancel(fyai_ctx_loop(fyai_browser_ctx(b)),
					      browser_foreign_scan, b);
			free(b->message);
			b->message = NULL;
			browser_invalidate(b);
			browser_refresh(b);
		}
		return;
	}
	if (c == 'p') {
		b->preview_mode = (b->preview_mode + 1) %
			(sizeof(browser_preview_names) / sizeof(*browser_preview_names));
		browser_message(b, browser_preview_names[b->preview_mode][0] == 'o' ?
			"Session preview off." :
			b->preview_mode == 1 ? "Session preview at the right." :
			b->preview_mode == 2 ? "Session preview at the foot." :
			"Session preview follows the pane.");
		return;
	}
	if (c == 'R') {
		fyai_event_defer_cancel(fyai_ctx_loop(fyai_browser_ctx(b)),
					browser_foreign_scan, b);
		browser_invalidate(b);
		browser_refresh(b);
		if (b->resume) {
			if (b->foreign != BROWSER_FOREIGN_OFF)
				b->foreign = BROWSER_FOREIGN_CLAUDE;
			b->foreign_scheduled = false;
			if (b->foreign != BROWSER_FOREIGN_OFF)
				browser_message(b, "Loading foreign sessions.");
		}
		return;
	}
	if (!b->count || !browser_visible(b, b->selected))
		return;
	if (c == 'h' || c == 'v') {
		if (c == 'h')
			browser_close_group(b);
		else
			b->rows[b->selected].collapsed = false;
		return;
	}
	if (!b->rows[b->selected].branch && c != 'n' && c != 'N')
		return;
	if (b->rows[b->selected].foreign && c != '\r' && c != '\n' && c != 'i')
		return;
	if (strchr("nNredmbx", c)) {
		b->input_mode = BROWSER_INPUT_ACTION;
		b->action = c;
		b->field = 0;
		b->input[0] = '\0';
		browser_edit(b);
	} else if (c == '\r' || c == '\n')
		b->pending = 'S';
	else if (strchr("istlczAK", c))
		b->pending = c;
	snprintf(b->target, sizeof(b->target), "%s", b->rows[b->selected].name);
}

bool fyai_browser_keys(struct fyai_ctx *ctx, const char *data, size_t len)
{
	struct fyai_browser *b = ctx->screen->browser;
	size_t i;
	char c;

	if (!b || fyai_workpane_focused(ctx->screen->workpane) != b->surface)
		return false;
	for (i = 0; i < len; i++) {
		c = data[i];
		if (b->escape_len || (c == 27 && i + 1 < len && data[i + 1] == '[')) {
			if (b->escape_len + 1 < sizeof(b->escape))
				b->escape[b->escape_len++] = c;
			if (b->escape_len < 3)
				continue;
			if ((c >= 'A' && c <= 'Z') || c == '~') {
				if (c == 'A') browser_key(b, 'k');
				if (c == 'B') browser_key(b, 'j');
				/* Gitgraph lanes run across the pane, so the
				 * lateral keys move on the drawing there. The
				 * tree keeps them for collapse and expand. */
				if ((c == 'D' || c == 'C') &&
				    b->view == 1 && !b->details)
					(void)browser_navigate(b, c == 'C' ?
						FYAI_DIAGRAM_RIGHT : FYAI_DIAGRAM_LEFT);
				else if (c == 'D') browser_key(b, 'h');
				else if (c == 'C') browser_key(b, 'v');
				if (c == 'H') { b->selected = b->top = b->offset = 0; }
				if (c == 'F' && b->count) b->selected = b->count - 1;
				if (c == '~') {
					browser_move(b, b->escape[2] == '5' ? -8 : 8);
					if (b->details)
						b->offset = b->escape[2] == '5' ?
							(b->offset > 8 ? b->offset - 8 : 0) : b->offset + 8;
				}
				b->escape_len = 0;
				b->dirty = true;
			}
		} else
			browser_key(b, c);
		if (b->closing) {
			fyai_browser_close(ctx);
			if (i + 1 < len)
				(void)fyai_ui_keys_return(ctx, data + i + 1, len - i - 1);
			return true;
		}
		if (b->input_mode != BROWSER_INPUT_NONE) {
			if (i + 1 < len)
				(void)fyai_ui_keys_return(ctx, data + i + 1, len - i - 1);
			break;
		}
	}
	fyai_ui_wake(ctx);
	return true;
}

/*
 * Give the preview of a branch the display settings of that branch. The copy
 * @cfg keeps its strings in @gb and a palette cache of its own, so nothing of
 * the session changes. The terminal is not asked: an auto theme takes the
 * variant of the session, and a terminal ground applies only when the session
 * has asked the terminal already. Returns true when @cfg owns its palettes.
 */
static bool browser_preview_style(struct fyai_ctx *ctx, struct fyai_cfg *cfg,
				  struct fy_generic_builder *gb,
				  fy_generic config)
{
	fy_generic display;
	int rc;

	display = fy_get(config, "display", fy_invalid);
	if (!fy_is_mapping(display))
		return false;
	cfg->gb = gb;
	cfg->palette = NULL;
	cfg->palettes = NULL;
	cfg->npalettes = 0;
	cfg->palette_theme = NULL;
	cfg->palette_variant = NULL;
	cfg->palette_ground = NULL;
	cfg->palette_ansi = NULL;
	/* the preview does not probe the terminal */
	cfg->terminal_probed = true;
	rc = fyai_config_apply(cfg, fy_mapping(gb, "display", display));
	if (rc)
		fyai_warning(ctx, "the preview keeps its display settings: "
			     "the branch settings are not valid");
	/* Standard output is not the terminal while the UI is open: take
	 * the colour that the session resolved for it. */
	if (!cfg->color || !strcmp(cfg->color, "auto"))
		cfg->color = ctx->cfg->color;
	if (cfg->markdown)
		fyai_markdown_load_style_as(cfg, ctx->cfg->theme_variant);
	return true;
}

/* Render a read-only view of one branch through a capture sink. Returns the
 * captured Markdown source, which the caller owns. */
/*
 * The branch table that a view renders from: the arena of this process. The
 * tree of the browser comes from a query and holds no entries, so a render
 * reads the table when it needs one. A client with no arena has none.
 */
static fy_generic browser_table(struct fyai_browser *b)
{
	struct fyai_ctx *ctx = fyai_browser_ctx(b);
	fy_generic root;

	if (fy_is_mapping(b->branches))
		return b->branches;
	if (fyai_uimodel_mirrored(ctx))
		return fy_invalid;
	root = fyai_branches_snapshot(ctx);
	return fy_is_valid(root) && !ctx->cfg->transient ?
	       fy_get(root, "branches", fy_invalid) : ctx->bstate->branches;
}

/*
 * Render a view of the branch @name of @table: the recap of its turns, its
 * configuration, its reflog or its card, by @action. The text has SGR when
 * the configuration of @ctx has colour. The caller owns it. A process that
 * has the arena renders for a client that has none.
 */
static char *browser_render(struct fyai_ctx *ctx, fy_generic table,
			    const char *name, const struct fyai_branch *branchp,
			    char action, int cols, int rows);

char *fyai_browser_capture(struct fyai_ctx *ctx, fy_generic table,
			   const char *name, char action, int cols, int rows)
{
	struct fyai_branch branch;

	if (!fyai_branch_lookup(table, name, &branch))
		return NULL;
	return browser_render(ctx, table, name, &branch, action, cols, rows);
}

/*
 * Render @branchp, which a lookup of @table gave or a replica of the turns of
 * a branch makes, as fyai_browser_capture() does.
 */
static char *browser_render(struct fyai_ctx *ctx, fy_generic table,
			    const char *name, const struct fyai_branch *branchp,
			    char action, int cols, int rows)
{
	struct fyai_ctx view = *ctx;
	struct fyai_cfg cfg;
	struct fyai_transient transient;
	struct fyai_view_own own;
	const struct fyai_branch branch = *branchp;
	struct fy_generic_builder_cfg gbcfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fy_generic_builder *gb;
	fy_generic data;
	const char *captured;
	char *out = NULL;
	size_t len = 0;
	FILE *fp = NULL;
	bool own_style = false;
	int rc;

	fyai_cfg_copy_muted(&cfg, ctx->cfg);
	gb = fy_generic_builder_create(&gbcfg);
	capture_warn_check(ctx, gb, none, "cannot build the branch preview of %s", name);
	view.cfg = &cfg;
	fyai_uimodel_view_detach(&view, &own);
	view.out->display_output = NULL;
	view.screen->browser = NULL;
	view.bstate->name = (char *)name;
	view.bstate->branches = table;
	view.bstate->prev = branch.entry;
	view.turn->last_message = branch.head;
	fyai_transient_init(&transient);
	transient.gb = gb;
	view.transient = &transient;
	if (cols > 0)
		cfg.render_width = cols;
	own_style = browser_preview_style(ctx, &cfg, gb, branch.config);
	/* The preview is a render, not a source: a recap mixes Markdown with
	 * rows another path already drew, and only the renderer can place
	 * both at this width. */
	if (action == 'p') {
		fp = open_memstream(&out, &len);
		capture_warn_check(ctx, fp, out, "cannot build the preview of %s", name);
		view.out->sink = fyai_sink_create_render(&view, fp);
	} else
		view.out->sink = fyai_sink_create_capture(&view);
	capture_warn_check(ctx, view.out->sink, out, "cannot render the preview of %s", name);
	if (action == 't')
		rc = fyai_display_recap(&view, 10, 0);
	else if (action == 'p')
		rc = fyai_display_recap(&view, -1, rows);
	else if (action == 'i')
		rc = fyai_branch_show(&view, name);
	else {
		data = action == 'l' ? fyai_list_reflog_data(&view, gb) : branch.config;
		rc = fyai_generic_to_markdown(&view, fy_invalid, data);
	}
	/* A recap returns the exchanges it showed; only a negative is a
	 * failure. */
	if (rc < 0)
		fyai_warning(ctx, "the preview of %s is incomplete", name);
	if (!fp) {
		captured = fyai_sink_captured(view.out->sink, NULL);
		out = captured ? strdup(captured) : NULL;
		if (!out)
			fyai_warning(ctx, "cannot keep the preview of %s", name);
	}
	fyai_sink_destroy(view.out->sink);
out:
	/* The memstream must be closed before @out names its bytes. */
	if (fp && fclose(fp))
		fyai_warning(ctx, "the preview of %s was not completed", name);
	/* The renderers of the preview are gone with its sink. */
	if (own_style)
		markdown_palettes_destroy(&cfg);
	fy_generic_builder_destroy(gb);
	return out;
none:
	return NULL;
}

static char *browser_capture(struct fyai_browser *b, char *name,
			     char action, int cols, int rows)
{
	return fyai_browser_capture(fyai_browser_ctx(b), browser_table(b), name,
				    action, cols, rows);
}

/*
 * The answer to the query `sessions` {all}: the sessions that the picker
 * offers, from the arena of this process, with what a row draws of each: its
 * model, its tokens and its import.
 */
fy_generic fyai_browser_sessions_answer(struct fyai_ctx *ctx,
					struct fy_generic_builder *gb,
					fy_generic request)
{
	fy_generic params = fy_get(request, "params", fy_map_empty), root, table;
	fy_generic rows, row, name, out = fy_seq_empty, title;
	struct fyai_branch branch;
	fy_generic live, session;
	char cwd[PATH_MAX];

	live = fyai_remote_live_sessions(ctx, gb);
	root = fyai_branches_snapshot(ctx);
	table = fy_is_valid(root) && !ctx->cfg->transient ?
		fy_get(root, "branches", fy_invalid) : ctx->bstate->branches;
	rows = fyai_branch_select_rows(ctx, gb, table,
				       getcwd(cwd, sizeof(cwd)) ? cwd : NULL,
				       fy_get(params, "all", false));
	fy_foreach(row, rows) {
		name = fy_get(row, "branch", fy_invalid);
		if (fy_is_string(name) &&
		    fyai_branch_lookup(table, fy_castp(&name, ""), &branch)) {
			title = fy_get(branch.import, "title", fy_invalid);
			row = fy_assoc(gb, row, "tokens",
				       browser_session_tokens(branch.head),
				       "model", fy_value(gb, fy_get(branch.config,
							"model", "")),
				       "agent", fy_is_valid(branch.agent));
			fy_foreach(session, live)
				if (fy_equal(fy_get(session, "branch", ""), name))
					row = fy_assoc(gb, row, "live",
						fy_value(gb, fyai_remote_live_state(session)));
			if (fy_is_string(title))
				row = fy_assoc(gb, row, "import_title", title);
			if (fy_is_mapping(branch.import))
				row = fy_assoc(gb, row, "import", branch.import);
		}
		out = fy_append(gb, out, row);
	}
	return fy_mapping(gb, "what", "sessions", "rows", out, "rev",
			  fy_value(gb, (long long)table.v));
}

/*
 * The answer of the owner of the arena to `branch_preview`: the render of a
 * branch for a client that has no arena. The client names the colour and the
 * variant of its theme, which the render takes in place of those of this
 * process for the call.
 */
fy_generic fyai_browser_preview_answer(struct fyai_ctx *ctx,
				       struct fy_generic_builder *gb,
				       fy_generic request)
{
	fy_generic params = fy_get(request, "params", fy_map_empty), root, inner;
	const char *name = fy_get(params, "branch", "");
	const char *action = fy_get(params, "action", "p");
	const char *color = fy_get(params, "color", (const char *)NULL);
	const char *variant = fy_get(params, "theme_variant", (const char *)NULL);
	const char *saved_color = ctx->cfg->color;
	const char *saved_variant = ctx->cfg->theme_variant;
	long long cols = fy_get(params, "cols", 0LL), rows = fy_get(params, "rows", 0LL);
	char *text;
	bool found;

	if (!fyai_branch_name_ref_valid(name) || !action[0] ||
	    !strchr("ptilc", action[0]) || action[1]) {
		inner = fy_mapping(gb, "code", "bad_request", "message",
				   "a preview names a branch and an action of p, t, i, l or c");
		return fy_mapping(gb, "error", inner);
	}
	root = fyai_branches_snapshot(ctx);
	if (color)
		ctx->cfg->color = color;
	if (variant)
		ctx->cfg->theme_variant = variant;
	text = fyai_browser_capture(ctx, fy_is_valid(root) ?
				    fy_get(root, "branches", fy_invalid) :
				    ctx->bstate->branches, name, action[0],
				    cols > 0 && cols < 1000 ? (int)cols : 0,
				    rows > 0 && rows < 1000 ? (int)rows : 0);
	ctx->cfg->color = saved_color;
	ctx->cfg->theme_variant = saved_variant;
	if (text && strlen(text) > FYAI_QUERY_BYTES_MAX) {
		free(text);
		inner = fy_mapping(gb, "code", FYAI_QUERY_TOO_LARGE, "message",
				   "the render is larger than an answer may be");
		return fy_mapping(gb, "error", inner);
	}
	found = text != NULL;
	inner = fy_mapping(gb, "what", "branch_preview", "found", found,
			   "text", text ? text : "");
	free(text);
	return inner;
}

static char *browser_foreign_capture(struct fyai_browser *b,
				     const struct browser_row *row,
				     char action, int cols, int rows)
{
	struct fy_generic_builder_cfg gbcfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fyai_ctx view = *fyai_browser_ctx(b);
	struct fyai_cfg cfg;
	struct fyai_transient transient;
	struct fyai_view_own own;
	struct fy_generic_builder *gb;
	FILE *fp = NULL;
	const char *captured;
	char *out = NULL;
	size_t len = 0;

	fyai_cfg_copy_muted(&cfg, fyai_browser_ctx(b)->cfg);
	gb = fy_generic_builder_create(&gbcfg);
	if (!gb)
		return NULL;
	view.cfg = &cfg;
	fyai_uimodel_view_detach(&view, &own);
	view.out->display_output = NULL;
	view.screen->browser = NULL;
	fyai_transient_init(&transient);
	transient.gb = gb;
	view.transient = &transient;
	view.turn->last_message = fy_invalid;
	if (cols > 0)
		cfg.render_width = cols;
	if (action == 'p') {
		fp = open_memstream(&out, &len);
		if (!fp)
			goto out;
		view.out->sink = fyai_sink_create_render(&view, fp);
	} else
		view.out->sink = fyai_sink_create_capture(&view);
	if (!view.out->sink)
		goto out;
	if (fyai_foreign_preview(&view, row->path, row->source,
				 action == 'p' ? -1 : 10,
				 action == 'p' ? rows : 0) < 0)
		goto out_sink;
	if (!fp) {
		captured = fyai_sink_captured(view.out->sink, NULL);
		out = captured ? strdup(captured) : NULL;
	}
out_sink:
	fyai_sink_destroy(view.out->sink);
out:
	if (fp && fclose(fp)) {
		free(out);
		out = NULL;
	}
	fy_generic_builder_destroy(gb);
	return out;
}

/*
 * The text of an answer: a render that the owner made, or the turns that it
 * gave, which this process renders itself, as it renders its history. The
 * owner has no display records to recap, and the client has the renderer.
 * The caller owns the text; NULL when there is none.
 */
static char *browser_answer_text(struct fyai_browser *b,
				 const struct browser_ask *ask, fy_generic answer)
{
	struct fy_generic_builder *gb;
	struct fyai_branch branch;
	fy_generic turn, head = fy_null;
	char *text;

	if (fy_is_mapping(fy_get(answer, "error", fy_invalid)) ||
	    !fy_get(answer, "found", false))
		return NULL;
	if (!fy_is_sequence(fy_get(answer, "turns", fy_invalid))) {
		text = strdup(fy_get(answer, "text", ""));
		return text;
	}
	gb = fy_generic_builder_create(NULL);
	if (!gb)
		return NULL;
	/* A chain of the turns, the newest last, as the history of a client. */
	fy_foreach(turn, fy_get(answer, "turns", fy_seq_empty))
		head = fy_gb_internalize(gb, fy_mapping(gb, "messages",
			fy_get(turn, "messages", fy_seq_empty), "display_outputs",
			fy_get(turn, "display_outputs", fy_seq_empty),
			"previous", head));
	fyai_branch_decode(fy_invalid, &branch);
	branch.head = fy_is_null(head) ? fy_invalid : head;
	if (fy_is_mapping(fy_get(answer, "display", fy_invalid)))
		branch.config = fy_mapping(gb, "display",
					   fy_get(answer, "display"));
	text = browser_render(fyai_browser_ctx(b), fy_invalid, ask->branch, &branch,
			      ask->action, ask->cols, ask->rows);
	fy_generic_builder_destroy(gb);
	return text;
}

static void browser_preview_answered(void *arg, fy_generic answer)
{
	struct fyai_browser *b = arg;
	char *text;

	b->preview_ask.id = 0;
	text = browser_answer_text(b, &b->preview_ask, answer);
	if (!text)
		return;
	free(b->preview);
	b->preview = text;
	snprintf(b->preview_branch, sizeof(b->preview_branch), "%s",
		 b->preview_ask.branch);
	b->preview_generation = b->generation;
	b->preview_root = b->root;
	b->preview_rev = b->preview_ask.rev;
	b->preview_updated = b->preview_ask.updated;
	b->preview_cols = b->preview_ask.cols;
	b->preview_rows = b->preview_ask.rows;
	b->dirty = true;
	fyai_ui_wake(fyai_browser_ctx(b));
}

static void browser_details_answered(void *arg, fy_generic answer)
{
	struct fyai_browser *b = arg;
	char *text;

	b->details_ask.id = 0;
	text = browser_answer_text(b, &b->details_ask, answer);
	if (!text)
		return;
	free(b->details);
	b->details = text;
	b->offset = 0;
	b->dirty = true;
	fyai_ui_wake(fyai_browser_ctx(b));
}

/*
 * Ask the owner of the arena for the render of @name: the preview beside the
 * list, or the card of an action. The answer is put in place when it comes.
 */
static void browser_render_ask(struct fyai_browser *b, struct browser_ask *ask,
			       const char *name, char action, int cols, int rows,
			       fyai_uimodel_answer_fn done)
{
	struct fyai_ctx *ctx = fyai_browser_ctx(b);
	struct fy_generic_builder *gb;
	fy_generic params, request;
	char act[2] = { action, '\0' };
	int rc;

	if (ask->id)
		fyai_uimodel_query_cancel(ctx, ask->id);
	gb = fy_generic_builder_create(NULL);
	if (!gb)
		return;
	if (action == 'p' || action == 't') {
		/* The recap is drawn from the turns, here. */
		params = fy_mapping(gb, "branch", name, "depth",
				    action == 't' ? 10LL : (long long)(rows / 2 + 3));
		request = fy_mapping(gb, "what", "branch_turns", "params", params);
	} else {
		params = fy_mapping(gb, "branch", name, "action", act, "cols",
				    (long long)cols, "rows", (long long)rows);
		if (ctx->cfg->color)
			params = fy_assoc(gb, params, "color", ctx->cfg->color);
		if (ctx->cfg->theme_variant)
			params = fy_assoc(gb, params, "theme_variant",
					  ctx->cfg->theme_variant);
		request = fy_mapping(gb, "what", "branch_preview", "params", params);
	}
	ask->action = action;
	snprintf(ask->branch, sizeof(ask->branch), "%s", name);
	ask->cols = cols;
	ask->rows = rows;
	ask->rev = b->rev;
	ask->updated = b->selected < b->count ? b->rows[b->selected].updated : 0;
	rc = fyai_uimodel_query(ctx, request, done, b, &ask->id);
	if (rc)			/* the model says why */
		ask->id = 0;
	fy_generic_builder_destroy(gb);
}

static void browser_inspect(struct fyai_browser *b, char action)
{
	char *text;

	/* A client that has no arena asks for the card, and shows it when it
	 * comes. */
	if (fyai_uimodel_mirrored(fyai_browser_ctx(b)) &&
	    !b->rows[b->selected].foreign) {
		browser_render_ask(b, &b->details_ask, b->target, action, 0, 0,
				   browser_details_answered);
		return;
	}

	text = b->rows[b->selected].foreign && action == 'i' ?
		browser_foreign_capture(b, &b->rows[b->selected], 'i', 0, 0) :
		browser_capture(b, b->target, action, 0, 0);
	if (!text)
		return;
	free(b->details);
	b->details = text;
	b->offset = 0;
}

static enum fyai_sink_split browser_split(const struct fyai_browser *b)
{
	switch (b->preview_mode) {
	case 1: return FYAI_SINK_SPLIT_RIGHT;
	case 2: return FYAI_SINK_SPLIT_BOTTOM;
	case 3: return FYAI_SINK_SPLIT_AUTO;
	default: return FYAI_SINK_SPLIT_NONE;
	}
}

/* Rebuild the preview when the selection, the stored state, or the pane
 * geometry it was measured at changes. The renderer is fast; the recap walk
 * over stored turns is not free. */
static void browser_preview_update(struct fyai_browser *b, int cols, int rows)
{
	struct browser_row *row;
	char *name;

	if (browser_split(b) == FYAI_SINK_SPLIT_NONE || !b->count ||
	    b->selected >= b->count || !b->rows[b->selected].branch) {
		free(b->preview);
		b->preview = NULL;
		b->preview_branch[0] = '\0';
		return;
	}
	row = &b->rows[b->selected];
	name = row->name;
	/* A client that has no arena asks for the render of the end of the
	 * session, once for the geometry and the data that it is drawn at. */
	if (fyai_uimodel_mirrored(fyai_browser_ctx(b)) && !row->foreign) {
		if ((b->preview && !strcmp(b->preview_branch, name) &&
		     b->preview_rev == b->rev && b->preview_updated == row->updated &&
		     b->preview_cols == cols && b->preview_rows == rows) ||
		    (b->preview_ask.id && !strcmp(b->preview_ask.branch, name) &&
		     b->preview_ask.rev == b->rev && b->preview_ask.cols == cols &&
		     b->preview_ask.rows == rows))
			return;
		browser_render_ask(b, &b->preview_ask, name, 'p', cols, rows,
				   browser_preview_answered);
		return;
	}
	if (b->preview && !strcmp(b->preview_branch, name) &&
	    b->preview_generation == b->generation &&
	    b->preview_root.v == b->root.v && b->preview_rev == b->rev &&
	    b->preview_updated == row->updated &&
	    b->preview_cols == cols && b->preview_rows == rows)
		return;
	free(b->preview);
	b->preview = row->foreign ?
		browser_foreign_capture(b, row, 'p', cols, rows) :
		browser_capture(b, name, 'p', cols, rows);
	snprintf(b->preview_branch, sizeof(b->preview_branch), "%s", name);
	b->preview_generation = b->generation;
	b->preview_root = b->root;
	b->preview_rev = b->rev;
	b->preview_updated = row->updated;
	b->preview_cols = cols;
	b->preview_rows = rows;
}

/* Present the page and, when one is configured, the end of the selected
 * session beside it. */
static int browser_present(struct fyai_browser *b, const char *md,
			   const char *diagram, const char *selection,
			   int pan, size_t offset)
{
	struct fyai_sink_page page = {
		.markdown = md,
		.diagram = diagram,
		.diagram_selection = selection,
		.diagram_row = pan,
		.diagram_gap = b->resume,
		.offset = offset,
		.footer = b->resume ? browser_resume_footer : NULL,
		.footer_gap = b->resume,
		.split = browser_split(b),
		.extent = fyai_browser_ctx(b)->cfg->branch_preview_size,
	};
	enum fyai_sink_split split;
	int extent, cols, rows, rc;
	int preview_width = fyai_browser_ctx(b)->cfg->branch_preview_width;
	char *heading = NULL;
	bool color = markdown_color_enabled(fyai_browser_ctx(b)->cfg->color);

	if (preview_width > 0)
		page.aside_cols = preview_width;
	else if (preview_width < 0)
		page.extent = -preview_width;

	cols = fyai_ui_surface_granted_cols(fyai_browser_ctx(b), b->surface);
	rows = fyai_ui_surface_granted_rows(fyai_browser_ctx(b), b->surface);
	/* Ask for the geometry the sink will use, so the preview is rendered
	 * at the width it is placed at. The probe stands for the preview this
	 * pass is about to build. */
	page.aside = "?";
	extent = fyai_sink_page_extent(&page, rows, cols, &split);
	page.aside = NULL;
	if (split != FYAI_SINK_SPLIT_NONE)
		browser_preview_update(b,
			split == FYAI_SINK_SPLIT_BOTTOM ? cols : extent,
			split == FYAI_SINK_SPLIT_BOTTOM ? extent : rows);
	if (b->preview) {
		heading = browser_heading_text(b->preview_branch);
		page.aside = fy_sprintfa("%s%s%s · session end\n\n%s",
					 color ? FYAI_ANSI_BOLD : "",
					 heading ? heading : "",
					 color ? FYAI_ANSI_RESET : "",
					 b->preview);
		page.aside_rendered = true;
		page.aside_offset = FYAI_SINK_OFFSET_TAIL;
		free(heading);
	}
	/* Keep the drawing a move is answered against: the source presented
	 * and the width the sink renders it at. */
	free(b->diagram);
	b->diagram = diagram ? strdup(diagram) : NULL;
	if (b->diagram)
		b->diagram_cols = fyai_sink_page_cols(&page, rows, cols);
	else
		b->drawn_count = 0;
	rc = fyai_sink_page_split(fyai_browser_ctx(b)->out->sink, b->surface, &page);
	(void)fyai_ui_surface_cursor_visible(b->surface, false);
	return rc;
}

/* Append @text to @line as one word of a slash command. */
static void browser_word(struct fyai_buf *line, const char *text)
{
	const char *p;

	(void)fyai_buf_append_data(line, " \"", 2);
	for (p = text; *p; p++) {
		if (*p == '"' || *p == '\\')
			(void)fyai_buf_append_data(line, "\\", 1);
		(void)fyai_buf_append_data(line, p, 1);
	}
	(void)fyai_buf_append_data(line, "\"", 1);
}

/* The command of an action ended at the owner of the arena. */
static void browser_command_done(void *arg, fy_generic answer)
{
	struct fyai_browser *b = arg;
	struct fyai_ctx *ctx = fyai_browser_ctx(b);
	bool ok = !fy_is_mapping(fy_get(answer, "error", fy_invalid));
	char action = b->command_action;

	b->command = 0;
	if (ok) {
		free(b->details);
		b->details = NULL;
		/* The words of the browser of a process that has the arena. */
		switch (action) {
		case 'n': case 'N':
			(void)fyai_result(ctx, "created branch %s\n", b->target);
			if (action == 'N')
				(void)fyai_result(ctx, "switched to branch %s\n",
						  b->target);
			break;
		case 's':
			(void)fyai_result(ctx, "switched to branch %s\n", b->target);
			break;
		case 'r':
			(void)fyai_result(ctx, "renamed %s to %s\n", b->target,
					  b->reference);
			break;
		case 'd':
			(void)fyai_result(ctx, "deleted branch %s\n", b->target);
			break;
		}
	}
	/* The picker that chose a session has done its work. */
	if (ok && b->resume && (action == 's' || action == 'S')) {
		b->picked = true;
		fyai_browser_close(ctx);
		return;
	}
	browser_message(b, ok ? "Done." : "The operation failed; see the diagnostic.");
	/* The browser that took a branch has done its work. */
	if (ok && action == 'S') {
		fyai_browser_close(ctx);
		return;
	}
	browser_invalidate(b);
	browser_refresh(b);
	/* The output of the command is a pane of its own, which took the focus
	 * from the list: the list is what the user is working in. */
	fyai_workpane_set_focus(ctx->screen->workpane, b->surface);
	b->dirty = true;
	fyai_ui_wake(ctx);
}

/*
 * An action of the browser of a client that has no arena is a command of the
 * session, which the owner runs: the change is made where the arena is, and
 * its output is in the log. The tree is read again when it ends.
 */
static void browser_remote_action(struct fyai_browser *b, char action)
{
	struct fyai_buf line = { 0 };
	int rc = -1;

	if (b->command) {
		browser_message(b, "A change is still being made.");
		return;
	}
	switch (action) {
	case 's': case 'S':
		/* A session of another program is imported where the arena
		 * is, before it is resumed; the requests keep their order. */
		if (b->resume && b->selected < b->count &&
		    b->rows[b->selected].foreign) {
			struct fy_generic_builder *gb = fy_generic_builder_create(NULL);

			if (!gb ||
			    fyai_uimodel_intent(fyai_browser_ctx(b), "fyai_import",
				fy_mapping(gb, "path", b->rows[b->selected].path,
					   "source", (long long)b->rows[b->selected].source,
					   "title", b->rows[b->selected].title ?
						b->rows[b->selected].title : ""))) {
				fy_generic_builder_destroy(gb);
				browser_message(b, "The session could not be imported.");
				goto out;
			}
			fy_generic_builder_destroy(gb);
		}
		/*
		 * Live server sessions are attached by replacing this client
		 * process after UI exit instead of switching branches in place.
		 */
		if (b->resume && b->selected < b->count &&
		    b->rows[b->selected].live) {
			/* Startup picker (quit_on_cancel) has not attached to a
			 * real session yet; its worker is merely on HEAD. */
			if (!b->quit_on_cancel &&
			    !strcmp(b->target, fyai_ctx_branch(fyai_browser_ctx(b)))) {
				browser_message(b, "This client is on that session.");
				goto out;
			}
			fyai_browser_ctx(b)->cfg->attach_branch = strdup(b->target);
			if (!fyai_browser_ctx(b)->cfg->attach_branch) {
				browser_message(b, "The session could not be joined.");
				goto out;
			}
			b->picked = true;
			fyai_ui_quit_request(fyai_browser_ctx(b));
			goto out;
		}
		/* The picker selects a session for this invocation: HEAD
		 * stays where it is. */
		(void)fyai_buf_append_data(&line, b->resume ? "/resume" :
					   "/checkout", b->resume ? 7 : 9);
		browser_word(&line, b->target);
		break;
	case 'n': case 'N':
		/* Keep the browser open unless switching branches. */
		(void)fyai_buf_append_data(&line, action == 'N' ?
					   "/checkout -b" : "/branch new --stay",
					   action == 'N' ? 12 : 18);
		browser_word(&line, b->target);
		if (*b->input)
			browser_word(&line, b->input);
		break;
	case 'r':
		(void)fyai_buf_append_data(&line, "/branch rename", 14);
		browser_word(&line, b->target);
		browser_word(&line, b->reference);
		break;
	case 'K':
		/* Route kill to /session kill for server-hosted sessions. */
		if (b->selected < b->count && b->rows[b->selected].live)
			(void)fyai_buf_append_data(&line, "/session kill", 13);
		else
			(void)fyai_buf_append_data(&line, "/kill", 5);
		browser_word(&line, b->target);
		break;
	case 'd':
		(void)fyai_buf_append_data(&line, "/branch delete -f", 17);
		browser_word(&line, b->target);
		break;
	case 'e':
		(void)fyai_buf_append_data(&line, "/branch describe", 16);
		browser_word(&line, b->target);
		browser_word(&line, b->input);
		break;
	case 'x':
		(void)fyai_buf_append_data(&line, "/reset", 6);
		browser_word(&line, b->reference);
		break;
	default:
		browser_message(b, "A client with no arena cannot do this yet.");
		goto out;
	}
	b->command_action = action;
	rc = fyai_uimodel_command(fyai_browser_ctx(b), line.data, browser_command_done,
				  b, &b->command);
	if (rc)
		browser_message(b, "The command could not be sent.");
out:
	free(line.data);
}

void fyai_browser_step(struct fyai_ctx *ctx)
{
	struct fyai_browser *b = ctx->screen->browser;
	char action;
	int rc = 0;
	struct fyai_branch current;
	fy_generic root;

	if (!b || !b->pending)
		return;
	action = b->pending;
	b->pending = 0;
	if (strchr("itlc", action)) {
		browser_inspect(b, action);
		goto out;
	}
	if (action == 'z') {
		if (!fyai_tools_zoom(ctx, b->target))
			browser_message(b, "This branch has no live screen.");
		goto out;
	}
	if (action == 'A') {
		if (!fyai_agents_zoom(ctx, b->target, true))
			browser_message(b, "This branch has no reachable live owner.");
		goto out;
	}
	if (action == 'K' && fyai_uimodel_mirrored(ctx)) {
		browser_remote_action(b, action);
		goto out;
	}
	if (action == 'K') {
		/* Close server sessions via RPC instead of local agent kill. */
		if (b->selected < b->count && b->rows[b->selected].live) {
			if (fyai_remote_session_close(ctx, NULL, b->target, false, NULL))
				browser_message(b, "The session could not be ended.");
			else
				browser_refresh(b);
		} else if (fyai_agents_kill(ctx, b->target))
			browser_message(b, "This branch has no reachable live owner.");
		goto out;
	}
	/* The arena is the owner's: a change goes there as a command. */
	if (fyai_uimodel_mirrored(ctx)) {
		browser_remote_action(b, action);
		goto out;
	}
	if (fyai_ui_busy(ctx) || fyai_tools_active(ctx) || fyai_agents_attached(ctx)) {
		browser_message(b, "Branch changes require idle model and tool work.");
		goto out;
	}
	if (ctx->cfg->root_pinned) {
		browser_message(b, "The selected root is read-only.");
		goto out;
	}
	if (!fyai_ctx_transient_gb(ctx))
		goto out;
	root = fyai_branches_snapshot(ctx);
	if (fy_is_valid(root) && action != 's' && action != 'S') {
		/* A branch that is not in the published root reads as empty,
		 * which is the comparison this wants. */
		(void)fyai_branch_lookup(fy_get(root, "branches", fy_invalid),
			fyai_ctx_branch(ctx), &current);
		if (current.entry.v != ctx->bstate->prev.v) {
			browser_message(b, "The current branch changed in another invocation. Switch to it again before editing.");
			goto out;
		}
	}
	rc = fyai_branches_refresh(ctx);
	if (rc)
		goto report;
	switch (action) {
	case 's': case 'S':
		/* The picker selects a session for this invocation; the branch
		 * browser switches to a branch and takes HEAD with it. */
		if (b->rows[b->selected].foreign) {
				rc = fyai_foreign_import_view(ctx,
				b->rows[b->selected].path,
				b->rows[b->selected].source,
				b->rows[b->selected].title);
			if (rc)
				break;
			rc = fyai_branches_refresh(ctx);
			if (rc)
				break;
		}
		rc = fyai_session_branch_switch(ctx, b->target, false, b->resume);
		/* A session the picker selected is named by the header. */
		if (!rc && !b->resume)
			(void)fyai_result(ctx, "switched to branch %s\n",
					  b->target);
		if (!rc)
			b->picked = true;
		break;
	case 'n': case 'N':
		rc = fyai_branch_create(ctx, b->target, *b->input ? b->input : NULL,
				NULL, false);
		if (!rc)
			(void)fyai_result(ctx, "created branch %s\n", b->target);
		if (!rc && action == 'N')
			rc = fyai_session_branch_switch(ctx, b->target, false,
							b->resume);
		if (!rc && action == 'N' && !b->resume)
			(void)fyai_result(ctx, "switched to branch %s\n",
					  b->target);
		break;
	case 'r':
		rc = fyai_branch_rename(ctx, b->target, b->reference);
		if (!rc)
			(void)fyai_result(ctx, "renamed %s to %s\n", b->target,
					  b->reference);
		break;
	case 'd':
		rc = fyai_branch_delete(ctx, b->target, true);
		if (!rc)
			(void)fyai_result(ctx, "deleted branch %s\n",
					  b->target);
		break;
	case 'e': rc = fyai_branch_describe(ctx, b->target, b->input); break;
	case 'm': case 'b':
		rc = fyai_branch_join(ctx, b->target,
			action == 'm' ? FYAI_JOIN_MERGE : FYAI_JOIN_REBASE, false);
		break;
	case 'x':
		rc = fyai_branch_reset(ctx, b->reference);
		if (!rc)
			(void)fyai_result(ctx, "%s is now at %s; the previous "
					  "head is %s@{1}\n",
					  fyai_ctx_branch(ctx), b->reference,
					  fyai_ctx_branch(ctx));
		break;
	}
report:
	if (!rc) {
		free(b->details);
		b->details = NULL;
	}
	browser_message(b, rc ? "The operation failed; see the diagnostic." : "Done.");
	fyai_ui_diag_drain(ctx, "branch");
	fyai_session_banner_update(ctx);
	if (!rc && action == 'S') {
		fyai_browser_close(ctx);
		return;
	}
	if (!rc && (action == 'x' || action == 'm' || action == 'b'))
		fyai_ui_repaint(ctx);
	browser_invalidate(b);
	browser_refresh(b);
out:
	b->dirty = true;
	fyai_ui_wake(ctx);
}

void fyai_browser_config_changed(struct fyai_ctx *ctx)
{
	struct fyai_browser *b = ctx ? ctx->screen->browser : NULL;
	unsigned int view;

	if (!b)
		return;
	view = ctx->cfg->branch_view &&
		!strcmp(ctx->cfg->branch_view, "gitgraph") ? 1 : 0;
	if (view != b->configured_view)
		b->view = b->resume ? 0 : view;
	b->configured_view = view;
	view = browser_preview_mode(ctx->cfg->branch_preview);
	if (view != b->configured_preview)
		b->preview_mode = b->configured_preview = view;
	b->dirty = true;
	fyai_ui_wake(ctx);
}
