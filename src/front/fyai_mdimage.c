/*
 * fyai_mdimage.c - the images of a Markdown document drawn in the terminal
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */
#define FYAI_MODULE FYAIEM_DISPLAY
#include "config.h"
#include <ctype.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <libfymd4c.h>
#include <libfymd4c/libfymd4c-inline.h>

#include "fyai.h"
#include "fyai_auth_util.h"
#include "fyai_diag.h"
#include "fyai_event.h"
#include "fyai_gfx.h"
#include "fyai_imgconv.h"
#include "fyai_markdown.h"
#include "fyai_sandbox_backend.h"
#include "fyai_mdimage.h"
#include "fyai_media.h"
#include "fyai_sink.h"
#include "utils.h"

#define MDIMAGE_MAX		32
#define MDIMAGE_MAX_COLS	80
#define MDIMAGE_MAX_ROWS	20
#define MDIMAGE_MARK		"fyaimg"

struct mdimage {
	char *b64;
	char digest[FYAI_MEDIA_DIGEST_SIZE];
	uint32_t id;		/* of the image in its box */
	unsigned int width, height;
	int cols, rows;
	int pad;		/* blanks before the image, for its alignment */
	bool quoted;		/* its line is in a quote */
	bool found;		/* the render holds its marker */
	size_t start, end;	/* source byte range, including trailing newline */
	char *target;		/* path as written in the Markdown line */
	fy_generic raw;		/* file bytes in the transient builder */
	/* Set while the image is not a PNG yet. */
	enum fyai_media_type type;
	void *source;		/* its bytes, to convert */
	size_t source_len;
	struct fyai_imgconv_job *job;
	int cw, ch;		/* the pixels of a cell */
	struct fyai_ctx *ctx;
};

/* The length of the quote and list markers and blanks that start @line. */
static size_t mdimage_prefix(const char *line, size_t len)
{
	size_t i = 0, j;

	for (;;) {
		while (i < len && (line[i] == ' ' || line[i] == '\t'))
			i++;
		if (i < len && line[i] == '>') {
			i++;
			continue;
		}
		j = i;
		if (j < len && strchr("-*+", line[j]))
			j++;
		else {
			while (j < len && isdigit((unsigned char)line[j]))
				j++;
			if (j == i || j >= len || (line[j] != '.' &&
						   line[j] != ')'))
				return i;
			j++;
		}
		if (j >= len || (line[j] != ' ' && line[j] != '\t'))
			return i;
		i = j;
	}
}

static int mdimage_hex(int c)
{
	if (isdigit(c))
		return c - '0';
	c = tolower(c);
	return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static void mdimage_unescape(char *s)
{
	char *o = s;
	int hi, lo;

	for (; *s; s++) {
		if (*s == '%' && (hi = mdimage_hex((unsigned char)s[1])) >= 0 &&
		    (lo = mdimage_hex((unsigned char)s[2])) >= 0 &&
		    (hi || lo)) {
			*o++ = (char)(hi * 16 + lo);
			s += 2;
		} else
			*o++ = *s;
	}
	*o = '\0';
}

bool fyai_mdimage_line(const char *line, size_t len, size_t *prefix,
		       char **srcp)
{
	const struct fymd_inline_run *run;
	struct fymd_inline *inl;
	const char *href = NULL;
	char *text;
	size_t at, i, n;
	bool ok;

	if (!line || !prefix || !srcp)
		return false;
	while (len && isspace((unsigned char)line[len - 1]))
		len--;
	at = mdimage_prefix(line, len);
	if (len - at < 4 || line[at] != '!' || line[at + 1] != '[' ||
	    line[len - 1] != ')')
		return false;
	/* An empty alt text gives no run to read the target from. */
	if (asprintf(&text, "![%s%.*s", line[at + 2] == ']' ? "x" : "",
		     (int)(len - at - 2), line + at + 2) < 0)
		return false;
	inl = fymd_inline_parse(text, strlen(text), 0);
	free(text);
	if (!inl)
		return false;
	n = fymd_inline_count(inl);
	ok = n > 0;
	for (i = 0; ok && i < n; i++) {
		run = fymd_inline_get(inl, i);
		ok = run && (run->attrs & FYMD_IA_IMAGE) && run->href &&
		     (!href || !strcmp(href, run->href));
		if (ok)
			href = run->href;
	}
	*srcp = ok && *href ? strdup(href) : NULL;
	fymd_inline_destroy(inl);
	if (!*srcp)
		return false;
	mdimage_unescape(*srcp);
	*prefix = at;
	return true;
}

/* A target with a scheme, such as https: or data:, is not a local file. */
static bool mdimage_has_scheme(const char *src)
{
	size_t i = 0;

	while (isalnum((unsigned char)src[i]) || src[i] == '+' ||
	       src[i] == '-' || src[i] == '.')
		i++;
	return i > 1 && src[i] == ':';
}

/* Take the bytes and the size of @image into @im. 0, or -1. */
static int mdimage_fill(struct mdimage *im, struct fyai_media_image *image)
{
	fy_generic_sized_string raw;

	raw = fy_castp(&image->data, fy_szstr_empty);
	im->width = image->width;
	im->height = image->height;
	im->type = image->type;
	im->raw = image->data;
	memcpy(im->digest, image->digest, sizeof(im->digest));
	if (image->type == FYAI_MEDIA_TYPE_PNG) {
		im->b64 = fyai_base64_encode((const unsigned char *)raw.data,
					     raw.size);
		if (!im->b64)
			return -1;
	} else {
		im->source = malloc(raw.size);
		if (!im->source)
			return -1;
		memcpy(im->source, raw.data, raw.size);
		im->source_len = raw.size;
	}
	return im->width && im->height ? 0 : -1;
}

/*
 * Return true if @file resolves inside the current working directory after
 * following symlinks. Confines model-chosen paths to the project tree.
 */
static bool mdimage_in_cwd(const char *file)
{
	char cwd[PATH_MAX], *real, *root = NULL;
	bool ok = false;

	real = realpath(file, NULL);
	if (real && getcwd(cwd, sizeof(cwd)))
		root = realpath(cwd, NULL);
	if (real && root)
		ok = fyai_sandbox_path_within(real, root);
	free(real);
	free(root);
	return ok;
}

/*
 * Load the image at @src into @im. When @confine is true, reject paths that
 * resolve outside the working directory. Return 0 on success or -1 on failure.
 */
static int mdimage_load(struct fyai_ctx *ctx, const char *dir,
			const char *src, struct mdimage *im, bool confine)
{
	struct fyai_media_image image = {0};
	struct fy_generic_builder *gb;
	char *path = NULL, *full = NULL;
	int fd = -1, rc = -1;

	gb = fyai_ctx_transient_gb(ctx);
	if (!gb || mdimage_has_scheme(src))
		return -1;
	path = fyai_media_path(src);
	if (!path)
		goto out;
	if (dir && path[0] != '/') {
		if (asprintf(&full, "%s/%s", dir, path) < 0) {
			full = NULL;
			goto out;
		}
	}
	if (confine && !mdimage_in_cwd(full ? full : path))
		goto out;
	fd = open(full ? full : path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (fd < 0)
		goto out;
	if (fyai_media_image_read(ctx, gb, fd,
				  ctx->cfg->media_max_bytes > 0 ?
				  (uint64_t)ctx->cfg->media_max_bytes : 0,
				  NULL, NULL, &image))
		goto out;
	rc = mdimage_fill(im, &image);
out:
	if (rc) {
		free(im->b64);
		im->b64 = NULL;
		/* The image stays as its text: that is not an error. */
		fyai_diag_reset(fyai_ctx_diag(ctx));
	}
	if (fd >= 0)
		close(fd);
	fyai_media_image_release(&image);
	free(full);
	free(path);
	return rc;
}

/* The terminal width, or the configured one. */
static int mdimage_width(const struct fyai_cfg *cfg)
{
	struct winsize ws;

	if (cfg->render_width > 0)
		return cfg->render_width;
	if (!ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) && ws.ws_col)
		return ws.ws_col;
	return MDIMAGE_MAX_COLS;
}

/*
 * Whether the output is a terminal that draws kitty graphics; @cwp and @chp
 * are the pixels of its cell, or 0.
 */
static bool mdimage_term(struct fyai_ctx *ctx, unsigned int *cwp,
			 unsigned int *chp)
{
	const struct fypal_term *term;

	term = fyai_terminal_probe_output(ctx->cfg);
	if (!(term->flags & FYPAL_TERM_KITTY_GRAPHICS) ||
	    !(term->flags & FYPAL_TERM_ANSWERED))
		return false;
	*cwp = term->flags & FYPAL_TERM_CELL_PIXELS ? term->cell_width : 0;
	*chp = term->flags & FYPAL_TERM_CELL_PIXELS ? term->cell_height : 0;
	return true;
}

/*
 * Put in @src the copy of @md that holds a marker in place of each image that
 * can be drawn, and load those images into @im. Returns their number.
 */
static size_t mdimage_mark(struct fyai_ctx *ctx, const char *md,
			   const char *dir, struct fyai_buf *src,
			   struct mdimage *im, bool confine)
{
	const char *line, *next, *p;
	char mark[32], fence = 0, *target;
	size_t n = 0, len, prefix, run, open_run = 0, indent;
	bool list = false, comment = false;

	for (line = md; *line; line = next) {
		next = strchr(line, '\n');
		next = next ? next + 1 : line + strlen(line);
		len = (size_t)(next - line);
		for (indent = 0; indent < len && line[indent] == ' '; indent++)
			;
		prefix = mdimage_prefix(line, len);
		p = line + prefix;
		/* No image is drawn inside a fenced block. */
		for (run = 0; p + run < next && (*p == '`' || *p == '~') &&
			      p[run] == *p; run++)
			;
		/* The renderer drops a block comment: draw no image there. */
		if (!fence && !comment && !strncmp(p, "<!--", 4))
			comment = true;
		if (comment) {
			comment = !memmem(line, len, "-->", 3);
		} else if (run >= 3 && (!fence || (*p == fence && run >= open_run))) {
			fence = fence ? 0 : *p;
			open_run = run;
		} else if (!fence && n < MDIMAGE_MAX &&
			   /* four blanks outside a list make a code block */
			   (indent < 4 || list) &&
			   fyai_mdimage_line(line, len, &prefix, &target)) {
			if (!mdimage_load(ctx, dir, target, &im[n], confine)) {
				im[n].start = (size_t)(line - md);
				im[n].end = (size_t)(next - md);
				im[n].quoted = memchr(line, '>', prefix);
				snprintf(mark, sizeof(mark),
					 MDIMAGE_MARK "%zuq", n);
				fyai_buf_append_data(src, line, prefix);
				fyai_buf_append(src, mark);
				fyai_buf_append(src, "\n");
				im[n].target = target;
				n++;
				continue;
			}
			free(target);
		}
		for (run = 0; run < len && isspace((unsigned char)line[run]);
		     run++)
			;
		if (run < len && indent < 4)
			list = prefix > run &&
			       (strchr("-*+", line[run]) ||
				isdigit((unsigned char)line[run]));
		fyai_buf_append_data(src, line, len);
	}
	fyai_buf_append_data(src, "", 1);
	return n;
}

/* Append to @out the placeholder rows of @im, after the start of its row. */
static int mdimage_rows(struct fyai_buf *out, const struct mdimage *im,
			const char *lead, const char *mark)
{
	int r, c, cols = fyai_gfx_cols(lead, mark);

	for (r = 0; r < im->rows; r++) {
		/* A list marker stands on the first row only. */
		if (!r || im->quoted) {
			if (fyai_buf_append_data(out, lead,
						 (size_t)(mark - lead)))
				return -1;
		} else {
			for (c = 0; c < cols; c++)
				if (fyai_buf_append(out, " "))
					return -1;
		}
		if (fyai_buf_append(out, "\x1b[0m") ||
		    fyai_gfx_spaces(out, im->pad) ||
		    fyai_gfx_row(out, im->id, r, im->cols) ||
		    fyai_buf_append(out, "\n"))
			return -1;
	}
	return 0;
}

static inline struct fyai_ctx *mdimage_ctx(const struct mdimage *o)
{
	return o->ctx;
}

/* Send what stands for @im now: a blank, crossed out if @failed. */
static int mdimage_blank(struct fyai_buf *out, const struct mdimage *im,
			 bool failed)
{
	int h = (im->rows * im->ch + im->cw / 2) / im->cw;

	return fyai_gfx_transmit_blank(out, im->id,
				       im->cols < 2 ? 2 : im->cols,
				       h < 2 ? 2 : h, im->cols, im->rows,
				       failed);
}

/* A converter ended: the PNG takes the place of the blank of each box. */
static void mdimage_converted(void *userdata, const void *png, size_t len)
{
	struct mdimage *im = userdata;
	struct fyai_ctx *ctx = mdimage_ctx(im);
	struct fyai_buf send = {0};
	char *b64 = png ? fyai_base64_encode(png, len) : NULL;

	im->job = NULL;
	if (b64)
		(void)fyai_gfx_transmit(&send, im->id, b64, strlen(b64),
					im->cols, im->rows);
	else
		(void)mdimage_blank(&send, im, true);
	if (send.len && !fyai_buf_append_data(&send, "", 1))
		(void)fyai_result(ctx, "%s", send.data);
	free(b64);
	fyai_buf_free(&send);
}

/*
 * Add to @send what puts @im in the terminal: its PNG, or a blank when a
 * converter makes the PNG, which then starts. 0, or -1.
 */
static int mdimage_transmit(struct fyai_ctx *ctx, struct fyai_buf *send,
			    struct mdimage *im)
{
	if (im->b64)
		return fyai_gfx_transmit(send, im->id, im->b64,
					 strlen(im->b64), im->cols, im->rows);
	im->job = fyai_imgconv_start(ctx, fyai_media_type_name(im->type), NULL,
				     im->source, im->source_len,
				     mdimage_converted, im);
	return !im->job || mdimage_blank(send, im, false) ? -1 : 0;
}

/* Run the loop until no conversion is left. */
static void mdimage_wait(struct fyai_ctx *ctx, const struct mdimage *im,
			 size_t n)
{
	struct fyai_event_loop *el = fyai_ctx_loop(ctx);
	size_t i = 0;

	while (i < n && !fyai_interrupt_pending(ctx)) {
		if (!im[i].job)
			i++;
		else if (fyai_event_loop_step(el, -1) < 0)
			break;
	}
}

int fyai_mdimage_render(struct fyai_ctx *ctx, const char *md,
			const char *dir)
{
	struct fyai_buf src = {0}, body = {0}, send = {0};
	struct mdimage im[MDIMAGE_MAX] = {0};
	char *text = NULL, *line, *next, *end, *mark, *p;
	unsigned long idx;
	unsigned int cw, ch;
	size_t n = 0, i, j, textlen = 0;
	int rc = 0, width, max_cols, room;
	enum fymd_image_align align;
	FILE *mf;

	if (!ctx || !md || !ctx->cfg->markdown || !strstr(md, "![") ||
	    strstr(md, MDIMAGE_MARK))
		return 0;
	if (!mdimage_term(ctx, &cw, &ch))
		return 0;

	n = mdimage_mark(ctx, md, dir, &src, im, false);
	if (!n)
		goto out;
	mf = open_memstream(&text, &textlen);
	if (!mf)
		goto out;
	rc = fyai_fprint_markdown(mf, src.data, ctx->cfg, 0);
	if (fclose(mf) || rc) {
		rc = 0;
		goto out;
	}

	width = mdimage_width(ctx->cfg);
	align = markdown_image_align(ctx->cfg);
	end = text + textlen;
	for (line = text; line < end; line = next) {
		next = memchr(line, '\n', (size_t)(end - line));
		next = next ? next + 1 : end;
		mark = memmem(line, (size_t)(next - line), MDIMAGE_MARK,
			      strlen(MDIMAGE_MARK));
		if (!mark) {
			if (fyai_buf_append_data(&body, line,
						 (size_t)(next - line)))
				goto out;
			continue;
		}
		idx = strtoul(mark + strlen(MDIMAGE_MARK), &p, 10);
		if (idx >= n || *p != 'q')
			goto out;
		room = width - fyai_gfx_cols(line, mark);
		max_cols = room;
		if (max_cols > MDIMAGE_MAX_COLS)
			max_cols = MDIMAGE_MAX_COLS;
		if (fyai_gfx_box(im[idx].width, im[idx].height, cw, ch,
				 max_cols, MDIMAGE_MAX_ROWS, &im[idx].cols,
				 &im[idx].rows))
			goto out;
		im[idx].pad = fyai_gfx_pad(align, room, im[idx].cols);
		im[idx].id = fyai_gfx_id(im[idx].digest, im[idx].cols,
					 im[idx].rows);
		im[idx].cw = cw ? (int)cw : 8;
		im[idx].ch = ch ? (int)ch : 16;
		im[idx].ctx = ctx;
		if (!im[idx].id ||
		    mdimage_rows(&body, &im[idx], line, mark))
			goto out;
		im[idx].found = true;
	}

	/* The renderer lost a marker: write the document the usual way. */
	for (i = 0; i < n; i++)
		if (!im[i].found)
			goto out;

	/*
	 * Each box of an image is sent one time. One that needs a converter
	 * gets a blank, so the document can show at once. A converter that
	 * cannot start leaves the document with its text.
	 */
	for (i = 0; i < n; i++) {
		for (j = 0; j < i && im[j].id != im[i].id; j++)
			;
		if (j < i)
			continue;
		if (mdimage_transmit(ctx, &send, &im[i]))
			goto out;
	}
	if (fyai_buf_append_data(&send, body.data, body.len) ||
	    fyai_buf_append_data(&send, "", 1))
		goto out;
	rc = fyai_result(ctx, "%s", send.data) < 0 ? -1 : 1;
	if (rc > 0)
		mdimage_wait(ctx, im, n);
out:
	for (i = 0; i < MDIMAGE_MAX; i++) {
		fyai_imgconv_cancel(im[i].job);
		free(im[i].source);
		free(im[i].b64);
		free(im[i].target);
	}
	free(text);
	fyai_buf_free(&src);
	fyai_buf_free(&body);
	fyai_buf_free(&send);
	return rc;
}

/* The rows of an image that fills a terminal that does not say its size. */
#define MDIMAGE_SHOW_ROWS	24

/* A conversion of a document that has no size until it is a PNG. */
struct mdimage_document {
	struct fyai_imgconv_job *job;
	struct fyai_buf png;
	bool done, ok;
};

static void mdimage_document_done(void *userdata, const void *png, size_t len)
{
	struct mdimage_document *doc = userdata;

	doc->job = NULL;
	doc->done = true;
	doc->ok = png && !fyai_buf_append_data(&doc->png, png, len);
}

/*
 * Convert the document of the media type @kind to a PNG in @png, and wait for
 * it: the size of the box is the size of the PNG. 0, or -1, reported.
 */
static int mdimage_document(struct fyai_ctx *ctx, const char *kind,
			    const char *source, const void *data, size_t len,
			    struct fyai_buf *png)
{
	struct mdimage_document doc = {0};
	struct fyai_event_loop *el = fyai_ctx_loop(ctx);
	int rc = -1;

	doc.job = fyai_imgconv_start(ctx, kind, source, data, len,
				     mdimage_document_done, &doc);
	if (!doc.job) {
		fyai_error(ctx, "render: no converter makes an image of %s",
			   kind);
		return -1;
	}
	while (!doc.done && !fyai_interrupt_pending(ctx))
		if (fyai_event_loop_step(el, -1) < 0)
			break;
	if (doc.ok && doc.done) {
		*png = doc.png;
		doc.png = (struct fyai_buf){0};
		rc = 0;
	} else if (doc.done) {
		fyai_error(ctx, "render: the converter of %s made no image",
			   kind);
	}
	fyai_imgconv_cancel(doc.job);
	fyai_buf_free(&doc.png);
	return rc;
}

int fyai_mdimage_show(struct fyai_ctx *ctx, const void *data, size_t len,
		      const char *source)
{
	struct fyai_media_image image = {0};
	struct fyai_buf send = {0}, png = {0};
	const char *kind = NULL;
	struct fy_generic_builder *gb;
	struct mdimage im = {0};
	enum fyai_media_type type;
	struct winsize ws;
	unsigned int cw, ch;
	int rc = -1, width, rows;

	if (!ctx || (!data && !source))
		return 0;
	if (!data) {
		/* A URL: the converter opens the page itself. */
		kind = "text/html";
	} else if (fyai_media_sniff(data, len, &type) ||
		   !fyai_media_type_is_image(type)) {
		/* A vector image or a page: a converter makes the PNG. */
		kind = fyai_media_sniff_document(data, len);
		if (!kind)
			return 0;
	}
	if (!mdimage_term(ctx, &cw, &ch)) {
		fyai_error(ctx, "render: the terminal does not draw images");
		return -1;
	}
	if (kind) {
		if (mdimage_document(ctx, kind, source, data, len, &png))
			return -1;
		data = png.data;
		len = png.len;
	}
	gb = fyai_ctx_transient_gb(ctx);
	if (!gb || fyai_media_image_bytes(ctx, gb, data, len, NULL, NULL,
					  &image) || mdimage_fill(&im, &image)) {
		fyai_error(ctx, "render: cannot read the image");
		goto out;
	}
	width = mdimage_width(ctx->cfg);
	rows = !ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) && ws.ws_row > 1 ?
	       ws.ws_row - 1 : MDIMAGE_SHOW_ROWS;
	if (fyai_gfx_box(im.width, im.height, cw, ch, width, rows, &im.cols,
			 &im.rows))
		goto out;
	im.pad = fyai_gfx_pad(markdown_image_align(ctx->cfg), width, im.cols);
	im.id = fyai_gfx_id(im.digest, im.cols, im.rows);
	im.cw = cw ? (int)cw : 8;
	im.ch = ch ? (int)ch : 16;
	im.ctx = ctx;
	if (!im.id || mdimage_transmit(ctx, &send, &im) ||
	    mdimage_rows(&send, &im, "", "") ||
	    fyai_buf_append_data(&send, "", 1))
		goto out;
	if (fyai_result(ctx, "%s", send.data) < 0)
		goto out;
	mdimage_wait(ctx, &im, 1);
	rc = 1;
out:
	fyai_imgconv_cancel(im.job);
	free(im.source);
	free(im.b64);
	fyai_media_image_release(&image);
	fyai_buf_free(&send);
	fyai_buf_free(&png);
	return rc;
}

char *fyai_mdimage_file_url(const char *path)
{
	static const char hex[] = "0123456789ABCDEF";
	struct fyai_buf b = {0};
	char *real = realpath(path, NULL), *url = NULL;
	const unsigned char *p;
	char esc[4] = "%";

	if (!real || fyai_buf_append(&b, "file://"))
		goto out;
	for (p = (const unsigned char *)real; *p; p++) {
		if (isalnum(*p) || strchr("-._~/", *p)) {
			if (fyai_buf_append_data(&b, p, 1))
				goto out;
			continue;
		}
		esc[1] = hex[*p >> 4];
		esc[2] = hex[*p & 15];
		if (fyai_buf_append(&b, esc))
			goto out;
	}
	if (!fyai_buf_append_data(&b, "", 1))
		url = strdup(b.data);
out:
	fyai_buf_free(&b);
	free(real);
	return url;
}

size_t fyai_mdimage_refs(struct fyai_ctx *ctx, const char *md,
			 struct fyai_mdimage_ref *refs, size_t max)
{
	struct fyai_buf src = {0};
	struct mdimage im[MDIMAGE_MAX] = {0};
	size_t n, i;

	if (!ctx || !md || !refs || !strstr(md, "!["))
		return 0;
	n = mdimage_mark(ctx, md, NULL, &src, im, true);
	for (i = 0; i < MDIMAGE_MAX; i++) {
		if (i < n && i < max) {
			refs[i].start = im[i].start;
			refs[i].end = im[i].end;
			refs[i].type = im[i].type;
			refs[i].width = im[i].width;
			refs[i].height = im[i].height;
			memcpy(refs[i].digest, im[i].digest,
			       sizeof(refs[i].digest));
			refs[i].data = im[i].raw;
			refs[i].target = im[i].target;
			im[i].target = NULL;
		}
		fyai_imgconv_cancel(im[i].job);
		free(im[i].source);
		free(im[i].b64);
		free(im[i].target);
	}
	fyai_buf_free(&src);
	return n < max ? n : max;
}

void fyai_mdimage_refs_free(struct fyai_mdimage_ref *refs, size_t n)
{
	size_t i;

	for (i = 0; refs && i < n; i++) {
		free(refs[i].target);
		refs[i].target = NULL;
	}
}
