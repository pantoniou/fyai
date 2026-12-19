/* SPDX-License-Identifier: MIT */
/*
 * fyai_transcript_view.c - the transcript of a fullscreen page.
 *
 * The stored conversation is rendered through the display path of a view
 * context, as the branch browser renders its preview, so the view is not a
 * second transcript renderer. It is rendered one exchange at a time, and the
 * rows of an exchange are kept with its key and the width they were made at,
 * so a new turn renders only its exchange.
 */

#define FYAI_MODULE FYAIEM_DISPLAY

#include <limits.h>
#include <libfymd4c.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai_buf.h"
#include "fyai.h"
#include "fyai_uimodel.h"
#include "fyai_display.h"
#include "fyai_flow.h"
#include "fyai_markdown.h"
#include "fyai_sink.h"
#include "fyai_terminal.h"
#include "fyai_transcript_view.h"
#include "fyai_uitranscript.h"
#include "fyai_turn.h"

/*
 * The zero-width OSC 7733 marks of a row (see FYMD_RF_ROW_MARKS and the call
 * mark of the tool head): the mark that begins a block on the row and the one
 * that ends it. The view removes the marks from the text of the row.
 */
struct view_tag {
	char *begin;		/* "fence;LANG;H", "call;ID" */
	char *end;		/* "/fence;F" */
};

/* Rows: owned strings, without their newlines. */
struct view_rows {
	char **row;
	struct view_tag *tag;	/* a tag for each row, when any row has one */
	size_t count;
	size_t alloc;
};

#define VIEW_MARK_PREFIX "\033]7733;"
#define VIEW_MARK_PREFIX_LEN 7

/* One stored exchange at @width for @key: its @count rows, which @rows holds
 * when it is @rendered and a measure stands for when it is not. */
struct view_exchange {
	uintptr_t key;
	int width;
	size_t count;
	bool rendered;
	struct view_rows rows;
};

/* Live rows that a renderer made from the Markdown @md at @width: they are
 * made again at another width. @trim: blank rows at the end were dropped. */
struct view_source {
	size_t row;
	size_t count;
	int width;
	bool trim;
	char *md;
};

/* The rows of a call in flight, which its owner replaces as they change. */
struct view_block {
	uintptr_t key;
	struct view_rows rows;
};

struct fyai_transcript_view {
	struct view_exchange *exchange;
	size_t nexchanges;
	size_t stored;		/* the rows of every exchange */
	struct view_rows live;
	struct view_source *source;	/* in the order of their rows */
	size_t nsources;
	struct view_block *block;	/* in the order they opened */
	size_t nblocks;
	size_t block_rows;	/* the rows of every block */
	struct view_rows tail;
	size_t tail_final;	/* the first rows of the tail that no longer change */
	bool live_open;		/* the last live row did not end yet */
	size_t echo_rows;	/* the first live rows: the card of the line typed */
	int offset;		/* rows back from the end of the transcript */
	/*
	 * The rows from the first that the owner took out (the scrollback of a
	 * primary page). A render of the exchanges moves the mark with the
	 * rows it stands in.
	 */
	size_t sent;
	int height;		/* the rows of the last window */
	const char **window;
	size_t window_alloc;
	/* What the stored rows were brought up to. */
	bool rendered;
	fy_generic head;
	int width;
};

static void view_rows_clear(struct view_rows *r)
{
	size_t i;

	for (i = 0; i < r->count; i++) {
		free(r->row[i]);
		if (r->tag) {
			free(r->tag[i].begin);
			free(r->tag[i].end);
			r->tag[i].begin = r->tag[i].end = NULL;
		}
	}
	r->count = 0;
}

static void view_rows_free(struct view_rows *r)
{
	view_rows_clear(r);
	free(r->row);
	free(r->tag);
	r->row = NULL;
	r->tag = NULL;
	r->alloc = 0;
}

/*
 * Remove the marks from @text. *@cleanp is the allocated text without them.
 * The first mark that is not an end mark goes to *@beginp. An end mark before
 * any text goes to *@prev_endp and ends the previous row. *@onlyp is true when
 * @text holds nothing but marks. A mark is ESC ] 7733 ; CONTENT BEL.
 */
static int view_marks_take(const char *text, size_t len, char **cleanp,
			   char **beginp, char **prev_endp, bool *onlyp)
{
	char *clean, *content;
	const char *end;
	size_t n = 0, i = 0, cl;

	*beginp = *prev_endp = NULL;
	*onlyp = true;
	clean = malloc(len + 1);
	if (!clean)
		return -1;
	while (i < len) {
		if (len - i > VIEW_MARK_PREFIX_LEN &&
		    !memcmp(text + i, VIEW_MARK_PREFIX, VIEW_MARK_PREFIX_LEN) &&
		    (end = memchr(text + i, '\a', len - i))) {
			cl = (size_t)(end - (text + i + VIEW_MARK_PREFIX_LEN));
			content = strndup(text + i + VIEW_MARK_PREFIX_LEN, cl);
			if (!content) {
				free(clean);
				return -1;
			}
			if (*content == '/' && !n && !*prev_endp && *onlyp) {
				*prev_endp = content;
			} else if (*content != '/' && !*beginp) {
				*beginp = content;
			} else {
				free(content);
			}
			i = (size_t)(end - text) + 1;
			continue;
		}
		*onlyp = false;
		clean[n++] = text[i++];
	}
	clean[n] = '\0';
	*cleanp = clean;
	return 0;
}

static int view_rows_push_clean(struct view_rows *r, const char *text,
				size_t len, char *begin, char *prev_end)
{
	char **row;
	struct view_tag *tag;
	size_t alloc;

	if (r->count == r->alloc) {
		alloc = r->alloc ? r->alloc * 2 : 64;
		row = realloc(r->row, alloc * sizeof(*row));
		if (!row)
			goto fail;
		r->row = row;
		if (r->tag) {
			tag = realloc(r->tag, alloc * sizeof(*tag));
			if (!tag)
				goto fail;
			memset(tag + r->alloc, 0, (alloc - r->alloc) * sizeof(*tag));
			r->tag = tag;
		}
		r->alloc = alloc;
	}
	if ((begin || prev_end) && !r->tag) {
		r->tag = calloc(r->alloc, sizeof(*r->tag));
		if (!r->tag)
			goto fail;
	}
	r->row[r->count] = strndup(text, len);
	if (!r->row[r->count])
		goto fail;
	if (r->tag) {
		r->tag[r->count].begin = begin;
		r->tag[r->count].end = NULL;
		if (prev_end && r->count && !r->tag[r->count - 1].end)
			r->tag[r->count - 1].end = prev_end;
		else
			free(prev_end);
	}
	r->count++;
	return 0;
fail:
	free(begin);
	free(prev_end);
	return -1;
}

static int view_rows_push(struct view_rows *r, const char *text, size_t len)
{
	char *clean, *begin, *prev_end;
	bool only;
	int rc;

	if (!memmem(text, len, VIEW_MARK_PREFIX, VIEW_MARK_PREFIX_LEN))
		return view_rows_push_clean(r, text, len, NULL, NULL);
	if (view_marks_take(text, len, &clean, &begin, &prev_end, &only))
		return -1;
	rc = view_rows_push_clean(r, clean, strlen(clean), begin, prev_end);
	free(clean);
	return rc;
}

static int view_rows_extend_text(struct view_rows *r, const char *text,
				 size_t len);

/* Continue the last row with @len bytes of @text. */
static int view_rows_extend(struct view_rows *r, const char *text, size_t len)
{
	char *clean = NULL, *begin, *prev_end;
	bool only;
	int rc;

	if (!r->count)
		return view_rows_push(r, text, len);
	/* A row that continues the previous one keeps no marks. */
	if (memmem(text, len, VIEW_MARK_PREFIX, VIEW_MARK_PREFIX_LEN)) {
		if (view_marks_take(text, len, &clean, &begin, &prev_end, &only))
			return -1;
		free(begin);
		free(prev_end);
		text = clean;
		len = strlen(clean);
	}
	rc = view_rows_extend_text(r, text, len);
	free(clean);
	return rc;
}

static int view_rows_extend_text(struct view_rows *r, const char *text,
				 size_t len)
{
	char *row;
	size_t have;

	have = strlen(r->row[r->count - 1]);
	row = realloc(r->row[r->count - 1], have + len + 1);
	if (!row)
		return -1;
	memcpy(row + have, text, len);
	row[have + len] = '\0';
	r->row[r->count - 1] = row;
	return 0;
}

/*
 * Append the lines of @text to @r. The first line continues the last row when
 * *@openp; *@openp says whether the last line ended without a newline.
 * *@addedp receives the rows added.
 */
static int view_rows_append(struct view_rows *r, const char *text, size_t len,
			    bool *openp, size_t *addedp)
{
	const char *p = text, *end = text + len, *nl;
	char *clean, *begin, *prev_end;
	size_t n;
	bool only;
	int rc;

	*addedp = 0;
	while (p < end) {
		nl = memchr(p, '\n', (size_t)(end - p));
		n = nl ? (size_t)(nl - p) : (size_t)(end - p);
		if (!*openp && !nl && n &&
		    memmem(p, n, VIEW_MARK_PREFIX, VIEW_MARK_PREFIX_LEN)) {
			/* Marks alone at the end follow the last row: they end
			 * it and begin no row. */
			if (view_marks_take(p, n, &clean, &begin, &prev_end,
					    &only))
				return -1;
			free(clean);
			free(begin);
			if (only) {
				if (prev_end && r->count && !r->tag)
					r->tag = calloc(r->alloc,
							sizeof(*r->tag));
				if (prev_end && r->count && r->tag &&
				    !r->tag[r->count - 1].end) {
					r->tag[r->count - 1].end = prev_end;
					prev_end = NULL;
				}
				free(prev_end);
				*openp = false;
				break;
			}
			free(prev_end);
		}
		if (*openp) {
			rc = view_rows_extend(r, p, n);
		} else {
			rc = view_rows_push(r, p, n);
			if (!rc)
				(*addedp)++;
		}
		if (rc)
			return -1;
		*openp = !nl;
		p = nl ? nl + 1 : end;
	}
	return 0;
}

/* The rows of @text, which is one exchange. */
static int view_rows_parse(struct view_rows *r, const char *text, size_t len)
{
	size_t added;
	bool open = false;

	memset(r, 0, sizeof(*r));
	if (len && view_rows_append(r, text, len, &open, &added)) {
		view_rows_free(r);
		return -1;
	}
	return 0;
}

/* The rows after the stored rows: live rows, blocks, then the tail. */
static size_t view_after(const struct fyai_transcript_view *v)
{
	return v->live.count + v->block_rows + v->tail.count;
}

static void view_sources_clear(struct fyai_transcript_view *v)
{
	size_t i;

	for (i = 0; i < v->nsources; i++)
		free(v->source[i].md);
	free(v->source);
	v->source = NULL;
	v->nsources = 0;
}

/* Move the offset of a view scrolled back by @delta rows that arrived or
 * left below its top, so its top row stays. */
static void view_offset_shift(struct fyai_transcript_view *v, long long delta)
{
	long long offset;

	if (v->offset <= 0)
		return;
	offset = (long long)v->offset + delta;
	v->offset = offset > INT_MAX ? INT_MAX : offset < 0 ? 0 : (int)offset;
}

static void view_exchanges_free(struct view_exchange *x, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++)
		view_rows_free(&x[i].rows);
	free(x);
}

/* The stored row @index of @x: a row of an exchange only measured is blank. */
static const char *view_stored_row(const struct view_exchange *x, size_t n,
				   size_t index)
{
	size_t i;

	for (i = 0; i < n; i++) {
		if (index < x[i].count)
			return x[i].rendered && index < x[i].rows.count ?
			       x[i].rows.row[index] : "";
		index -= x[i].count;
	}
	return "";
}

/* The first stored row a region of @height rows shows, and how many it shows,
 * over @stored stored rows, @live live rows and @offset rows back. */
static void view_span(size_t stored, size_t live, int offset, int height,
		      size_t *firstp, size_t *shownp)
{
	size_t total = stored + live, shown, back;

	shown = height > 0 && total > (size_t)height ? (size_t)height : total;
	back = offset > 0 ? (size_t)offset : 0;
	if (back > total - shown)
		back = total - shown;
	*firstp = total - shown - back;
	*shownp = shown;
}

/* The bytes of the escape sequence at @p, which ends before @end. */
static size_t view_escape_len(const char *p, const char *end)
{
	const char *q;

	if (end - p < 2)
		return (size_t)(end - p);
	if (p[1] == '[') {
		for (q = p + 2; q < end; q++)
			if (*q >= 0x40 && *q <= 0x7e)
				return (size_t)(q + 1 - p);
		return (size_t)(end - p);
	}
	if (p[1] == ']') {
		for (q = p + 2; q < end; q++) {
			if (*q == '\a')
				return (size_t)(q + 1 - p);
			if (*q == '\x1b' && q + 1 < end && q[1] == '\\')
				return (size_t)(q + 2 - p);
		}
		return (size_t)(end - p);
	}
	return 2;
}

/*
 * Append to @t the text of @line that stands in the columns @from to @to,
 * inclusive. A mark that has no width goes with the character before it.
 */
static int view_line_columns(struct fyai_buf *t, const char *line, int from,
			     int to)
{
	const char *p = line, *end = line + strlen(line);
	unsigned int cp;
	size_t n;
	int col = 0, width;
	bool took = false;

	while (p < end) {
		if (*p == '\x1b') {
			p += view_escape_len(p, end);
			continue;
		}
		n = fymd_utf8_decode(p, (size_t)(end - p), &cp);
		if (!n)
			break;
		width = fymd_cp_width(cp);
		if (width == 0 ? took : (col >= from && col <= to)) {
			if (fyai_buf_append_data(t, p, n))
				return -1;
			took = true;
		} else if (width) {
			took = false;
		}
		col += width;
		p += n;
	}
	return 0;
}

char *fyai_transcript_view_copy(struct fyai_transcript_view *v, int height,
				int row0, int col0, int row1, int col1)
{
	struct fyai_buf t = {0};
	const char *const *window;
	const char *line;
	size_t start;
	int count = 0, row, swap;

	if (!v)
		return NULL;
	if (row1 < row0 || (row1 == row0 && col1 < col0)) {
		swap = row0; row0 = row1; row1 = swap;
		swap = col0; col0 = col1; col1 = swap;
	}
	window = fyai_transcript_view_window(v, height, &count);
	for (row = row0; row <= row1; row++) {
		if (row > row0 && fyai_buf_append_data(&t, "\n", 1))
			goto fail;
		start = t.len;
		line = window && row >= 0 && row < count ? window[row] : "";
		if (view_line_columns(&t, line, row == row0 ? col0 : 0,
				      row == row1 ? col1 : INT_MAX))
			goto fail;
		while (t.len > start && t.data[t.len - 1] == ' ') {
			t.len--;
			t.data[t.len] = '\0';
		}
	}
	if (!t.data)
		return strdup("");
	return t.data;
fail:
	fyai_buf_free(&t);
	return NULL;
}

/* Return the plain text of rows [@from, @to) of @rows, one line per row. */
static char *view_plain_rows(const struct view_rows *rows, size_t from,
			     size_t to)
{
	struct fyai_buf t = {0};
	size_t i, start, have, common = SIZE_MAX, lead, k;
	char *line, *p, *out, *w;

	/* Take the text of each row without its trailing blanks. */
	for (i = from; i < to; i++) {
		if (i > from && fyai_buf_append_data(&t, "\n", 1))
			goto fail;
		start = t.len;
		if (view_line_columns(&t, rows->row[i], 0, INT_MAX))
			goto fail;
		while (t.len > start && t.data[t.len - 1] == ' ')
			t.data[--t.len] = '\0';
	}
	if (!t.data)
		return strdup("");
	/* The blanks that start every row of text are the margin. */
	for (p = t.data; *p; ) {
		line = p;
		p = strchr(line, '\n');
		have = p ? (size_t)(p - line) : strlen(line);
		if (p)
			p++;
		else
			p = line + have;
		if (!have)
			continue;
		for (lead = 0; lead < have && line[lead] == ' '; lead++)
			;
		if (lead < common)
			common = lead;
	}
	if (common && common != SIZE_MAX) {
		out = w = t.data;
		for (p = t.data; *p; ) {
			line = p;
			p = strchr(line, '\n');
			have = p ? (size_t)(p - line) : strlen(line);
			k = have < common ? have : common;
			memmove(w, line + k, have - k);
			w += have - k;
			if (p) {
				*w++ = '\n';
				p++;
			} else {
				p = line + have;
			}
		}
		*w = '\0';
		return out;
	}
	return t.data;
fail:
	fyai_buf_free(&t);
	return NULL;
}

void fyai_view_mark_release(struct fyai_view_mark *mark)
{
	if (!mark)
		return;
	free(mark->arg);
	free(mark->text);
	memset(mark, 0, sizeof(*mark));
}

bool fyai_transcript_view_mark_at(struct fyai_transcript_view *v, int height,
				  int row, struct fyai_view_mark *mark)
{
	const struct view_rows *rows;
	const struct view_tag *tag;
	size_t first, n, in, e, last, from, to;
	const char *begin, *semi, *flags;

	memset(mark, 0, sizeof(*mark));
	if (!v || height < 1 || row < 0)
		return false;
	fyai_transcript_view_scroll(v, 0, height);
	view_span(v->stored, view_after(v), v->offset, height, &first, &n);
	if ((size_t)row >= n || first + (size_t)row >= v->stored)
		return false;
	in = first + (size_t)row;
	for (e = 0; e < v->nexchanges && in >= v->exchange[e].count; e++)
		in -= v->exchange[e].count;
	if (e >= v->nexchanges || !v->exchange[e].rendered)
		return false;
	rows = &v->exchange[e].rows;
	if (!rows->tag || in >= rows->count || !rows->tag[in].begin)
		return false;
	begin = rows->tag[in].begin;
	if (!strncmp(begin, "call;", 5)) {
		mark->arg = strdup(begin + 5);
		mark->kind = FYAI_VIEW_MARK_CALL;
		return mark->arg != NULL;
	}
	if (strncmp(begin, "fence;", 6))
		return false;
	/* fence;LANG;H: LANG ends at the last ';'. H marks a header row. */
	begin += 6;
	semi = strrchr(begin, ';');
	flags = semi ? semi + 1 : "-";
	mark->arg = semi ? strndup(begin, (size_t)(semi - begin)) : strdup(begin);
	if (!mark->arg)
		return false;
	/* The block ends on the row with the end mark. */
	last = in;
	while (last < rows->count && !rows->tag[last].end)
		last++;
	tag = &rows->tag[last < rows->count ? last : rows->count - 1];
	if (last >= rows->count)
		last = rows->count - 1;
	from = in + (*flags == 'h' ? 1 : 0);
	to = last + 1;
	if (tag->end && !strcmp(tag->end, "/fence;f") && to > from)
		to--;
	if (to < from)
		to = from;
	mark->text = view_plain_rows(rows, from, to);
	mark->kind = FYAI_VIEW_MARK_FENCE;
	if (!mark->text) {
		fyai_view_mark_release(mark);
		return false;
	}
	return true;
}

struct fyai_transcript_view *fyai_transcript_view_create(void)
{
	struct fyai_transcript_view *v = calloc(1, sizeof(*v));

	if (v)
		v->head = fy_invalid;
	return v;
}

void fyai_transcript_view_destroy(struct fyai_transcript_view *v)
{
	size_t i;

	if (!v)
		return;
	view_exchanges_free(v->exchange, v->nexchanges);
	view_rows_free(&v->live);
	view_sources_clear(v);
	for (i = 0; i < v->nblocks; i++)
		view_rows_free(&v->block[i].rows);
	free(v->block);
	view_rows_free(&v->tail);
	free(v->window);
	free(v);
}

size_t fyai_transcript_view_rows(const struct fyai_transcript_view *v)
{
	return v ? v->stored + view_after(v) : 0;
}

bool fyai_transcript_view_at_end(const struct fyai_transcript_view *v)
{
	return !v || v->offset == 0;
}

int fyai_transcript_view_set_stored(struct fyai_transcript_view *v,
				    const char *text, size_t len)
{
	struct view_exchange *x;

	if (!v || (!text && len))
		return -1;
	x = calloc(1, sizeof(*x));
	if (!x)
		return -1;
	if (view_rows_parse(&x->rows, text, len)) {
		free(x);
		return -1;
	}
	x->count = x->rows.count;
	x->rendered = true;
	view_exchanges_free(v->exchange, v->nexchanges);
	v->exchange = x;
	v->nexchanges = 1;
	v->stored = x->count;
	return 0;
}

/* The index of the row at the top of the view, when it is scrolled back. */
static bool view_top(const struct fyai_transcript_view *v, int height,
		     size_t *topp)
{
	size_t first, shown;

	if (v->offset <= 0 || height < 1)
		return false;
	view_span(v->stored, view_after(v), v->offset,
		  height, &first, &shown);
	*topp = first;
	return true;
}

/*
 * The offset that puts row @row of exchange @at of @x at the top of a region of
 * @height rows, over @live live rows.
 */
static int view_anchor_offset(const struct view_exchange *x, size_t n,
			      size_t at, size_t row, size_t live, int height)
{
	size_t stored = 0, start = 0, first, shown, top, i;

	for (i = 0; i < n; i++) {
		if (i < at)
			start += x[i].count;
		stored += x[i].count;
	}
	if (at < n && row >= x[at].count)
		row = x[at].count ? x[at].count - 1 : 0;
	top = start + row;
	view_span(stored, live, 0, height, &first, &shown);
	return first > top ? (int)(first - top) : 0;
}

/* Render @x, which exchange @index is, in place of its measure. */
static int view_render_one(struct view_exchange *x, size_t index, int width,
			   fyai_transcript_view_render_fn render, void *user)
{
	char *text = NULL;
	size_t len = 0;
	int rc;

	rc = render(user, index, width, &text, &len);
	if (!rc)
		rc = view_rows_parse(&x->rows, text ? text : "", text ? len : 0);
	free(text);
	if (rc)
		return -1;
	x->count = x->rows.count;
	x->rendered = true;
	return 0;
}

bool fyai_transcript_view_needs_render(const struct fyai_transcript_view *v,
				       int height)
{
	size_t first, shown, start = 0, i;

	if (!v || height < 1)
		return false;
	view_span(v->stored, view_after(v), v->offset,
		  height, &first, &shown);
	for (i = 0; i < v->nexchanges && start < first + shown; i++) {
		if (!v->exchange[i].rendered && start + v->exchange[i].count > first)
			return true;
		start += v->exchange[i].count;
	}
	return false;
}

/*
 * Where the sent mark of @v stands among the @count exchanges @next of
 * @stored rows that replace those of @v: in the same exchange, as many rows
 * into it as it can hold, or past the stored rows by as much as before.
 */
static size_t view_sent_moved(const struct fyai_transcript_view *v,
			      const struct view_exchange *next, size_t count,
			      size_t stored)
{
	size_t e, j, at, in, before;

	if (v->sent >= v->stored)
		return stored + (v->sent - v->stored);
	for (e = 0, in = v->sent; e < v->nexchanges &&
	     in >= v->exchange[e].count; e++)
		in -= v->exchange[e].count;
	if (e >= v->nexchanges)
		return v->sent < stored ? v->sent : stored;
	for (j = 0, before = 0; j < count; j++) {
		if (next[j].key == v->exchange[e].key) {
			at = in < next[j].count ? in : next[j].count;
			return before + at;
		}
		before += next[j].count;
	}
	return v->sent < stored ? v->sent : stored;
}

int fyai_transcript_view_update(struct fyai_transcript_view *v, int width,
				int height, const uintptr_t *keys,
				size_t count,
				fyai_transcript_view_render_fn render,
				fyai_transcript_view_measure_fn measure,
				void *user)
{
	struct view_exchange *next = NULL, *old, *x;
	size_t i, j, k, hint = 0, top = 0, stored, start, first, shown;
	size_t anchor_at = SIZE_MAX;
	uintptr_t anchor_key = 0;
	size_t anchor_row = 0;
	bool anchored = false, again;
	int offset = v ? v->offset : 0, pass;

	if (!v || (count && (!keys || !render)))
		return -1;
	if (height < 1)
		height = v->height;
	/* The row at the top of a view scrolled back: its exchange and row. */
	if (view_top(v, height, &top) && top < v->stored) {
		for (i = 0; i < v->nexchanges; i++) {
			if (top < v->exchange[i].count) {
				anchor_key = v->exchange[i].key;
				anchor_row = top;
				anchored = true;
				break;
			}
			top -= v->exchange[i].count;
		}
	}
	if (count) {
		next = calloc(count, sizeof(*next));
		if (!next)
			return -1;
	}
	for (i = 0; i < count; i++) {
		next[i].key = keys[i];
		next[i].width = width;
		/* An exchange that did not change keeps its rows or its
		 * measure: they are most often where they were. */
		old = NULL;
		for (j = 0; j < v->nexchanges; j++) {
			x = &v->exchange[(hint + j) % v->nexchanges];
			if (x->key == keys[i] && x->width == width &&
			    x->count != SIZE_MAX) {
				old = x;
				hint = (hint + j + 1) % v->nexchanges;
				break;
			}
		}
		if (old) {
			next[i].rows = old->rows;
			next[i].count = old->count;
			next[i].rendered = old->rendered;
			memset(&old->rows, 0, sizeof(old->rows));
			old->count = SIZE_MAX;	/* taken */
			continue;
		}
		if (measure) {
			next[i].count = measure(user, i, width);
			continue;
		}
		if (view_render_one(&next[i], i, width, render, user))
			goto fail;
	}
	stored = 0;
	for (i = 0; i < count; i++)
		stored += next[i].count;
	/* The view goes back to the row it showed at its top. */
	for (i = 0; anchored && i < count; i++)
		if (next[i].key == anchor_key) {
			anchor_at = i;
			break;
		}
	if (anchor_at != SIZE_MAX)
		offset = view_anchor_offset(next, count, anchor_at, anchor_row,
					    view_after(v), height);
	/* Render what the region shows. A render can change the rows of an
	 * exchange from its measure, and so what the region shows. */
	for (pass = 0; measure && height > 0 && pass < 4; pass++) {
		view_span(stored, view_after(v), offset,
			  height, &first, &shown);
		again = false;
		for (i = 0, start = 0; i < count && start < first + shown; i++) {
			if (!next[i].rendered && start + next[i].count > first) {
				stored -= next[i].count;
				if (view_render_one(&next[i], i, width, render,
						    user))
					goto fail;
				stored += next[i].count;
				again = true;
			}
			start += next[i].count;
		}
		if (!again)
			break;
		/* A render that changed the rows of an exchange moved the row
		 * the view keeps at its top. */
		if (anchor_at != SIZE_MAX)
			offset = view_anchor_offset(next, count, anchor_at,
						    anchor_row,
						    view_after(v),
						    height);
	}
	view_exchanges_free(v->exchange, v->nexchanges);
	v->exchange = next;
	v->nexchanges = count;
	v->stored = stored;
	v->width = width;
	v->height = height;
	v->offset = offset;
	v->sent = view_sent_moved(v, next, count, stored);
	return 0;

fail:
	/* The kept rows go back where they came from. */
	for (j = 0; j < count; j++)
		for (k = 0; k < v->nexchanges; k++)
			if (v->exchange[k].count == SIZE_MAX &&
			    v->exchange[k].key == next[j].key &&
			    v->exchange[k].width == width) {
				v->exchange[k].rows = next[j].rows;
				v->exchange[k].count = next[j].count;
				v->exchange[k].rendered = next[j].rendered;
				memset(&next[j].rows, 0, sizeof(next[j].rows));
				break;
			}
	view_exchanges_free(next, count);
	return -1;
}

int fyai_transcript_view_replace_live(struct fyai_transcript_view *v,
				      int width, int height,
				      const uintptr_t *keys, size_t count,
				      fyai_transcript_view_render_fn render,
				      fyai_transcript_view_measure_fn measure,
				      void *user)
{
	size_t unsent = 0;
	bool live_sent;
	int rc;

	if (!v)
		return -1;
	/* The stored exchanges end with the rows that the live rows were: the
	 * rows not sent are counted back from that end. */
	live_sent = v->sent > v->stored;
	if (live_sent)
		unsent = v->stored + v->live.count - v->sent;
	fyai_transcript_view_clear_live(v);
	rc = 0;
	if (fyai_transcript_view_needs_render(v, height))
		rc = fyai_transcript_view_update(v, width, height, keys, count,
						 render, measure, user);
	if (!rc && live_sent)
		v->sent = v->stored > unsent ? v->stored - unsent : 0;
	return rc;
}

int fyai_transcript_view_append_live(struct fyai_transcript_view *v,
				     const char *text, size_t len)
{
	size_t added = 0;
	int rc;

	if (!v || (!text && len))
		return -1;
	if (!len)
		return 0;
	rc = view_rows_append(&v->live, text, len, &v->live_open, &added);
	/* A view scrolled back keeps its top row as rows arrive. */
	if (v->offset > 0 && added <= (size_t)(INT_MAX - v->offset))
		v->offset += (int)added;
	return rc;
}

size_t fyai_transcript_view_live_mark(const struct fyai_transcript_view *v)
{
	return v && !v->live_open ? v->live.count : SIZE_MAX;
}

int fyai_transcript_view_source_live(struct fyai_transcript_view *v,
				     size_t mark, const char *md, int width,
				     bool trim)
{
	struct view_source *source;
	size_t from;

	if (!v || !md)
		return -1;
	from = v->nsources ? v->source[v->nsources - 1].row +
			     v->source[v->nsources - 1].count : 0;
	/* Only whole rows that no other source holds are made again. */
	if (mark == SIZE_MAX || mark < from || mark >= v->live.count ||
	    v->live_open || width < 1)
		return 0;
	source = realloc(v->source, (v->nsources + 1) * sizeof(*source));
	if (!source)
		return -1;
	v->source = source;
	source = &v->source[v->nsources];
	source->md = strdup(md);
	if (!source->md)
		return -1;
	source->row = mark;
	source->count = v->live.count - mark;
	source->width = width;
	source->trim = trim;
	v->nsources++;
	return 0;
}

size_t fyai_transcript_view_live_sourced(const struct fyai_transcript_view *v)
{
	size_t i, rows = 0;

	for (i = 0; v && i < v->nsources; i++)
		rows += v->source[i].count;
	return rows;
}

void fyai_transcript_view_clear_live(struct fyai_transcript_view *v)
{
	if (!v)
		return;
	view_rows_clear(&v->live);
	view_sources_clear(v);
	v->echo_rows = 0;
	v->live_open = false;
	if (v->sent > v->stored)
		v->sent = v->stored;
}

void fyai_transcript_view_echo_mark(struct fyai_transcript_view *v)
{
	if (v && !v->live_open)
		v->echo_rows = v->live.count;
}

/*
 * Take the rows of the echoed card out of the live rows: the exchange of the
 * stored line draws the card, made for the width of the view.
 */
static void view_echo_drop(struct fyai_transcript_view *v)
{
	size_t n = v->echo_rows, i;

	v->echo_rows = 0;
	if (!n || n > v->live.count || v->live_open)
		return;
	for (i = 0; i < v->nsources; i++)
		if (v->source[i].row < n)
			return;
	for (i = 0; i < n; i++)
		free(v->live.row[i]);
	memmove(v->live.row, v->live.row + n,
		(v->live.count - n) * sizeof(*v->live.row));
	v->live.count -= n;
	for (i = 0; i < v->nsources; i++)
		v->source[i].row -= n;
	if (v->sent > v->stored)
		v->sent -= v->sent - v->stored < n ? v->sent - v->stored : n;
}

int fyai_transcript_view_set_tail(struct fyai_transcript_view *v,
				  const char *text, size_t len)
{
	struct view_rows next;
	size_t old;

	if (!v || (!text && len) || view_rows_parse(&next, text ? text : "", len))
		return -1;
	old = v->tail.count;
	view_rows_free(&v->tail);
	v->tail = next;
	v->tail_final = 0;
	view_offset_shift(v, (long long)v->tail.count - (long long)old);
	return 0;
}

void fyai_transcript_view_scroll(struct fyai_transcript_view *v, int delta,
				 int height)
{
	size_t total;
	long long offset, max;

	if (!v)
		return;
	total = fyai_transcript_view_rows(v);
	max = height > 0 && total > (size_t)height ? (long long)total - height : 0;
	offset = (long long)v->offset + delta;
	if (offset > max)
		offset = max;
	if (offset < 0)
		offset = 0;
	v->offset = (int)offset;
}

/* Row @index of the blocks and the tail. */
static const char *view_after_row(const struct fyai_transcript_view *v,
				  size_t index)
{
	size_t i;

	for (i = 0; i < v->nblocks; i++) {
		if (index < v->block[i].rows.count)
			return v->block[i].rows.row[index];
		index -= v->block[i].rows.count;
	}
	return index < v->tail.count ? v->tail.row[index] : "";
}

int fyai_transcript_view_block_set(struct fyai_transcript_view *v,
				   uintptr_t key, const char *text, size_t len)
{
	struct view_block *block;
	struct view_rows next;
	size_t i, old = 0;

	if (!v || (!text && len) || view_rows_parse(&next, text ? text : "", len))
		return -1;
	for (i = 0; i < v->nblocks && v->block[i].key != key; i++)
		;
	if (i == v->nblocks) {
		block = realloc(v->block, (v->nblocks + 1) * sizeof(*block));
		if (!block) {
			view_rows_free(&next);
			return -1;
		}
		v->block = block;
		memset(&v->block[i], 0, sizeof(v->block[i]));
		v->block[i].key = key;
		v->nblocks++;
	}
	old = v->block[i].rows.count;
	view_rows_free(&v->block[i].rows);
	v->block[i].rows = next;
	v->block_rows = v->block_rows - old + next.count;
	view_offset_shift(v, (long long)next.count - (long long)old);
	return 0;
}

void fyai_transcript_view_block_drop(struct fyai_transcript_view *v,
				     uintptr_t key)
{
	size_t i, count;

	if (!v)
		return;
	for (i = 0; i < v->nblocks && v->block[i].key != key; i++)
		;
	if (i == v->nblocks)
		return;
	count = v->block[i].rows.count;
	view_rows_free(&v->block[i].rows);
	memmove(&v->block[i], &v->block[i + 1],
		(v->nblocks - i - 1) * sizeof(v->block[i]));
	v->nblocks--;
	v->block_rows -= count;
	view_offset_shift(v, -(long long)count);
}

bool fyai_transcript_view_has_block(const struct fyai_transcript_view *v,
				    uintptr_t key)
{
	return fyai_transcript_view_block_index(v, key) >= 0;
}

int fyai_transcript_view_block_index(const struct fyai_transcript_view *v,
				     uintptr_t key)
{
	size_t i;

	for (i = 0; v && i < v->nblocks; i++)
		if (v->block[i].key == key)
			return i > INT_MAX ? -1 : (int)i;
	return -1;
}

bool fyai_transcript_view_block_top(struct fyai_transcript_view *v,
				    uintptr_t key, int height, int *rowp)
{
	size_t start, first, shown, i;

	if (!v || height < 1)
		return false;
	start = v->stored + v->live.count;
	for (i = 0; i < v->nblocks && v->block[i].key != key; i++)
		start += v->block[i].rows.count;
	if (i == v->nblocks)
		return false;
	view_span(v->stored, view_after(v), v->offset, height, &first, &shown);
	*rowp = (int)((long long)start - (long long)first);
	return true;
}

void fyai_transcript_view_show_block(struct fyai_transcript_view *v,
				     uintptr_t key, int height)
{
	size_t start, count, total, i;
	long long top, offset;

	if (!v || height < 1)
		return;
	start = v->stored + v->live.count;
	for (i = 0; i < v->nblocks && v->block[i].key != key; i++)
		start += v->block[i].rows.count;
	if (i == v->nblocks)
		return;
	count = v->block[i].rows.count;
	total = fyai_transcript_view_rows(v);
	/* The rows shown start at total - height - offset. */
	top = (long long)total - height - v->offset;
	if (top < 0)
		top = 0;
	if ((long long)start >= top &&
	    (long long)(start + count) <= top + height)
		return;
	/* A block taller than the region shows its last rows. */
	if (count > (size_t)height)
		start += count - (size_t)height;
	else if ((long long)start > top)
		/* A block below the region ends at its last row. */
		start = start + count < (size_t)height ? 0 :
			start + count - (size_t)height;
	offset = (long long)total - height - (long long)start;
	v->offset = offset < 0 ? 0 : offset > INT_MAX ? INT_MAX : (int)offset;
	fyai_transcript_view_scroll(v, 0, height);
}

size_t fyai_transcript_view_sent(const struct fyai_transcript_view *v)
{
	return v ? v->sent : 0;
}

void fyai_transcript_view_set_sent(struct fyai_transcript_view *v, size_t rows)
{
	if (v)
		v->sent = rows;
}

void fyai_transcript_view_set_tail_final(struct fyai_transcript_view *v,
					 size_t rows)
{
	if (v)
		v->tail_final = rows < v->tail.count ? rows : v->tail.count;
}

size_t fyai_transcript_view_final_rows(const struct fyai_transcript_view *v)
{
	if (!v)
		return 0;
	/* The final rows of the tail follow the presented rows only when no
	 * block stands between them and no presented row is still open. */
	if (!v->nblocks && !v->live_open)
		return v->stored + v->live.count + v->tail_final;
	return v->stored + v->live.count;
}

const char *fyai_transcript_view_row(const struct fyai_transcript_view *v,
				     size_t index)
{
	if (!v)
		return "";
	if (index >= v->stored + v->live.count)
		return view_after_row(v, index - v->stored - v->live.count);
	if (index >= v->stored)
		return v->live.row[index - v->stored];
	return view_stored_row(v->exchange, v->nexchanges, index);
}

const char *const *fyai_transcript_view_window(struct fyai_transcript_view *v,
					       int height, int *countp)
{
	const char **window;
	size_t first, n, i, e, in;

	if (countp)
		*countp = 0;
	if (!v || height < 1)
		return NULL;
	v->height = height;
	/* The rows that arrived may have left an offset past the start. */
	fyai_transcript_view_scroll(v, 0, height);
	view_span(v->stored, view_after(v), v->offset,
		  height, &first, &n);
	if ((size_t)height > v->window_alloc) {
		window = realloc(v->window, (size_t)height * sizeof(*window));
		if (!window)
			return NULL;
		v->window = window;
		v->window_alloc = (size_t)height;
	}
	/* Walk the exchanges once to the first row, then row by row. */
	e = 0;
	in = first;
	while (e < v->nexchanges && in >= v->exchange[e].count) {
		in -= v->exchange[e].count;
		e++;
	}
	for (i = 0; i < n; i++) {
		if (first + i >= v->stored + v->live.count) {
			v->window[i] = view_after_row(v, first + i - v->stored -
						      v->live.count);
			continue;
		}
		if (first + i >= v->stored) {
			v->window[i] = v->live.row[first + i - v->stored];
			continue;
		}
		while (e < v->nexchanges && in >= v->exchange[e].count) {
			in = 0;
			e++;
		}
		if (e >= v->nexchanges) {
			v->window[i] = view_stored_row(v->exchange,
						       v->nexchanges, first + i);
			continue;
		}
		v->window[i] = v->exchange[e].rendered &&
			       in < v->exchange[e].rows.count ?
			       v->exchange[e].rows.row[in] : "";
		in++;
	}
	if (countp)
		*countp = (int)n;
	return (const char *const *)v->window;
}

/* What the render and the measure of one stored exchange need. */
struct view_render {
	struct fyai_ctx *ctx;
	struct fyai_turn_stack *stack;
	size_t *starts;
	struct fymd_renderer *measurer;	/* made on the first measure */
	int measurer_width;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *view_render_ctx(const struct view_render *o)
{
	return o->ctx;
}

static size_t view_measure_exchange(void *user, size_t index, int width)
{
	struct view_render *r = user;

	if (r->measurer && r->measurer_width != width) {
		fymd_renderer_destroy(r->measurer);
		r->measurer = NULL;
	}
	if (!r->measurer) {
		r->measurer = markdown_measurer_create(view_render_ctx(r)->cfg,
						       (size_t)width);
		r->measurer_width = width;
	}
	/* Without a measurer the exchange takes a row until it renders. */
	if (!r->measurer)
		return 1;
	return fyai_display_turn_range_rows(view_render_ctx(r), r->measurer, r->stack,
					    r->starts[index],
					    r->starts[index + 1]);
}

static int view_render_exchange(void *user, size_t index, int width,
				char **textp, size_t *lenp)
{
	struct fy_generic_builder_cfg gbcfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct view_render *r = user;
	struct fyai_ctx *ctx = view_render_ctx(r);
	struct fy_generic_builder *gb;
	struct fyai_ctx view;
	struct fyai_cfg cfg;
	struct fyai_transient transient;
	struct fyai_view_own own;
	FILE *fp = NULL;
	int rc = -1;

	*textp = NULL;
	*lenp = 0;
	view = *ctx;
	fyai_cfg_copy_muted(&cfg, ctx->cfg);
	gb = fy_generic_builder_create(&gbcfg);
	fyai_error_check(ctx, gb, out, "cannot build the transcript view");
	view.cfg = &cfg;
	fyai_uimodel_view_detach(&view, &own);
	view.out->display_output = NULL;
	view.screen->browser = NULL;
	fyai_transient_init(&transient);
	transient.gb = gb;
	view.transient = &transient;
	cfg.render_width = width;
	cfg.row_marks = true;
	fp = open_memstream(textp, lenp);
	fyai_error_check(ctx, fp, out, "cannot render the transcript view");
	view.out->sink = fyai_sink_create_render(&view, fp);
	fyai_error_check(ctx, view.out->sink, out,
			 "cannot render the transcript view");
	/* An exchange after another is separated from it as a replay
	 * separates them. */
	if (index)
		fyai_flow_emitted(fyai_sink_flow(view.out->sink), FYAI_FLOW_PROSE,
				  true);
	if (fyai_display_turn_range(&view, r->stack, r->starts[index],
				    r->starts[index + 1], index > 0))
		fyai_warning(ctx, "the transcript view is incomplete");
	fyai_sink_destroy(view.out->sink);
	rc = 0;
out:
	/* The memstream must be closed before *@textp names its bytes. */
	if (fp && fclose(fp)) {
		fyai_warning(ctx, "the transcript view was not completed");
		rc = -1;
	}
	if (rc) {
		free(*textp);
		*textp = NULL;
		*lenp = 0;
	}
	if (gb)
		fy_generic_builder_destroy(gb);
	return rc;
}

/* The blank rows that end the stored rows. A row not rendered ends the count. */
static unsigned view_tail_blank_rows(const struct fyai_transcript_view *v)
{
	const struct view_exchange *x;
	unsigned rows = 0;
	size_t i, k;

	for (i = v->nexchanges; i > 0; i--) {
		x = &v->exchange[i - 1];
		if (!x->rendered)
			return rows;
		for (k = x->rows.count; k > 0; k--) {
			if (terminal_trim_blank_rows(x->rows.row[k - 1],
						     strlen(x->rows.row[k - 1])))
				return rows;
			rows++;
		}
	}
	return rows;
}

void fyai_transcript_view_invalidate(struct fyai_transcript_view *v)
{
	size_t i;

	if (!v)
		return;
	/* No render is at a width of -1, so every exchange is made again. */
	for (i = 0; i < v->nexchanges; i++)
		v->exchange[i].width = -1;
	for (i = 0; i < v->nsources; i++)
		v->source[i].width = -1;
	v->rendered = false;
}

/* The rows of @md at @width, as its renderer made them. */
static int view_render_md(struct fyai_ctx *ctx, const char *md, int width,
			  bool trim, struct view_rows *rows)
{
	struct fyai_cfg cfg;
	char *text = NULL;
	size_t len = 0;
	FILE *fp;
	int rc;

	memset(rows, 0, sizeof(*rows));
	fyai_cfg_copy_muted(&cfg, ctx->cfg);
	cfg.render_width = width;
	fp = open_memstream(&text, &len);
	if (!fp)
		return -1;
	if (fyai_fprint_markdown(fp, md, &cfg, 0))
		fputs(md, fp);
	rc = fclose(fp);
	if (!rc && trim)
		len = terminal_trim_blank_rows(text, len);
	if (!rc)
		rc = view_rows_parse(rows, text, len);
	free(text);
	return rc ? -1 : 0;
}

/*
 * Make the live rows that have a source again at @width. Rows the owner took
 * out stay as they are: the scrollback has them.
 */
static int view_live_reflow(struct fyai_ctx *ctx,
			    struct fyai_transcript_view *v, int width)
{
	struct view_source *src;
	struct view_rows rows;
	char **row;
	size_t i, j, count, keep;
	long long delta;

	for (i = 0; i < v->nsources; i++) {
		src = &v->source[i];
		if (src->width == width)
			continue;
		if (v->stored + src->row < v->sent)
			continue;
		if (view_render_md(ctx, src->md, width, src->trim, &rows))
			return -1;
		/* The rows of the source go, and the new rows stand there. */
		count = v->live.count - src->count + rows.count;
		row = malloc((count ? count : 1) * sizeof(*row));
		if (!row) {
			view_rows_free(&rows);
			return -1;
		}
		memcpy(row, v->live.row, src->row * sizeof(*row));
		memcpy(row + src->row, rows.row, rows.count * sizeof(*row));
		keep = v->live.count - src->row - src->count;
		memcpy(row + src->row + rows.count,
		       v->live.row + src->row + src->count, keep * sizeof(*row));
		for (j = 0; j < src->count; j++)
			free(v->live.row[src->row + j]);
		free(v->live.row);
		free(rows.row);
		v->live.row = row;
		v->live.alloc = count ? count : 1;
		v->live.count = count;
		delta = (long long)rows.count - (long long)src->count;
		for (j = i + 1; j < v->nsources; j++)
			v->source[j].row = (size_t)((long long)v->source[j].row +
						    delta);
		src->count = rows.count;
		src->width = width;
	}
	return 0;
}

int fyai_transcript_view_refresh(struct fyai_ctx *ctx,
				 struct fyai_transcript_view *v, int width,
				 int height)
{
	struct fyai_turn_stack stack;
	struct fyai_flow *flow;
	struct view_render r;
	size_t *starts = NULL;
	uintptr_t *keys = NULL;
	size_t count, exchanges = 0, i;
	bool head_changed, in_flight, user = false;
	int rc = -1;

	if (!ctx || !v || width < 1)
		return 0;
	memset(&stack, 0, sizeof(stack));
	head_changed = !v->rendered || v->head.v != ctx->turn->last_message.v;
	/*
	 * A head stored while a document is live, or while a client command
	 * waits for its stored turn, does not contain the rows of that
	 * document or command: a client receives worker turns after presenting
	 * them. Keep existing exchanges and live rows until the live document
	 * ends and all pending commands are stored, and the turns that hold
	 * the document are stored.
	 */
	in_flight = head_changed && fy_is_valid(v->head) &&
		    (fyai_uitranscript_live(ctx) ||
		     fyai_uistores_commands_in_flight(ctx) ||
		     fyai_uistores_stored_awaited(ctx));
	rc = view_live_reflow(ctx, v, width);
	fyai_error_check(ctx, !rc, out,
			 "cannot make the live rows at the width of the view");
	/* A region scrolled onto an exchange that is only measured renders
	 * it. */
	if ((!head_changed || in_flight) && v->width == width &&
	    !fyai_transcript_view_needs_render(v, height))
		return 0;
	rc = fyai_turn_stack_init(&stack, ctx->turn->last_message, fy_invalid);
	fyai_error_check(ctx, !rc, out, "could not read the conversation");
	rc = -1;
	count = stack.count;
	starts = calloc(count + 1, sizeof(*starts));
	keys = calloc(count + 1, sizeof(*keys));
	fyai_error_check(ctx, starts && keys, out,
			 "cannot list the exchanges of the transcript view");
	for (i = 0; i < count; i++)
		if (fyai_turn_has_user_message(stack.items[i])) {
			starts[exchanges++] = i;
			user = true;
		}
	/* Include leading turns in the first exchange; if there are no user
	 * messages, treat all turns as a single exchange. */
	if (exchanges)
		starts[0] = 0;
	else if (count)
		starts[exchanges++] = 0;
	starts[exchanges] = count;
	/*
	 * The first exchange of a session takes the line of the live turn in,
	 * and so draws its card at the new width. The live rows hold the same
	 * card, made for the old one: they let it go.
	 */
	if (in_flight && user && exchanges <= v->nexchanges)
		view_echo_drop(v);
	/* The exchanges the view shows lead the head. */
	if (in_flight && exchanges > v->nexchanges)
		exchanges = v->nexchanges;
	/* An exchange is the turns it stored: its last turn names it. */
	for (i = 0; i < exchanges; i++)
		keys[i] = (uintptr_t)stack.items[starts[i + 1] - 1].v;
	r.ctx = ctx;
	r.stack = &stack;
	r.starts = starts;
	r.measurer = NULL;
	r.measurer_width = 0;
	rc = fyai_transcript_view_update(v, width, height, keys, exchanges,
					 view_render_exchange,
					 view_measure_exchange, &r);
	fymd_renderer_destroy(r.measurer);
	fyai_error_check(ctx, !rc, out,
			 "cannot keep the rows of the transcript view");
	/*
	 * The stored exchanges replace the live rows. The medium now ends as
	 * they do, and the separation before the next unit is counted from
	 * there.
	 */
	if (head_changed && !in_flight) {
		r.measurer = NULL;
		r.measurer_width = 0;
		rc = fyai_transcript_view_replace_live(v, width, height, keys,
						       exchanges,
						       view_render_exchange,
						       view_measure_exchange,
						       &r);
		fymd_renderer_destroy(r.measurer);
		fyai_error_check(ctx, !rc, out,
				 "cannot keep the rows of the transcript view");
		flow = fyai_sink_flow(ctx->out->sink);
		if (flow) {
			flow->at_line_start = true;
			fyai_flow_blank_rows(flow, view_tail_blank_rows(v));
		}
	}
	v->rendered = true;
	if (!in_flight)
		v->head = ctx->turn->last_message;
out:
	free(keys);
	free(starts);
	fyai_turn_stack_cleanup(&stack);
	return rc;
}
