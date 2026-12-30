/*
 * fyai_markdown.c - libfymd4c markdown rendering
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_DISPLAY

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

#include <libfymd4c.h>

#include "fyai_markdown.h"
#include "fyai_tool_meter.h"
#include "fyai_uiwork.h"
#include "fyai_sink.h"
#include "fyai_ui.h"
#include "fyai.h"
#include "fyai_event.h"
#include "fyai_terminal.h"

#include <unistd.h>

#include <libfypalette.h>

#include <libfymermaid.h>

/* A fenced mermaid block of a Markdown answer is drawn as a diagram, with the
 * width, the colour and the palette of the configuration. A source that does
 * not render stays a code block. */
static int markdown_mermaid_block(void *userdata, const char *lang,
				  const char *text, size_t len, int width,
				  enum fymd_block_flags flags,
				  fymd_block_emit_fn emit, void *emit_ctx)
{
	const struct fyai_cfg *fcfg = userdata;
	struct fyai_cfg cfg;
	char *source;
	char *diagram;

	(void)lang;
	fyai_cfg_copy_muted(&cfg, fcfg);
	/* A render without colour, such as a measuring pass, draws none. */
	if (flags & FYMD_BF_NO_COLOR)
		cfg.color = "off";
	source = strndup(text, len);
	if (!source)
		return -1;
	diagram = fyai_sink_diagram_render(&cfg, source, NULL,
					   width > 0 ? width :
						       markdown_effective_width(&cfg));
	free(source);
	if (!diagram)
		return -1;
	emit(emit_ctx, diagram, strlen(diagram));
	fymm_free(diagram);
	return 0;
}

static enum fymd_background markdown_background(const char *theme)
{
	if (theme && !strcmp(theme, "light"))
		return FYMD_BG_LIGHT;
	if (theme && !strcmp(theme, "dark"))
		return FYMD_BG_DARK;
	return FYMD_BG_AUTO;
}

/* A theme name that selects a libfypalette theme, not a Markdown theme. */
static bool markdown_palette_theme(const char *name)
{
	return name && *name && fypal_builtin_theme_text(name) != NULL;
}

static bool markdown_ascii(const struct fyai_cfg *cfg)
{
	return cfg && cfg->diagram_charset &&
	       !strcmp(cfg->diagram_charset, "ascii");
}

struct fymd_renderer *markdown_renderer_new(const struct fyai_cfg *fcfg,
					    const struct fymd_renderer_cfg *rcfg)
{
	struct fymd_renderer *r;

	r = fymd_renderer_create(rcfg);
	/* The palette gives the glyphs and the margin in the diagram charset. */
	if (r && fcfg && fcfg->palette)
		(void)fymd_renderer_set_palette_flags(r, fcfg->palette,
				markdown_ascii(fcfg) ? FYMD_PF_ASCII : 0);
	/* The renderer borrows the configuration for its diagrams. A renderer
	 * that cannot take the block renderer draws the block as code. */
	if (r && fcfg)
		(void)fymd_renderer_set_block_renderer(r, "mermaid",
						       markdown_mermaid_block,
						       (void *)fcfg);
	return r;
}

int markdown_gutter_cols(const struct fyai_cfg *cfg)
{
	double cols;

	if (cfg && cfg->palette &&
	    !fypal_ctx_param(cfg->palette, "gutter.cols", &cols) &&
	    cols >= 1 && cols <= FYAI_GUTTER_MAX)
		return (int)cols;
	return 2;
}

const char *markdown_gutter_blank(const struct fyai_cfg *cfg)
{
	static const char blanks[FYAI_GUTTER_MAX + 1] = "                ";

	return blanks + FYAI_GUTTER_MAX - markdown_gutter_cols(cfg);
}

const char *markdown_glyph(const struct fyai_cfg *cfg, const char *name,
			   const char *fallback)
{
	const char *glyph;

	if (cfg && cfg->palette) {
		glyph = fypal_ctx_glyph(cfg->palette, name, markdown_ascii(cfg));
		if (glyph)
			return glyph;
	}
	return fallback;
}

static int markdown_glyph_cols(const char *glyph)
{
	int cols = 0;

	for (; *glyph; glyph++)
		cols += ((unsigned char)*glyph & 0xc0) != 0x80;
	return cols;
}

void markdown_gutter_mark(const char *on, const char *glyph, const char *off,
			  int cols, char *buf, size_t size)
{
	int n;
	int w;

	n = snprintf(buf, size, "%s%s%s", on, glyph, off);
	if (n < 0 || (size_t)n >= size)
		return;
	for (w = markdown_glyph_cols(glyph); w < cols && (size_t)n + 1 < size;
	     w++)
		buf[n++] = ' ';
	buf[n] = '\0';
}

const char *markdown_tool_output_indent(const struct fyai_cfg *cfg)
{
	if (markdown_glyph(cfg, "gutter.result", NULL))
		return markdown_gutter_blank(cfg);
	return FYAI_TOOL_OUTPUT_INDENT;
}

bool markdown_reasoning_quoted(const struct fyai_cfg *cfg)
{
	return markdown_glyph(cfg, "gutter.reasoning", NULL) != NULL;
}

/*
 * A copy of @text without the rows that open reasoning, when the theme draws
 * reasoning without them. NULL when the text keeps its rows. The stored
 * document keeps the rows: they mark reasoning for every other theme.
 */
static char *markdown_reasoning_strip(const struct fyai_cfg *cfg,
				      const char *text, size_t *lenp)
{
	static const char head[] = FYAI_REASONING_HEAD;
	const size_t hlen = sizeof(head) - 1;
	const char *p, *end, *hit;
	char *copy;
	size_t n;

	if (!memmem(text, *lenp, head, hlen) || !markdown_reasoning_quoted(cfg))
		return NULL;
	copy = malloc(*lenp + 1);
	if (!copy)
		return NULL;
	for (n = 0, p = text, end = text + *lenp; p < end; p = hit + hlen) {
		hit = memmem(p, (size_t)(end - p), head, hlen);
		if (!hit)
			hit = end;
		memcpy(copy + n, p, (size_t)(hit - p));
		n += (size_t)(hit - p);
		if (hit == end)
			break;
	}
	copy[n] = '\0';
	*lenp = n;
	return copy;
}

void markdown_tool_marker(const struct fyai_cfg *cfg, char *buf, size_t size)
{
	const char *glyph;

	glyph = markdown_glyph(cfg, "gutter.result", NULL);
	if (glyph)
		markdown_gutter_mark("", glyph, "", FYAI_TOOL_MARKER_WIDTH,
				     buf, size);
	else
		snprintf(buf, size, "%s", FYAI_TOOL_MARKER);
}

int markdown_fullscreen_ground_sgr(const struct fyai_cfg *cfg,
				   char *buf, size_t size)
{
	const struct fypal_caps *caps;
	const char *ink;
	int n, m;

	if (!buf || !size)
		return 0;
	buf[0] = '\0';
	if (!cfg || !cfg->markdown || !cfg->palette ||
	    !cfg->screen || strcmp(cfg->screen, "fullscreen") ||
	    (!cfg->theme_ground || strcmp(cfg->theme_ground, "theme")) ||
	    !markdown_color_enabled(cfg->color))
		return 0;
	n = fypal_ctx_color_sgr(cfg->palette, "ground", FYPAL_LAYER_BG, buf, size);
	if (n < 0 || (size_t)n >= size) {
		buf[0] = '\0';
		return 0;
	}
	/* The ink of the theme goes with its ground: the foreground of the
	 * terminal can be the colour of the ground of the other variant. With
	 * 16 colours the ground is the terminal's own, and so is the ink. */
	caps = fypal_ctx_caps(cfg->palette);
	if (!caps || caps->depth < FYPAL_DEPTH_256)
		return n;
	ink = markdown_role_on(cfg, "text", "");
	m = snprintf(buf + n, size - (size_t)n, "%s", ink);
	if (m < 0 || (size_t)m >= size - (size_t)n) {
		buf[n] = '\0';
		return n;
	}
	return n + m;
}

const char *markdown_role_on(const struct fyai_cfg *cfg, const char *role,
			     const char *fallback)
{
	const struct fypal_role *r;

	if (cfg && cfg->palette) {
		r = fypal_ctx_role(cfg->palette, role);
		if (r)
			return fypal_role_on(cfg->palette, r);
	}
	return fallback;
}

const char *markdown_role_off(const struct fyai_cfg *cfg, const char *role,
			      const char *fallback)
{
	const struct fypal_role *r;

	if (cfg && cfg->palette) {
		r = fypal_ctx_role(cfg->palette, role);
		if (r)
			return fypal_role_off(cfg->palette, r);
	}
	return fallback;
}

bool markdown_focus_ground(const struct fyai_cfg *cfg, uint32_t *rgb)
{
	const struct fypal_caps *caps;
	const struct fypal_role *r;
	struct fypal_style s;

	if (!cfg || !cfg->palette || !rgb || !markdown_color_enabled(cfg->color))
		return false;
	/* The wash has no form at 16 colours: focus is marked another way. */
	caps = fypal_ctx_caps(cfg->palette);
	if (!caps || caps->depth < FYPAL_DEPTH_256)
		return false;
	/* An ancestor without a ground answers too: it names no wash. */
	r = fypal_ctx_role(cfg->palette, "pane.focus");
	if (!r)
		return false;
	fypal_ctx_resolve(cfg->palette, r, &s);
	if (!FYPAL_COLOR_IS_RGB(s.bg))
		return false;
	*rgb = s.bg;
	return true;
}

/* The rgb ground of @role of the palette into *@rgb; false for none. */
static bool markdown_role_ground(const struct fyai_cfg *cfg, const char *role,
				 uint32_t *rgb)
{
	const struct fypal_role *r;
	struct fypal_style s;

	r = fypal_ctx_role(cfg->palette, role);
	if (!r)
		return false;
	fypal_ctx_resolve(cfg->palette, r, &s);
	if (!FYPAL_COLOR_IS_RGB(s.bg))
		return false;
	*rgb = s.bg;
	return true;
}

/*
 * The rgb of the theme ground into *@rgb. The ground is a colour of the
 * palette and not a role, so it is read as the page fill reads it.
 */
static bool markdown_theme_ground(const struct fyai_cfg *cfg, uint32_t *rgb)
{
	char sgr[64];
	unsigned int r, g, b;
	int n;

	n = fypal_ctx_color_sgr(cfg->palette, "ground", FYPAL_LAYER_BG, sgr,
				sizeof(sgr));
	if (n < 0 || (size_t)n >= sizeof(sgr))
		return false;
	if (sscanf(sgr, "\x1b[48;2;%u;%u;%um", &r, &g, &b) != 3)
		return false;
	*rgb = (r & 0xff) << 16 | (g & 0xff) << 8 | (b & 0xff);
	return true;
}

bool markdown_command_ground(const struct fyai_cfg *cfg, uint32_t *rgb)
{
	const struct fypal_caps *caps;
	uint32_t base, tint, v;
	const char *text;
	char *end;

	if (!cfg || !rgb || !markdown_color_enabled(cfg->color))
		return false;
	text = cfg->command_bg;
	if (!text || !*text || !strcmp(text, "none"))
		return false;
	/* A colour of the user's own is used as it is given. */
	if (text[0] == '#') {
		v = (uint32_t)strtoul(text + 1, &end, 16);
		if (strlen(text) != 7 || *end)
			return false;
		*rgb = v;
		return true;
	}
	/* The theme wash is a shade of the ground: it needs 24-bit colour. */
	if (strcmp(text, "theme") || !cfg->palette)
		return false;
	caps = fypal_ctx_caps(cfg->palette);
	if (!caps || caps->depth < FYPAL_DEPTH_TRUECOLOR)
		return false;
	/* The ground under the text: the page fills it from the theme on a
	 * fullscreen page with a theme ground, else it is the terminal's. */
	if (cfg->screen && !strcmp(cfg->screen, "fullscreen") &&
	    (cfg->theme_ground && !strcmp(cfg->theme_ground, "theme")) &&
	    markdown_theme_ground(cfg, &base)) {
		;
	} else if (cfg->terminal.flags & FYPAL_TERM_BACKGROUND) {
		base = cfg->terminal.background;
	} else {
		return false;
	}
	if (!markdown_role_ground(cfg, "pane.focus", &tint))
		return false;
	*rgb = fypal_mix(base, tint, (double)cfg->command_bg_mix / 100.0);
	return true;
}

/* The columns that @len bytes of @p draw, without their escape sequences. */
static int markdown_visible_cols(const char *p, size_t len)
{
	const char *end = p + len;
	unsigned int cp;
	size_t n;
	int cols = 0;

	while (p < end) {
		if (*p == '\x1b' && p + 1 < end && p[1] == '[') {
			for (p += 2; p < end && !(*p >= 0x40 && *p <= 0x7e); p++)
				;
			if (p < end)
				p++;
			continue;
		}
		if (*p == '\x1b' && p + 1 < end && p[1] == ']') {
			for (p += 2; p < end && *p != '\a' &&
			     !(*p == '\x1b' && p + 1 < end && p[1] == '\\'); p++)
				;
			p += p < end && *p == '\a' ? 1 : p < end ? 2 : 0;
			continue;
		}
		n = fymd_utf8_decode(p, (size_t)(end - p), &cp);
		if (!n)
			break;
		cols += fymd_cp_width(cp);
		p += n;
	}
	return cols;
}

/*
 * The length of the SGR sequence at @p, of at most @len bytes, when it resets
 * the background: no parameter, a 0 or a 49. The parameters of a colour, after
 * 38, 48 or 58, are not read as such. Returns 0 for any other sequence.
 */
static size_t markdown_sgr_resets_bg(const char *p, size_t len)
{
	size_t i = 2, start;
	long v, skip = 0;
	bool resets = false, any = false;

	while (i < len && ((p[i] >= '0' && p[i] <= '9') || p[i] == ';' ||
			   p[i] == ':'))
		i++;
	if (i >= len || p[i] != 'm')
		return 0;
	if (i == 2)
		return 3;	/* ESC [ m */
	for (start = 2; start < i; ) {
		v = 0;
		while (start < i && p[start] >= '0' && p[start] <= '9')
			v = v * 10 + (p[start++] - '0');
		/* A sub-parameter belongs to the colour before it. */
		if (start < i && p[start] == ':') {
			while (start < i && p[start] != ';')
				start++;
		}
		if (skip < 0) {
			/* 38;5;N takes one more, 38;2;R;G;B three more. */
			skip = v == 5 ? 1 : v == 2 ? 3 : 0;
		} else if (skip > 0) {
			skip--;
		} else if (v == 38 || v == 48 || v == 58) {
			skip = -1;
		} else if (v == 0 || v == 49) {
			resets = true;
		}
		any = true;
		if (start < i && p[start] == ';')
			start++;
	}
	return resets || !any ? i + 1 : 0;
}

int markdown_ground_rows(const struct fyai_cfg *cfg, uint32_t rgb,
			 const char *text, size_t len,
			 struct fyai_buf *out)
{
	const char *p = text, *end = text + len, *nl, *q;
	char ground[32];
	size_t n, glen, k, sl;
	int width, cols, pad;

	width = cfg->render_width > 0 ? cfg->render_width :
		markdown_render_width();
	glen = (size_t)snprintf(ground, sizeof(ground), "\x1b[48;2;%u;%u;%um",
				(rgb >> 16) & 0xff, (rgb >> 8) & 0xff,
				rgb & 0xff);
	while (p < end) {
		nl = memchr(p, '\n', (size_t)(end - p));
		n = nl ? (size_t)(nl - p) : (size_t)(end - p);
		if (fyai_buf_append_data(out, ground, glen))
			return -1;
		/* An SGR that resets the background, a whole reset or 49 alone
		 * or among other parameters, ends the ground: set it again. */
		for (q = p, k = 0; k < n; k++) {
			if (p[k] != '\x1b' || k + 1 >= n || p[k + 1] != '[')
				continue;
			sl = markdown_sgr_resets_bg(p + k, n - k);
			if (!sl)
				continue;
			if (fyai_buf_append_data(out, q,
					(size_t)(p + k + sl - q)) ||
			    fyai_buf_append_data(out, ground, glen))
				return -1;
			q = p + k + sl;
			k += sl - 1;
		}
		if (fyai_buf_append_data(out, q, (size_t)(p + n - q)))
			return -1;
		/* The ground runs to the edge of the render, a band. */
		cols = markdown_visible_cols(p, n);
		for (pad = width - cols; pad > 0; pad--)
			if (fyai_buf_append_data(out, " ", 1))
				return -1;
		if (fyai_buf_append_data(out, "\x1b[0m", 4))
			return -1;
		if (nl && fyai_buf_append_data(out, "\n", 1))
			return -1;
		p = nl ? nl + 1 : end;
	}
	return 0;
}

void markdown_palettes_destroy(struct fyai_cfg *cfg)
{
	size_t i;

	if (!cfg)
		return;
	for (i = 0; i < cfg->npalettes; i++)
		fypal_ctx_destroy(cfg->palettes[i]);
	free(cfg->palettes);
	cfg->palettes = NULL;
	cfg->npalettes = 0;
	cfg->palette = NULL;
	cfg->palette_theme = NULL;
	cfg->palette_variant = NULL;
}

static bool markdown_theme_split(const char *selector, char *name,
				 size_t namesz, const char **variant)
{
	const char *colon;
	size_t len;

	if (!selector || !*selector)
		selector = DEFAULT_THEME;
	if (!strcmp(selector, "auto") || !strcmp(selector, "dark") ||
	    !strcmp(selector, "light")) {
		snprintf(name, namesz, "%s", "default");
		*variant = selector;
		return true;
	}
	colon = strrchr(selector, ':');
	if (colon && (!strcmp(colon + 1, "auto") ||
		      !strcmp(colon + 1, "dark") ||
		      !strcmp(colon + 1, "light"))) {
		len = (size_t)(colon - selector);
		if (!len || len >= namesz)
			return false;
		memcpy(name, selector, len);
		name[len] = '\0';
		*variant = colon + 1;
	} else {
		if (snprintf(name, namesz, "%s", selector) >= (int)namesz)
			return false;
		*variant = "auto";
	}
	return markdown_theme_valid(name);
}

bool markdown_theme_selector_valid(const char *selector)
{
	char name[128];
	const char *variant;

	return markdown_theme_split(selector, name, sizeof(name), &variant);
}

/* Return the configured runtime width or the terminal width. */
int markdown_effective_width(struct fyai_cfg *fcfg)
{
	return fcfg->render_width > 0 ? fcfg->render_width :
		markdown_render_width();
}

/* Return the columns reserved by an ASCII indent. */
int fyai_indent_cols(const char *indent)
{
	return indent ? (int)strlen(indent) : 0;
}

/* Reserve @cols render columns and return the previous width. */
int fyai_width_reserve_begin(struct fyai_cfg *cfg, int cols)
{
	int saved = cfg->render_width;
	int width = markdown_effective_width(cfg);

	/* Preserve an unknown width. */
	if (width <= 0)
		return saved;
	width -= cols;
	cfg->render_width = width > FYAI_MIN_RENDER_COLS ?
			    width : FYAI_MIN_RENDER_COLS;
	return saved;
}

void fyai_width_reserve_end(struct fyai_cfg *cfg, int saved)
{
	cfg->render_width = saved;
}

/* Configure a renderer with @reserve columns removed from @cols. */
static void markdown_renderer_cfg_indented(struct fyai_cfg *fcfg,
					   struct fymd_renderer_cfg *rcfg,
					   int cols, int reserve)
{
	int saved = fcfg->render_width;

	if (cols <= 0)
		cols = markdown_effective_width(fcfg);
	/* Preserve an unknown width. */
	if (cols > 0) {
		cols -= reserve;
		if (cols < FYAI_MIN_RENDER_COLS)
			cols = FYAI_MIN_RENDER_COLS;
	}
	fcfg->render_width = cols > 0 ? cols : 0;
	markdown_renderer_cfg(fcfg, rcfg, markdown_color_enabled(fcfg->color),
			      fcfg->theme_variant, 0);
	fcfg->render_width = saved;
}

void markdown_renderer_cfg(struct fyai_cfg *fcfg,
			   struct fymd_renderer_cfg *cfg, bool color,
			   const char *theme, enum fymd_cfg_flags extra)
{
	int width;

	memset(cfg, 0, sizeof(*cfg));

	width = markdown_effective_width(fcfg);
	cfg->flags = FYMD_RF_DEFAULT | FYMD_RF_TABLE_FIT | extra;
	if (!color)
		cfg->flags |= FYMD_RF_NO_COLOR;
	if (fcfg->row_marks)
		cfg->flags |= FYMD_RF_ROW_MARKS;
	cfg->width = width > 0 ? width : FYMD_WIDTH_AUTO;
	cfg->background = markdown_background(theme);
	/*
	 * Keep SGR (colour/attribute) escapes embedded in the input, stripping
	 * only dangerous ones (cursor moves, screen clears, OSC). This lets
	 * colours placed in decorator/separator config values survive rendering,
	 * while untrusted content still cannot smuggle control sequences.
	 */
	cfg->sgr_input = FYMD_SGR_SAFE;
	/*
	 * libfymd4c owns the palette and passes the selected theme's code.theme
	 * through to libfyts. No independent UI or syntax theme exists here.
	 */
	cfg->theme = fcfg->markdown_theme;
	cfg->code_theme = NULL;
	/* Table-border override on top of the theme: 1 grid, 2 none, else theme. */
	cfg->table_border = fcfg->table_border == 1 ? FYMD_TB_GRID :
			    fcfg->table_border == 2 ? FYMD_TB_NONE :
			    FYMD_TB_THEME;
}

/*
 * Query the active theme's reverse-card pair for a given background from a probe
 * renderer and intern the escapes in @gb so the cached pointers stay valid for
 * the whole run (a raw library pointer would die with its renderer; interning
 * gives it stable arena storage). @index selects the cache slot (0 dark, 1
 * light). Every theme resolves a pair, so this normally fills both slots.
 */
static void markdown_probe_reverse(struct fyai_cfg *cfg, int index,
				   const char *theme)
{
	struct fymd_renderer_cfg rcfg;
	struct fymd_renderer *r;
	const char *on;
	const char *off;
	enum fypal_variant saved = FYPAL_VARIANT_DARK;

	markdown_renderer_cfg(cfg, &rcfg, true, theme, 0);

	/* The card of each background comes from the palette of that variant;
	 * the renderer copies its escapes, so the variant is restored at once. */
	if (cfg->palette) {
		saved = fypal_ctx_variant(cfg->palette);
		fypal_ctx_set_variant(cfg->palette, index ? FYPAL_VARIANT_LIGHT :
							    FYPAL_VARIANT_DARK);
	}

	r = markdown_renderer_new(cfg, &rcfg);
	if (cfg->palette)
		fypal_ctx_set_variant(cfg->palette, saved);
	if (!r)
		return;
	on = "";
	off = "";
	if (!fymd_renderer_get_reverse_pair(r, &on, &off)) {
		cfg->markdown_rev_on[index] = fy_gb_intern_string(cfg->gb, on);
		cfg->markdown_rev_off[index] = fy_gb_intern_string(cfg->gb, off);
	}
	fymd_renderer_destroy(r);
}

/*
 * Give @palette the background of the terminal as its ground when
 * display/theme_ground is terminal. The terminal is asked once. A background
 * of the other variant is left alone: a dark ramp over a light ground would
 * lift its text past white.
 */
/* Return FYAI_TERMINAL_VARIANT ("dark" or "light") from parent PTY, or NULL. */
static const char *markdown_emulated_variant(void)
{
	const char *v = getenv("FYAI_TERMINAL_VARIANT");

	return v && (!strcmp(v, "dark") || !strcmp(v, "light")) ? v : NULL;
}

static const struct fypal_term *terminal_probe(struct fyai_cfg *cfg,
					       bool need_input)
{
	struct fypal_probe *probe;
	char buf[256], *p;
	size_t n;

	/* A probe that skipped the input can still run for the output. */
	if (cfg->terminal_probed &&
	    (need_input || (cfg->terminal.flags & FYPAL_TERM_PROBED)))
		return &cfg->terminal;
	cfg->terminal_probed = true;
	memset(&cfg->terminal, 0, sizeof(cfg->terminal));
	/* Skip OSC probing inside sub-agents and parent-emulated PTYs (/split
	 * tiles, which inherit the theme variant via FYAI_TERMINAL_VARIANT). */
	if (cfg->agent_child || markdown_emulated_variant())
		return &cfg->terminal;
	/*
	 * Ask the terminal that this run draws on and reads from. A process can
	 * have a controlling terminal with its output elsewhere, as a build
	 * machine gives it, and nothing answers there: the probe would wait for
	 * its time limit.
	 */
	if ((need_input && !isatty(STDIN_FILENO)) || !isatty(STDOUT_FILENO))
		return &cfg->terminal;
	probe = fypal_probe_create();
	if (!probe) {
		fyai_cfg_warning(cfg, "cannot create the terminal probe");
		return &cfg->terminal;
	}
	fypal_probe_run(probe, STDOUT_FILENO);
	cfg->terminal = *fypal_probe_result(probe);
	while ((n = fypal_probe_take_input(probe, buf, sizeof(buf))) > 0) {
		p = realloc(cfg->terminal_input, cfg->terminal_input_len + n);
		if (!p) {
			fyai_cfg_warning(cfg, "keys typed at startup are lost: "
					 "out of memory");
			break;
		}
		memcpy(p + cfg->terminal_input_len, buf, n);
		cfg->terminal_input = p;
		cfg->terminal_input_len += n;
	}
	fypal_probe_destroy(probe);
	return &cfg->terminal;
}

const struct fypal_term *fyai_terminal_probe(struct fyai_cfg *cfg)
{
	return terminal_probe(cfg, true);
}

const struct fypal_term *fyai_terminal_probe_output(struct fyai_cfg *cfg)
{
	return terminal_probe(cfg, false);
}

/*
 * The hue ring of a theme follows the ANSI colours of the terminal. Each hue
 * parameter takes the slot that the ANSI spec names for it (red 1, green 2,
 * yellow 3, blue 4, magenta 5, cyan 6, the bright one 8 higher), whatever
 * colour a scheme puts there: a palette may be odd, and the position is what
 * a program can rely on. @mode picks the normal slot, the bright one, or for
 * auto the one whose lightness is nearest to the theme's. The hue of that
 * entry replaces the parameter. Lightness and chroma stay the theme's, so the
 * ring keeps its contrast whatever the scheme.
 */
void markdown_palette_terminal_ring(struct fyai_cfg *cfg,
					   struct fypal_ctx *palette,
					   const struct fypal_term *term,
					   const char *mode)
{
	static const struct {
		const char *param;
		const char *lightness;	/* the parameter of the theme's lightness */
		int ansi;
	} ring[] = {
		{ "hue.gold", "ring.l", 3 }, { "hue.blue", "ring.l", 4 },
		{ "hue.violet", "ring.l", 5 }, { "hue.cyan", "ring.l", 6 },
		{ "hue.green", "strong.l", 2 }, { "hue.coral", "strong.l", 1 },
	};
	enum fypal_section section;
	struct fypal_lch lch = {0}, cand;
	bool normal = strcmp(mode, "bright");
	bool bright = strcmp(mode, "normal");
	unsigned int i;
	double hue, want, d, best;
	int slot, idx;

	section = fypal_ctx_variant(palette) == FYPAL_VARIANT_LIGHT ?
		  FYPAL_SECTION_LIGHT : FYPAL_SECTION_DARK;
	for (i = 0; i < sizeof(ring) / sizeof(ring[0]); i++) {
		if (fypal_ctx_param(palette, ring[i].param, &hue))
			continue;
		if (fypal_ctx_param(palette, ring[i].lightness, &want))
			want = 0.7;
		idx = -1;
		best = 0;
		for (slot = ring[i].ansi; slot <= ring[i].ansi + 8; slot += 8) {
			if ((slot == ring[i].ansi ? !normal : !bright) ||
			    !(term->ansi_known & (1U << slot)))
				continue;
			cand = fypal_lab_to_lch(fypal_rgb_to_lab(term->ansi[slot]));
			/* a grey entry has no hue to follow */
			if (cand.C < 0.03)
				continue;
			d = cand.L > want ? cand.L - want : want - cand.L;
			if (idx < 0 || d < best) {
				idx = slot;
				best = d;
				lch = cand;
			}
		}
		/* no entry: the hue of the theme stays */
		if (idx < 0)
			continue;
		if (fypal_ctx_set_param(palette, ring[i].param, section,
					lch.h))
			fyai_cfg_warning(cfg, "display/theme_ansi: %s",
					 fypal_ctx_error(palette));
	}
}

/*
 * Make the palette follow the terminal: the background as the ground when
 * display/theme_ground is terminal (or @force_ground), and the ANSI colours as the hues when
 * display/theme_ansi asks. Both need the terminal's background to be of the
 * variant of the theme.
 */
static void markdown_palette_terminal(struct fyai_cfg *cfg,
				      struct fypal_ctx *palette,
				      bool force_ground)
{
	const struct fypal_term *term;
	bool ground, ansi;
	uint32_t rgb;
	bool light;

	ground = force_ground ||
		 (cfg->theme_ground && !strcmp(cfg->theme_ground, "terminal"));
	ansi = cfg->theme_ansi && strcmp(cfg->theme_ansi, "off");
	if (!ground && !ansi)
		return;
	term = fyai_terminal_probe(cfg);
	if (!(term->flags & FYPAL_TERM_BACKGROUND))
		return;
	rgb = term->background;
	/* Rec. 601 luma, as libfypalette divides the variants */
	light = (((rgb >> 16) & 0xff) * 299 + ((rgb >> 8) & 0xff) * 587 +
		 (rgb & 0xff) * 114) / 1000 >= 128;
	if (light != (fypal_ctx_variant(palette) == FYPAL_VARIANT_LIGHT))
		return;
	if (ansi)
		markdown_palette_terminal_ring(cfg, palette, term,
					       cfg->theme_ansi);
	if (ground && fypal_ctx_set_ground(palette, rgb))
		fyai_cfg_warning(cfg, "display/theme_ground: %s",
				 fypal_ctx_error(palette));
}

/*
 * A new palette of theme @name for @variant and the colour of the output,
 * over the ground of the theme. NULL with a diagnostic.
 */
static struct fypal_ctx *markdown_palette_load(struct fyai_cfg *cfg,
					       const char *name,
					       const char *variant, bool color)
{
	struct fypal_ctx *palette;
	struct fypal_caps caps;
	int rc;

	fypal_caps_detect(STDOUT_FILENO, &caps);
	if (!color) {
		caps.depth = FYPAL_DEPTH_NONE;
		caps.attrs = 0;
	} else if (caps.depth == FYPAL_DEPTH_NONE) {
		/* Colour forced onto an output that is not a terminal. */
		caps.depth = FYPAL_DEPTH_TRUECOLOR;
		caps.attrs = FYPAL_ATTR_ALL & ~FYPAL_ATTR_UNDERCURL;
	}
	palette = fypal_ctx_create(&caps);
	fyai_cfg_error_check(cfg, palette, err_out,
			     "cannot create the palette of theme '%s'", name);
	fypal_ctx_set_variant(palette, !strcmp(variant, "light") ?
				       FYPAL_VARIANT_LIGHT : FYPAL_VARIANT_DARK);
	rc = fypal_ctx_load_builtin(palette, name);
	fyai_cfg_error_check(cfg, !rc, err_destroy, "theme '%s': %s", name,
			     fypal_ctx_error(palette));
	if (!strcmp(name, "ember"))
		fypal_ctx_set_surface_contrast(palette, 1.5);
	return palette;

err_destroy:
	fypal_ctx_destroy(palette);
err_out:
	return NULL;
}

/* The palette of theme @name for @variant and the colour of the output. */
static struct fypal_ctx *markdown_palette_create(struct fyai_cfg *cfg,
						 const char *name,
						 const char *variant)
{
	const char *ground = cfg->theme_ground ? cfg->theme_ground : "terminal";
	const char *ansi = cfg->theme_ansi ? cfg->theme_ansi : "off";
	struct fymd_renderer_cfg rcfg;
	struct fymd_renderer *r;
	struct fypal_ctx **palettes;
	struct fypal_ctx *palette;
	bool color;
	int rc;

	/* A reload that changes neither the theme, the variant, the colour nor
	 * the ground keeps the palette the renderers already hold. */
	color = markdown_color_enabled(cfg->color);
	if (cfg->npalettes && cfg->palette_theme && cfg->palette_variant &&
	    cfg->palette_ground && !strcmp(cfg->palette_theme, name) &&
	    !strcmp(cfg->palette_variant, variant) &&
	    !strcmp(cfg->palette_ground, ground) &&
	    cfg->palette_ansi && !strcmp(cfg->palette_ansi, ansi) &&
	    cfg->palette_color == color)
		return cfg->palettes[cfg->npalettes - 1];

	palette = markdown_palette_load(cfg, name, variant, color);
	if (!palette)
		goto err_out;
	markdown_palette_terminal(cfg, palette, false);

	/* A libfymd4c built without libfypalette refuses the palette. */
	markdown_renderer_cfg(cfg, &rcfg, true, variant, 0);
	r = fymd_renderer_create(&rcfg);
	fyai_cfg_error_check(cfg, r, err_destroy,
			     "cannot create a renderer for theme '%s'", name);
	rc = fymd_renderer_set_palette(r, palette);
	fymd_renderer_destroy(r);
	fyai_cfg_error_check(cfg, !rc, err_destroy,
			     "theme '%s' needs libfymd4c with palette support",
			     name);

	palettes = realloc(cfg->palettes,
			   (cfg->npalettes + 1) * sizeof(*palettes));
	fyai_cfg_error_check(cfg, palettes, err_destroy,
			     "cannot keep the palette of theme '%s'", name);
	cfg->palettes = palettes;
	cfg->palettes[cfg->npalettes++] = palette;
	cfg->palette_theme = fy_gb_intern_string(cfg->gb, name);
	cfg->palette_variant = fy_gb_intern_string(cfg->gb, variant);
	cfg->palette_ground = fy_gb_intern_string(cfg->gb, ground);
	cfg->palette_ansi = fy_gb_intern_string(cfg->gb, ansi);
	cfg->palette_color = color;
	return palette;

err_destroy:
	fypal_ctx_destroy(palette);
err_out:
	return NULL;
}

/*
 * Load the styling of cfg->theme. A theme of the auto variant takes
 * @auto_variant when it is set; else the terminal is asked.
 */
static void markdown_load_style(struct fyai_cfg *cfg, const char *auto_variant)
{
	char name[128];
	const char *variant;
	const struct fypal_term *term;
	uint32_t rgb;

	if (!markdown_theme_split(cfg->theme, name, sizeof(name), &variant))
		return;
	if (!strcmp(variant, "auto")) {
		/* An emulated agent terminal inherits the parent's theme variant. */
		if (auto_variant && *auto_variant)
			variant = auto_variant;
		else if (cfg->agent_child)
			variant = cfg->theme_variant && *cfg->theme_variant ?
				  cfg->theme_variant : "dark";
		else if (!markdown_color_enabled(cfg->color))
			variant = "dark";
		else if (markdown_emulated_variant())
			variant = markdown_emulated_variant();
		else {
			/* The measured background wins over stale environment hints.
			 * The probe runs once for the lifetime of the session. */
			term = fyai_terminal_probe(cfg);
			if (term->flags & FYPAL_TERM_BACKGROUND) {
				rgb = term->background;
				variant = (((rgb >> 16) & 0xff) * 299 +
					   ((rgb >> 8) & 0xff) * 587 +
					   (rgb & 0xff) * 114) / 1000 >= 128 ?
					  "light" : "dark";
			} else {
				variant = fypal_term_variant(term, NULL) ==
					  FYPAL_VARIANT_LIGHT ? "light" : "dark";
			}
		}
	}
	cfg->theme_variant = fy_gb_intern_string(cfg->gb, variant);
	cfg->palette = NULL;
	if (markdown_palette_theme(name)) {
		/* A palette theme styles the default Markdown theme. */
		cfg->markdown_theme = "default";
		cfg->palette = markdown_palette_create(cfg, name, variant);
	} else {
		cfg->markdown_theme = fy_gb_intern_string(cfg->gb, name);
	}
	memset(cfg->markdown_rev_on, 0, sizeof(cfg->markdown_rev_on));
	memset(cfg->markdown_rev_off, 0, sizeof(cfg->markdown_rev_off));
	cfg->markdown_rev_pending = 3;
}

bool fyai_markdown_scheme_changed(struct fyai_cfg *cfg, bool light)
{
	char name[128];
	const char *variant, *old;

	cfg->terminal.flags &= ~(FYPAL_TERM_BACKGROUND | FYPAL_TERM_SCHEME_LIGHT);
	cfg->terminal.flags |= FYPAL_TERM_SCHEME;
	if (light)
		cfg->terminal.flags |= FYPAL_TERM_SCHEME_LIGHT;
	if (cfg->agent_child || markdown_emulated_variant() ||
	    !markdown_color_enabled(cfg->color) || !cfg->theme ||
	    !markdown_theme_split(cfg->theme, name, sizeof(name), &variant) ||
	    strcmp(variant, "auto"))
		return false;
	old = cfg->theme_variant;
	return !old || strcmp(old, light ? "light" : "dark");
}

void fyai_markdown_load_style(struct fyai_cfg *cfg)
{
	markdown_load_style(cfg, NULL);
}

void fyai_markdown_load_style_as(struct fyai_cfg *cfg, const char *variant)
{
	markdown_load_style(cfg, variant);
}

bool markdown_theme_valid(const char *name)
{
	size_t i;
	size_t n;

	if (!name || !*name)
		return true;	/* NULL/empty => the library "default" */
	if (markdown_palette_theme(name))
		return true;
	n = fymd_theme_count();
	for (i = 0; i < n; i++)
		if (!strcmp(name, fymd_theme_name(i)))
			return true;
	return false;
}

/*
 * The embedded theme names, comma separated, into @buf. Queried from
 * libfymd4c so the list cannot drift from what markdown_theme_valid()
 * accepts - note only some themes carry a `-borderless` variant.
 */
const char *markdown_theme_names(char *buf, size_t bufsz)
{
	const char *name;
	size_t i, n, off;
	int rc;

	off = 0;
	n = fymd_theme_count();
	for (i = 0; i < n; i++) {
		rc = snprintf(buf + off, off < bufsz ? bufsz - off : 0,
			      "%s%s", off ? ", " : "", fymd_theme_name(i));
		if (rc <= 0)
			break;
		off += (size_t)rc;
		if (off >= bufsz)
			break;
	}
	/* The palette themes are selected by the same key. */
	for (i = 0; off < bufsz; i++) {
		name = fypal_builtin_theme_name(i);
		if (!name)
			break;
		rc = snprintf(buf + off, bufsz - off, "%s%s", off ? ", " : "",
			      name);
		if (rc <= 0)
			break;
		off += (size_t)rc;
	}
	if (bufsz)
		buf[bufsz - 1] = '\0';
	return buf;
}

/* The theme at @index: the libfymd4c themes, then the palette themes. */
static const char *markdown_theme_at(size_t index)
{
	size_t n;

	n = fymd_theme_count();
	if (index < n)
		return fymd_theme_name(index);
	return fypal_builtin_theme_name(index - n);
}

const char *const *markdown_theme_selectors(void)
{
	static const char *const variants[] = { "auto", "dark", "light" };
	static const char **selectors;
	const char **list;
	const char *name;
	size_t count, i, j, k;

	if (selectors)
		return selectors;
	for (count = 0; markdown_theme_at(count); count++)
		;
	list = calloc(count * 3 + 1, sizeof(*list));
	if (!list)
		return NULL;
	for (i = 0, k = 0; i < count; i++) {
		name = markdown_theme_at(i);
		for (j = 0; j < 3; j++) {
			if (asprintf((char **)&list[k], "%s:%s", name,
				     variants[j]) < 0) {
				while (k)
					free((char *)list[--k]);
				free(list);
				return NULL;
			}
			k++;
		}
	}
	selectors = list;
	return selectors;
}

bool markdown_reverse_pair(struct fyai_cfg *cfg, const char **on,
			   const char **off)
{
	int i = (cfg->theme_variant &&
		 !strcmp(cfg->theme_variant, "light")) ? 1 : 0;

	/* The pair of the user-turn card is probed on first use: a renderer
	 * is made for each, and most runs draw no card. */
	if (cfg->markdown_rev_pending & (1u << i)) {
		cfg->markdown_rev_pending &= ~(1u << i);
		markdown_probe_reverse(cfg, i, i ? "light" : "dark");
	}
	if (!cfg->markdown_rev_on[i] || !*cfg->markdown_rev_on[i])
		return false;
	*on = cfg->markdown_rev_on[i];
	*off = cfg->markdown_rev_off[i];
	return true;
}

enum fymd_image_align markdown_image_align(const struct fyai_cfg *fcfg)
{
	struct fymd_renderer *r = markdown_measurer_create(fcfg, 80);
	enum fymd_image_align align = FYMD_IMG_LEFT;

	if (r) {
		align = fymd_renderer_get_image_align(r);
		fymd_renderer_destroy(r);
	}
	return align;
}

bool markdown_available(struct fyai_cfg *fcfg)
{
	struct fymd_renderer_cfg cfg;
	struct fymd_renderer *r;

	markdown_renderer_cfg(fcfg, &cfg, false, "dark", 0);
	r = markdown_renderer_new(fcfg, &cfg);
	if (!r)
		return false;
	fymd_renderer_destroy(r);
	return true;
}

/*
 * A renderer for measuring at @width. One pass keeps it: a renderer per
 * fragment repeats the setup and drops the caches it builds.
 */
struct fymd_renderer *markdown_measurer_create(const struct fyai_cfg *fcfg,
					       size_t width)
{
	struct fymd_renderer_cfg cfg;

	if (!fcfg || !width || width > INT_MAX)
		return NULL;
	markdown_renderer_cfg((struct fyai_cfg *)fcfg, &cfg, false, "dark", 0);
	cfg.width = (int)width;
	return markdown_renderer_new(fcfg, &cfg);
}

int markdown_measure_rows(const struct fyai_cfg *fcfg, const char *text,
			  size_t len,
			  size_t width, size_t *rows)
{
	struct fymd_renderer *r;
	int rc;

	if (!rows)
		return -1;
	r = markdown_measurer_create(fcfg, width);
	if (!r)
		return -1;
	rc = fymd_measure_rows(r, text, len, rows);
	fymd_renderer_destroy(r);
	return rc;
}

char *markdown_lang_for_path(const char *path)
{
	if (!path || !*path)
		return NULL;
	return fymd_detect_language_for_path(path);
}

int markdown_renderer_start(struct fyai_cfg *fcfg,
			    struct markdown_renderer *renderer, bool color,
			    const char *theme)
{
	struct fymd_renderer_cfg cfg;

	memset(renderer, 0, sizeof(*renderer));
	renderer->cfg = fcfg;

	markdown_renderer_cfg(fcfg, &cfg, color, theme, 0);
	renderer->renderer = markdown_renderer_new(fcfg, &cfg);
	if (!renderer->renderer)
		return -1;
	renderer->active = true;
	return 0;
}

int markdown_renderer_push(struct markdown_renderer *renderer,
			   const char *text, size_t len,
			   struct markdown_update *update)
{
	struct fymd_update upd;
	char *stripped;
	int rc;

	if (!renderer->active)
		return -1;
	/* A document append holds the rows that open reasoning whole. */
	stripped = markdown_reasoning_strip(renderer->cfg, text, &len);
	rc = fymd_render_push(renderer->renderer, stripped ? stripped : text,
			      len, &upd);
	free(stripped);
	if (rc)
		return -1;
	update->backtrack = upd.backtrack;
	update->content = upd.content;
	update->content_len = upd.content_len;
	update->freeze = upd.freeze;
	return 0;
}

int markdown_renderer_finish(struct markdown_renderer *renderer,
			     struct fyai_buf *out)
{
	const char *s;
	size_t len;

	if (!renderer->active)
		return -1;
	if (fymd_render_finish(renderer->renderer, &s, &len))
		return -1;
	if (fyai_buf_reserve(out, out->len + len + 1))
		return -1;
	/* An empty finish may give no pointer: memcpy takes none that is NULL. */
	if (len)
		memcpy(out->data + out->len, s, len);
	out->len += len;
	out->data[out->len] = '\0';
	renderer->active = false;
	return 0;
}

void markdown_renderer_destroy(struct markdown_renderer *renderer)
{
	if (!renderer)
		return;
	if (renderer->renderer)
		fymd_renderer_destroy(renderer->renderer);
	memset(renderer, 0, sizeof(*renderer));
}

/*
 * Bound the renderer to @max_lines rendered terminal rows (head + omission
 * separator + tail), counted after wrapping/layout. A zero limit leaves the
 * renderer unbounded. The separator mirrors the "N more lines" trailer fyai
 * used to print by hand; the library substitutes the omitted-row count for %d.
 */
static void markdown_set_line_limit(struct fymd_renderer *r, size_t max_lines)
{
	struct fymd_line_limit_opts opts;

	if (!max_lines)
		return;
	memset(&opts, 0, sizeof(opts));
	opts.mode = FYMD_LLM_HEAD_TAIL;
	opts.max_lines = max_lines;
	opts.split = FYMD_LLS_BALANCED;
	opts.separator_format = "⋯ %d more lines";
	fymd_renderer_set_line_limit(r, &opts);
}

/* Render @text at the configured width, or unbounded when @nowrap is true. */
static int markdown_render_flags(struct fyai_cfg *fcfg, const char *text,
				 size_t len,
				 struct fyai_buf *out, bool color,
				 const char *theme, enum fymd_cfg_flags extra,
				 size_t max_lines, bool nowrap)
{
	struct fymd_renderer_cfg cfg;
	struct fymd_renderer *r;
	char *stripped;
	char *s;
	size_t slen;
	size_t before;
	size_t rlen;
	int rc;

	before = out->len;
	s = NULL;

	markdown_renderer_cfg(fcfg, &cfg, color, theme, extra);
	if (nowrap)
		cfg.width = FYMD_WIDTH_INF;
	r = markdown_renderer_new(fcfg, &cfg);
	if (!r)
		goto raw;
	markdown_set_line_limit(r, max_lines);
	rlen = len;
	stripped = markdown_reasoning_strip(fcfg, text, &rlen);
	rc = fymd_render(r, stripped ? stripped : text, rlen, &s, &slen);
	free(stripped);
	if (rc)
		goto raw_reset;
	if (fyai_buf_reserve(out, out->len + slen + 1))
		goto raw_reset;
	memcpy(out->data + out->len, s, slen);
	out->len += slen;
	out->data[out->len] = '\0';
	fymd_free(s);
	fymd_renderer_destroy(r);
	return 0;

raw_reset:
	fymd_free(s);
	fymd_renderer_destroy(r);
	out->len = before;
	if (out->data)
		out->data[out->len] = '\0';
raw:
	if (!fyai_buf_reserve(out, out->len + len + 1)) {
		memcpy(out->data + out->len, text, len);
		out->len += len;
		out->data[out->len] = '\0';
	}
	return -1;
}

int markdown_render(struct fyai_cfg *cfg, const char *text, size_t len,
		    struct fyai_buf *out, bool color, const char *theme)
{
	return markdown_render_flags(cfg, text, len, out, color, theme, 0, 0, false);
}

int markdown_render_row(struct fyai_cfg *cfg, const char *text, size_t len,
			struct fyai_buf *out, bool color, const char *theme)
{
	return markdown_render_flags(cfg, text, len, out, color, theme, 0, 0,
				     true);
}

struct markdown_margin_ctx {
	const char *first;
	const char *next;
};

static const char *markdown_margin_cb(void *userdata, size_t row)
{
	struct markdown_margin_ctx *m = userdata;

	return row ? m->next : m->first;
}

static int markdown_render_margins_flags(struct fyai_cfg *fcfg, const char *text,
					 size_t len, struct fyai_buf *out,
					 const char *first_margin,
					 const char *next_margin,
					 enum fymd_cfg_flags flags,
					 struct markdown_region **regionsp,
					 size_t *countp);

int markdown_render_margins(struct fyai_cfg *fcfg, const char *text, size_t len,
			    struct fyai_buf *out,
			    const char *first_margin,
			    const char *next_margin)
{
	return markdown_render_margins_flags(fcfg, text, len, out, first_margin,
					     next_margin, 0, NULL, NULL);
}

static int markdown_render_margins_flags(struct fyai_cfg *fcfg, const char *text,
					 size_t len, struct fyai_buf *out,
					 const char *first_margin,
					 const char *next_margin,
					 enum fymd_cfg_flags flags,
					 struct markdown_region **regionsp,
					 size_t *countp)
{
	struct markdown_margin_ctx margins = { first_margin, next_margin };
	struct fymd_renderer_cfg cfg;
	struct fymd_renderer *r;
	const struct fymd_region *rg;
	struct markdown_region *copy;
	size_t count, i;
	char *s = NULL;
	size_t slen = 0;

	if (regionsp) {
		*regionsp = NULL;
		*countp = 0;
	}
	markdown_renderer_cfg(fcfg, &cfg,
			      markdown_color_enabled(fcfg->color),
			      fcfg->theme_variant, flags);
	r = markdown_renderer_new(fcfg, &cfg);
	if (!r)
		return -1;
	if (fymd_render_with_margins(r, text, len, markdown_margin_cb, &margins,
				     &s, &slen)) {
		fymd_renderer_destroy(r);
		return -1;
	}
	/* The regions live in the renderer: copy them before it goes. */
	if (regionsp && !fymd_renderer_get_regions(r, &rg, &count) && count) {
		copy = calloc(count, sizeof(*copy));
		for (i = 0; copy && i < count; i++) {
			copy[i].id = strdup(rg[i].id);
			copy[i].row = rg[i].row;
			copy[i].col = rg[i].col;
			copy[i].width = rg[i].width;
			if (!copy[i].id) {
				markdown_regions_free(copy, i);
				copy = NULL;
			}
		}
		if (copy) {
			*regionsp = copy;
			*countp = count;
		}
	}
	if (fyai_buf_reserve(out, out->len + slen + 1)) {
		fymd_free(s);
		fymd_renderer_destroy(r);
		return -1;
	}
	memcpy(out->data + out->len, s, slen);
	out->len += slen;
	out->data[out->len] = '\0';
	fymd_free(s);
	fymd_renderer_destroy(r);
	return 0;
}

/*
 * Build a tool-state margin as wide as the gutter. Every frame of a blinking
 * indicator has that width, so the title row does not move. The caller owns
 * the result.
 */
char *markdown_indicator_margin(const struct fyai_cfg *cfg,
				struct fymd_renderer *r,
				enum fymd_indicator_state state, size_t frame,
				unsigned int *interval_msp)
{
	const char *glyph, *on, *off;
	char *margin;
	size_t len;
	unsigned int interval_ms;
	int cols;
	int rc;

	if (!r)
		return strdup(markdown_gutter_blank(cfg));
	rc = fymd_renderer_get_indicator(r, state, frame, &glyph, &on, &off,
					 &interval_ms);
	if (rc)
		return NULL;
	cols = markdown_gutter_cols(cfg);
	len = strlen(on) + strlen(glyph) + strlen(off) + (size_t)cols + 1;
	margin = malloc(len);
	if (!margin)
		return NULL;
	markdown_gutter_mark(on, glyph, off, cols, margin, len);
	if (interval_msp)
		*interval_msp = interval_ms;
	return margin;
}

/* Build a tool-state margin with a temporary renderer. */
char *markdown_indicator_margin_cfg(struct fyai_cfg *fcfg,
				    enum fymd_indicator_state state)
{
	struct fymd_renderer_cfg cfg;
	struct fymd_renderer *r;
	char *margin;

	markdown_renderer_cfg(fcfg, &cfg, markdown_color_enabled(fcfg->color),
			      fcfg->theme_variant, 0);
	r = markdown_renderer_new(fcfg, &cfg);
	if (!r)
		return strdup(markdown_gutter_blank(fcfg));
	margin = markdown_indicator_margin(fcfg, r, state, 0, NULL);
	fymd_renderer_destroy(r);
	return margin;
}

/*
 * Render a marked tool title and its failure cause. Add the cause after the
 * Markdown render because Markdown cannot select its terminal color.
 */
void markdown_regions_free(struct markdown_region *regions, size_t count)
{
	size_t i;

	for (i = 0; regions && i < count; i++)
		free(regions[i].id);
	free(regions);
}

char *markdown_ui_escape(const char *text)
{
	const char *p, *hit;
	char *copy, *o;
	size_t n = 0;

	if (!text)
		return NULL;
	for (p = text; (hit = strstr(p, "<fy-")); p = hit + 4)
		n++;
	copy = malloc(strlen(text) + n * 3 + 1);
	if (!copy)
		return NULL;
	for (o = copy, p = text; (hit = strstr(p, "<fy-")); p = hit + 1) {
		memcpy(o, p, (size_t)(hit - p));
		o += hit - p;
		memcpy(o, "&lt;", 4);
		o += 4;
	}
	strcpy(o, p);
	return copy;
}

int markdown_render_margins_ui(struct fyai_cfg *cfg, const char *text,
			       size_t len, struct fyai_buf *out,
			       const char *first_margin,
			       const char *next_margin,
			       struct markdown_region **regionsp,
			       size_t *countp)
{
	return markdown_render_margins_flags(cfg, text, len, out, first_margin,
					     next_margin, FYMD_RF_UI, regionsp,
					     countp);
}

static int markdown_render_tool_head_(struct fyai_cfg *cfg, const char *title,
				      size_t len, const char *cause,
				      const struct fyai_tool_meter *meter,
				      const char *first_margin,
				      const char *next_margin,
				      struct fyai_buf *out,
				      struct markdown_region **regionsp,
				      size_t *countp);

int markdown_render_tool_head(struct fyai_cfg *cfg, const char *title,
			      size_t len, const char *cause,
			      const struct fyai_tool_meter *meter,
			      const char *first_margin, const char *next_margin,
			      struct fyai_buf *out)
{
	return markdown_render_tool_head_(cfg, title, len, cause, meter,
					  first_margin, next_margin, out, NULL,
					  NULL);
}

int markdown_render_tool_head_ui(struct fyai_cfg *cfg, const char *title,
				 size_t len, const char *cause,
				 const struct fyai_tool_meter *meter,
				 const char *first_margin,
				 const char *next_margin,
				 struct fyai_buf *out,
				 struct markdown_region **regionsp,
				 size_t *countp)
{
	return markdown_render_tool_head_(cfg, title, len, cause, meter,
					  first_margin, next_margin, out,
					  regionsp, countp);
}

/* The cells of the bar of a window, and the eighths of a cell. */
#define MARKDOWN_METER_CELLS	10
#define MARKDOWN_METER_EIGHTHS	(MARKDOWN_METER_CELLS * 8)

/* Write @text between the on and off sequences of @role. */
static int markdown_meter_part(const struct fyai_cfg *cfg, bool color,
			       const char *role, const char *fallback,
			       const char *text, struct fyai_buf *out)
{
	int rc;

	rc = fyai_buf_append(out, color ?
			     markdown_role_on(cfg, role, fallback) : "");
	if (!rc)
		rc = fyai_buf_append(out, text);
	if (!rc)
		rc = fyai_buf_append(out, color ?
			markdown_role_off(cfg, role, FYAI_ANSI_RESET) : "");
	return rc;
}

/* Write @text as UI Markdown in the palette role @role. */
static int markdown_meter_part_ui(const char *role, const char *text,
				  struct fyai_buf *out)
{
	char *esc = markdown_ui_escape(text);
	int rc;

	if (!esc)
		return -1;
	rc = fyai_buf_append(out, "<fy-role name=\"") ||
	     fyai_buf_append(out, role) || fyai_buf_append(out, "\">") ||
	     fyai_buf_append(out, esc) || fyai_buf_append(out, "</fy-role>");
	free(esc);
	return rc;
}

/* One part of the bar: SGR escapes, or the role tags of UI Markdown. */
static int markdown_meter_emit(const struct fyai_cfg *cfg, bool color, bool ui,
			       const char *role, const char *fallback,
			       const char *text, struct fyai_buf *out)
{
	return ui ? markdown_meter_part_ui(role, text, out) :
		    markdown_meter_part(cfg, color, role, fallback, text, out);
}

/*
 * Glyph for a cell covered @part eighths from one edge: @side is "end" when
 * the filled portion starts at the left edge (where the window ends) and
 * "start" when it covers the right edge (where the window starts). A theme
 * without a partial glyph falls back to its fill glyph.
 */
static const char *markdown_meter_partial(const struct fyai_cfg *cfg,
					  const char *side, long long part)
{
	static const char *const ends[8] = {
		NULL, "\u258f", "\u258e", "\u258d", "\u258c", "\u258b",
		"\u258a", "\u2589",
	};
	const char *glyph;
	char name[32];

	snprintf(name, sizeof(name), "tool.meter.%s.%lld", side, part);
	glyph = markdown_glyph(cfg, name, NULL);
	if (!glyph)
		glyph = markdown_glyph(cfg, "tool.meter.fill", NULL);
	if (glyph)
		return glyph;
	/*
	 * Unicode block elements provide only a half and an eighth growing
	 * from the right edge.
	 */
	if (!strcmp(side, "start"))
		return part >= 4 ? "\u2590" : "\u2595";
	return ends[part];
}

/*
 * Glyph for cell @c of the bar for window [@s, @e) in eighths of a cell.
 * A partially covered cell uses a partial-block glyph.
 */
static const char *markdown_meter_cell(const struct fyai_cfg *cfg, bool ascii,
				       long long s, long long e, int c,
				       bool *fill)
{
	long long lo = (long long)c * 8, hi = lo + 8;
	long long from = s > lo ? s : lo, to = e < hi ? e : hi;
	long long part = to > from ? to - from : 0;

	*fill = part >= (ascii ? 4 : 1);
	if (part >= 8 || (ascii && part >= 4))
		return markdown_glyph(cfg, "tool.meter.fill",
				      ascii ? "#" : "\u2588");
	if (!*fill)
		return markdown_glyph(cfg, "tool.meter.track", ascii ? "." : " ");
	/* The window starts in this cell when it covers its right side. */
	return markdown_meter_partial(cfg, from > lo && to == hi ? "start" :
				      "end", part);
}

/* Return @role if the theme defines it, otherwise @alt so @alt keeps its color. */
static const char *markdown_meter_role(const struct fyai_cfg *cfg,
				       const char *role, const char *alt)
{
	const struct fypal_role *r;

	if (!cfg || !cfg->palette)
		return role;
	r = fypal_ctx_role(cfg->palette, role);
	return r && !strcmp(fypal_role_name(r), role) ? role : alt;
}

/* The bar of the window [@s, @e) of @total. */
static int markdown_meter_bar(const struct fyai_cfg *cfg, bool color, bool ui,
			      long long s, long long e, long long total,
			      struct fyai_buf *out)
{
	bool ascii = markdown_ascii(cfg), fill;
	const char *glyph;
	long long a, b;
	int c, rc;

	a = s * MARKDOWN_METER_EIGHTHS / total;
	b = (e * MARKDOWN_METER_EIGHTHS + total - 1) / total;
	/* A window is never too small to see. */
	if (b <= a)
		b = a + 1;
	rc = markdown_meter_emit(cfg, color, ui, "tool.meter.edge", FYAI_ANSI_DIM,
		markdown_glyph(cfg, "tool.meter.left", ascii ? "|" : "\u2595"),
		out);
	for (c = 0; !rc && c < MARKDOWN_METER_CELLS; c++) {
		glyph = markdown_meter_cell(cfg, ascii, a, b, c, &fill);
		rc = markdown_meter_emit(cfg, color, ui,
			fill ? "tool.meter.fill" : "tool.meter.track",
			fill ? FYAI_ANSI_CYAN : FYAI_ANSI_DIM, glyph, out);
	}
	if (!rc)
		rc = markdown_meter_emit(cfg, color, ui, "tool.meter.edge",
			FYAI_ANSI_DIM, markdown_glyph(cfg, "tool.meter.right",
						      ascii ? "|" : "\u258f"),
			out);
	return rc;
}

int markdown_progress_bar(const struct fyai_cfg *cfg, int percent,
			  struct fyai_buf *out)
{
	if (percent < 0)
		return 0;
	if (percent > 100)
		percent = 100;
	return markdown_meter_bar(cfg, markdown_color_enabled(cfg->color), false,
				  0, percent, 100, out);
}

int markdown_progress_bar_ui(const struct fyai_cfg *cfg, int percent,
			    struct fyai_buf *out)
{
	if (percent < 0)
		return 0;
	if (percent > 100)
		percent = 100;
	return markdown_meter_bar(cfg, true, true, 0, percent, 100, out);
}

/* Append @m after a space: a window label and bar, or diff line counts. */
static int markdown_tool_meter(const struct fyai_cfg *cfg,
			       const struct fyai_tool_meter *m,
			       struct fyai_buf *out)
{
	const char *dash = markdown_ascii(cfg) ? "-" : "\u2013";
	const char *minus = markdown_ascii(cfg) ? "-" : "\u2212";
	bool color = markdown_color_enabled(cfg->color);
	char text[96], a[24], b[24], n[24];
	int rc;

	switch (m->kind) {
	case FYAI_TOOL_METER_DIFF:
		rc = 0;
		if (m->added) {
			snprintf(text, sizeof(text), " +%lld", m->added);
			rc = markdown_meter_part(cfg, color,
				markdown_meter_role(cfg, "tool.meter.add",
						    "diff.lineno.add"),
				FYAI_ANSI_GREEN, text, out);
		}
		if (!rc && m->removed) {
			snprintf(text, sizeof(text), " %s%lld", minus,
				 m->removed);
			rc = markdown_meter_part(cfg, color,
				markdown_meter_role(cfg, "tool.meter.del",
						    "diff.lineno.del"),
				FYAI_ANSI_RED, text, out);
		}
		return rc;
	case FYAI_TOOL_METER_LINES:
		if (m->first == 1 && m->last == m->total)
			snprintf(text, sizeof(text), " %lld line%s ", m->total,
				 m->total == 1 ? "" : "s");
		else if (m->first == m->last)
			snprintf(text, sizeof(text), " line %lld of %lld ",
				 m->first, m->total);
		else
			snprintf(text, sizeof(text), " lines %lld%s%lld of %lld ",
				 m->first, dash, m->last, m->total);
		rc = markdown_meter_part(cfg, color, "tool.meter.label",
					 FYAI_ANSI_DIM, text, out);
		return rc ? rc : markdown_meter_bar(cfg, color, false, m->first - 1,
						    m->last, m->total, out);
	case FYAI_TOOL_METER_BYTES:
		fyai_size_label(a, sizeof(a), m->first);
		fyai_size_label(b, sizeof(b), m->last);
		fyai_size_label(n, sizeof(n), m->total);
		snprintf(text, sizeof(text), " %s%s%s of %s ", a, dash, b, n);
		rc = markdown_meter_part(cfg, color, "tool.meter.label",
					 FYAI_ANSI_DIM, text, out);
		return rc ? rc : markdown_meter_bar(cfg, color, false, m->first,
						    m->last, m->total, out);
	case FYAI_TOOL_METER_NONE:
		break;
	}
	return 0;
}

static int markdown_render_tool_head_(struct fyai_cfg *cfg, const char *title,
				      size_t len, const char *cause,
				      const struct fyai_tool_meter *meter,
				      const char *first_margin,
				      const char *next_margin,
				      struct fyai_buf *out,
				      struct markdown_region **regionsp,
				      size_t *countp)
{
	const char *on, *off, *glyph;
	bool color, shown;
	size_t need;
	int rc;

	if (regionsp)
		rc = markdown_render_margins_ui(cfg, title, len, out,
						first_margin, next_margin,
						regionsp, countp);
	else
		rc = markdown_render_margins(cfg, title, len, out,
					     first_margin, next_margin);
	if (rc)
		return -1;
	shown = fyai_tool_meter_shown(meter);
	if (!shown && (!cause || !*cause))
		return 0;
	while (out->len && out->data[out->len - 1] == '\n')
		out->len--;
	if (shown && markdown_tool_meter(cfg, meter, out))
		return -1;
	if (!cause || !*cause)
		return fyai_buf_append(out, "\n");
	color = markdown_color_enabled(cfg->color);
	on = color ? markdown_role_on(cfg, "tool.fail", FYAI_ANSI_RED) : "";
	off = color ? markdown_role_off(cfg, "tool.fail", FYAI_ANSI_RESET) : "";
	/* A palette theme marks the cause with a glyph. */
	glyph = markdown_glyph(cfg, "tool.cause", NULL);
	need = out->len + strlen(on) + (glyph ? strlen(glyph) + 1 : 0) +
	       strlen(cause) + strlen(off) + 3;
	if (fyai_buf_reserve(out, need))
		return -1;
	out->len += (size_t)snprintf(out->data + out->len, need - out->len,
				     " %s%s%s%s%s\n", on, glyph ? glyph : "",
				     glyph ? " " : "", cause, off);
	return 0;
}

int markdown_render_reverse(struct fyai_cfg *cfg, const char *text, size_t len,
			    struct fyai_buf *out, bool color,
			    const char *theme)
{
	return markdown_render_flags(cfg, text, len, out, color, theme,
				     FYMD_RF_REVERSE | FYMD_RF_UI, 0, false);
}

static int markdown_fprint(FILE *fp, const char *text, struct fyai_cfg *cfg,
			   size_t max_lines, enum fymd_cfg_flags extra)
{
	struct fyai_buf out = {0};
	bool color;
	size_t start;
	size_t end;
	int rc;

	start = 0;
	color = markdown_color_enabled(cfg->color);
	fflush(fp);
	rc = markdown_render_flags(cfg, text, strlen(text), &out, color,
				   cfg->theme_variant, extra, max_lines, false);
	end = out.len;
	if (rc) {
		/* Fallback: raw input was appended, emit it untouched. */
		if (out.len)
			fwrite(out.data, 1, out.len, fp);
		fflush(fp);
		free(out.data);
		return rc;
	}
	while (start < out.len && (out.data[start] == '\n' ||
				   out.data[start] == '\r'))
		start++;
	/*
	 * libfymd4c terminates its output with a trailing blank line
	 * (content '\n' plus a document-final '\n'). Trim the surplus so a
	 * rendered view ends exactly where its content does.
	 */
	while (end > start && (out.data[end - 1] == '\n' ||
			       out.data[end - 1] == '\r'))
		end--;
	if (end > start)
		fwrite(out.data + start, 1, end - start, fp);
	fputc('\n', fp);
	fflush(fp);
	free(out.data);
	return rc;
}

int fyai_print_markdown_limited(const char *text, struct fyai_cfg *cfg,
				size_t max_lines)
{
	return markdown_fprint(stdout, text, cfg, max_lines, 0);
}

int fyai_fprint_markdown(FILE *fp, const char *text, struct fyai_cfg *cfg,
			 enum fymd_cfg_flags extra)
{
	return markdown_fprint(fp, text, cfg, 0, extra);
}

/*
 * Render @text as a single fenced block through libfymd4c's fenced-block
 * renderer, bypassing Markdown parsing. Tool output is presented without the
 * theme's fence decoration (rules/margin): FYMD_FBF_HIGHLIGHT alone emits the
 * highlighted content, so no FYMD_FBF_STYLE decoration frames it. @lang selects
 * the highlighter language (NULL/empty => a plain, unhighlighted block, used for
 * tool errors); @template_vars supplies {key} values for any decoration
 * templates that remain, and may be fy_invalid. The rendered rows are bounded to
 * @max_lines (0 => unbounded) with the same head/tail viewport as
 * fyai_print_markdown_limited(). ANSI is appended to @out; on failure the raw
 * text is appended instead and -1 returned.
 */
static int markdown_render_fenced_limit(struct fyai_cfg *fcfg,
					const char *text, size_t len,
					const char *lang,
					fy_generic template_vars,
					size_t max_lines, size_t head,
					struct fyai_buf *out, bool color,
					enum fymd_cfg_flags extra);

/*
 * Keep the first @head rows that @out holds from @start, and a row that
 * counts the rest, when more than @head + 1 rows stand there: as many rows
 * as a cap of @head + 1 measures. Styling ends before the count.
 */
static int markdown_cut_head(struct fyai_buf *out, size_t start, size_t head)
{
	size_t i, rows = 0, cut = 0, total = 0;
	char sep[64];
	int n;

	for (i = start; i < out->len; i++)
		if (out->data[i] == '\n')
			total++;
	if (out->len > start && out->data[out->len - 1] != '\n')
		total++;
	if (total <= head + 1)
		return 0;
	for (i = start; i < out->len && rows < head; i++)
		if (out->data[i] == '\n' && ++rows == head)
			cut = i + 1;
	n = snprintf(sep, sizeof(sep), "\x1b[0m\xe2\x8b\xaf %zu more lines\n",
		     total - head);
	if (n < 0 || (size_t)n >= sizeof(sep))
		return -1;
	out->len = cut;
	out->data[out->len] = '\0';
	return fyai_buf_append(out, sep);
}

static int markdown_render_fenced(struct fyai_cfg *fcfg, const char *text,
				  size_t len, const char *lang,
				  fy_generic template_vars, size_t max_lines,
				  struct fyai_buf *out, bool color,
				  enum fymd_cfg_flags extra)
{
	return markdown_render_fenced_limit(fcfg, text, len, lang,
					    template_vars, max_lines, 0, out,
					    color, extra);
}

/* With @head above zero, only the first @head rows and a count of the rest. */
static int markdown_render_fenced_limit(struct fyai_cfg *fcfg,
					const char *text, size_t len,
					const char *lang,
					fy_generic template_vars,
					size_t max_lines, size_t head,
					struct fyai_buf *out, bool color,
					enum fymd_cfg_flags extra)
{
	struct fymd_fenced_block_opts opts;
	struct fymd_renderer_cfg cfg;
	struct fymd_renderer *r;
	char *s;
	size_t slen;
	size_t before;

	before = out->len;
	s = NULL;

	markdown_renderer_cfg(fcfg, &cfg, color, fcfg->theme_variant, extra);
	r = markdown_renderer_new(fcfg, &cfg);
	if (!r)
		goto raw;
	if (!head)
		markdown_set_line_limit(r, max_lines);

	/*
	 * Render the raw content frameless (highlighting only, no theme fence
	 * rules or margin) at column 0. fyai decorates it manually - a uniform
	 * indent applied by the callers below - so content and the row-limit
	 * separator line up, in both one-shot and progressive rendering.
	 */
	memset(&opts, 0, sizeof(opts));
	opts.language = lang;
	opts.flags = (lang && *lang) ? FYMD_FBF_HIGHLIGHT : 0;
	opts.template_vars = template_vars;

	if (fymd_render_fenced_block(r, text, len, &opts, &s, &slen))
		goto raw_reset;
	if (fyai_buf_reserve(out, out->len + slen + 1))
		goto raw_reset;
	memcpy(out->data + out->len, s, slen);
	out->len += slen;
	out->data[out->len] = '\0';
	fymd_free(s);
	fymd_renderer_destroy(r);
	if (head && markdown_cut_head(out, before, head))
		return -1;
	return 0;

raw_reset:
	fymd_free(s);
	fymd_renderer_destroy(r);
	out->len = before;
	if (out->data)
		out->data[out->len] = '\0';
raw:
	if (!fyai_buf_reserve(out, out->len + len + 1)) {
		memcpy(out->data + out->len, text, len);
		out->len += len;
		out->data[out->len] = '\0';
	}
	return -1;
}

int fyai_render_fenced_head(struct fyai_cfg *cfg, const char *text,
			    size_t len, const char *lang, size_t head,
			    struct fyai_buf *out)
{
	return markdown_render_fenced_limit(cfg, text, len, lang, fy_invalid,
					    0, head, out,
					    markdown_color_enabled(cfg->color),
					    0);
}

int fyai_render_fenced_buffer(struct fyai_cfg *cfg, const char *text,
			      size_t len, const char *lang,
			      struct fyai_buf *out,
			      enum fymd_cfg_flags extra)
{
	return markdown_render_fenced(cfg, text, len, lang, fy_invalid, 0, out,
				      markdown_color_enabled(cfg->color),
				      extra);
}

void fyai_fwrite_indented(FILE *fp, const char *ind, const char *data,
			  size_t len)
{
	size_t ilen = ind ? strlen(ind) : 0;
	size_t ls;
	size_t i;

	for (ls = 0, i = 0; i < len; i++) {
		if (data[i] != '\n')
			continue;
		if (i > ls && ilen)		/* prefix non-empty lines only */
			fwrite(ind, 1, ilen, fp);
		fwrite(data + ls, 1, i - ls + 1, fp);
		ls = i + 1;
	}
	if (ls < len) {
		if (ilen)
			fwrite(ind, 1, ilen, fp);
		fwrite(data + ls, 1, len - ls, fp);
	}
}

/* Append marked rows to @out. */
static int buffer_append_marked(struct fyai_ctx *ctx,
				struct fyai_buf *out, const char *indent,
				const char *data, size_t len)
{
	char mark[FYAI_GLYPH_MAX];
	const char *pfx;
	size_t rows;
	size_t start;
	size_t i;
	int rc;

	markdown_tool_marker(ctx->cfg, mark, sizeof(mark));
	for (rows = 0, start = 0, i = 0; i <= len; i++) {
		if (i < len && data[i] != '\n')
			continue;
		pfx = rows ? FYAI_TOOL_MARKER_PAD : mark;
		rc = fyai_buf_append(out, indent ? indent : "");
		fyai_error_check(ctx, !rc, out, "could not append the tool indent");
		rc = fyai_buf_append(out, pfx);
		fyai_error_check(ctx, !rc, out, "could not append the tool marker");
		rc = fyai_buf_append_line(out, data + start, i - start);
		fyai_error_check(ctx, !rc, out, "could not append a tool row");
		start = i + 1;
		rows++;
	}
	return 0;
out:
	return -1;
}

static int markdown_fenced_marked(struct fyai_ctx *ctx, const char *text,
				  size_t len, const char *lang,
				  size_t max_lines, size_t head,
				  const char *indent, struct fyai_buf *out);

int fyai_render_fenced_marked(struct fyai_ctx *ctx, const char *text,
			      size_t len, const char *lang, size_t max_lines,
			      const char *indent, struct fyai_buf *out)
{
	return markdown_fenced_marked(ctx, text, len, lang, max_lines, 0,
				      indent, out);
}

int fyai_render_fenced_marked_head(struct fyai_ctx *ctx, const char *text,
				   size_t len, const char *lang, size_t head,
				   const char *indent, struct fyai_buf *out)
{
	return markdown_fenced_marked(ctx, text, len, lang, 0, head, indent,
				      out);
}

static int markdown_fenced_marked(struct fyai_ctx *ctx, const char *text,
				  size_t len, const char *lang,
				  size_t max_lines, size_t head,
				  const char *indent, struct fyai_buf *out)
{
	struct fyai_buf rendered = {0};
	size_t start;
	size_t end;
	int saved;
	int rc;

	if (!len)
		return 0;
	/* Reserve the per-row indent and marker. */
	saved = fyai_width_reserve_begin(ctx->cfg,
					 fyai_indent_cols(indent) +
					 FYAI_TOOL_MARKER_WIDTH);
	rc = markdown_render_fenced_limit(ctx->cfg, text, len, lang,
					  fy_invalid, max_lines, head,
					  &rendered,
					  markdown_color_enabled(ctx->cfg->color),
					  0);
	fyai_width_reserve_end(ctx->cfg, saved);
	fyai_error_check(ctx, !rc, out, "could not render the tool body");
	start = 0;
	end = rendered.len;
	while (start < end && (rendered.data[start] == '\n' ||
			       rendered.data[start] == '\r'))
		start++;
	while (end > start && (rendered.data[end - 1] == '\n' ||
			       rendered.data[end - 1] == '\r'))
		end--;
	rc = buffer_append_marked(ctx, out, indent, rendered.data + start,
				  end - start);
	fyai_error_check(ctx, !rc, out, "could not mark the tool body");
	free(rendered.data);
	return 0;
out:
	free(rendered.data);
	return -1;
}

static int markdown_print_body(struct fyai_sink *sink, struct fyai_cfg *cfg,
			       const char *text, size_t len, bool ui)
{
	struct fyai_buf out = {0};
	const char *indent = markdown_tool_output_indent(cfg);
	char *indented = NULL;
	size_t ilen = 0, start = 0, end;
	FILE *mf;
	int saved, rc;

	if (!len)
		return 0;
	saved = fyai_width_reserve_begin(cfg, fyai_indent_cols(indent));
	if (ui)
		rc = markdown_render_margins_ui(cfg, text, len, &out, "", "",
						NULL, NULL);
	else
		rc = markdown_render(cfg, text, len, &out,
				     markdown_color_enabled(cfg->color),
				     cfg->theme_variant);
	fyai_width_reserve_end(cfg, saved);
	if (rc || !out.data) {
		free(out.data);
		return -1;
	}
	end = out.len;
	while (start < end && (out.data[start] == '\n' || out.data[start] == '\r'))
		start++;
	while (end > start && (out.data[end - 1] == '\n' ||
			       out.data[end - 1] == '\r'))
		end--;
	if (end > start) {
		mf = open_memstream(&indented, &ilen);
		if (mf) {
			fyai_fwrite_indented(mf, indent, out.data + start,
					     end - start);
			fclose(mf);
			(void)fyai_sink_write(sink, FYAI_SINK_TRANSCRIPT,
					      indented, ilen);
			free(indented);
		}
	}
	(void)fyai_sink_write(sink, FYAI_SINK_TRANSCRIPT, "\n", 1);
	free(out.data);
	return 0;
}

int fyai_print_markdown_body(struct fyai_sink *sink, struct fyai_cfg *cfg,
			     const char *text, size_t len)
{
	return markdown_print_body(sink, cfg, text, len, false);
}

int fyai_print_markdown_body_ui(struct fyai_sink *sink, struct fyai_cfg *cfg,
				const char *text, size_t len)
{
	return markdown_print_body(sink, cfg, text, len, true);
}

int fyai_print_fenced(struct fyai_sink *sink, struct fyai_cfg *cfg,
		      const char *text, size_t len,
		      const char *lang, fy_generic template_vars,
		      size_t max_lines)
{
	struct fyai_buf out = {0};
	char *indented = NULL;
	size_t ilen = 0;
	FILE *mf;
	const char *indent;
	bool color;
	size_t start;
	size_t end;
	int saved;
	int rc;

	if (!len)
		return 0;
	start = 0;
	color = markdown_color_enabled(cfg->color);
	/* Reserve columns for the indent added after rendering. */
	indent = markdown_tool_output_indent(cfg);
	saved = fyai_width_reserve_begin(cfg, fyai_indent_cols(indent));
	rc = markdown_render_fenced(cfg, text, len, lang, template_vars,
				    max_lines, &out, color, 0);
	fyai_width_reserve_end(cfg, saved);
	end = out.len;
	if (rc) {
		if (out.len)
			(void)fyai_sink_write(sink, FYAI_SINK_TRANSCRIPT,
					      out.data, out.len);
		free(out.data);
		return rc;
	}
	while (start < out.len && (out.data[start] == '\n' ||
				   out.data[start] == '\r'))
		start++;
	while (end > start && (out.data[end - 1] == '\n' ||
			       out.data[end - 1] == '\r'))
		end--;
	if (end > start) {
		mf = open_memstream(&indented, &ilen);
		if (mf) {
			fyai_fwrite_indented(mf, indent, out.data + start,
					     end - start);
			fclose(mf);
			(void)fyai_sink_write(sink, FYAI_SINK_TRANSCRIPT,
					      indented, ilen);
			free(indented);
		}
	}
	(void)fyai_sink_write(sink, FYAI_SINK_TRANSCRIPT, "\n", 1);
	free(out.data);
	return rc;
}

/* Bytes of the common prefix of @a and @b that end on a complete line (the last
 * shared newline). The tail past this point is what a progressive update must
 * repaint. */
size_t fyai_common_complete_lines(const char *a, size_t alen,
				  const char *b, size_t blen)
{
	size_t i = 0;
	size_t last_nl = 0;

	while (i < alen && i < blen && a[i] == b[i]) {
		if (a[i] == '\n')
			last_nl = i + 1;
		i++;
	}
	return last_nl;
}

size_t fyai_count_newlines(const char *data, size_t len)
{
	size_t i;
	size_t n = 0;

	for (i = 0; i < len; i++)
		if (data[i] == '\n')
			n++;
	return n;
}

/*
 * Start a progressive fenced work band. Keep its source for each bounded
 * render and for the final render after a resize.
 */
int fyai_fenced_stream_start(struct fyai_fenced_stream *fs, struct fyai_ctx *ctx,
			     struct fyai_cfg *cfg,
			     const char *lang, size_t max_lines,
			     const char *indent, FILE *fp, bool live)
{
	struct fymd_renderer_cfg rcfg;
	int rc;

	memset(fs, 0, sizeof(*fs));
	fs->ctx = ctx;
	markdown_renderer_cfg_indented(cfg, &rcfg, 0,
				       fyai_indent_cols(indent));
	fs->r = markdown_renderer_new(cfg, &rcfg);
	if (!fs->r)
		return -1;
	markdown_set_line_limit(fs->r, max_lines);
	/* Record the width used to wrap these rows. */
	fs->render_cols = markdown_effective_width(cfg);
	fs->lang = lang;
	fs->indent = indent;
	fs->max_lines = max_lines;
	fs->fp = fp;
	fs->live = live;
	fs->active = true;
	/* Keep recent line starts for a bounded live stream. */
	if (live && max_lines) {
		fs->mark_cap = max_lines * 4 + 16;
		fs->marks = calloc(fs->mark_cap, sizeof(*fs->marks));
		fyai_error_check(ctx, fs->marks, err_out,
				 "could not allocate the live Markdown window");
	}
	rc = fyai_fenced_stream_set_indicator(fs, FYMD_INDICATOR_PENDING, 0);
	fyai_error_check(ctx, !rc, err_out,
			 "could not set the Markdown activity indicator");
	return 0;

err_out:
	free(fs->marks);
	fymd_renderer_destroy(fs->r);
	memset(fs, 0, sizeof(*fs));
	return -1;
}

int fyai_markdown_quote_stream_start(struct fyai_fenced_stream *fs,
				     struct fyai_ctx *ctx,
				     struct fyai_cfg *cfg, size_t max_lines,
				     FILE *fp, bool live)
{
	if (fyai_fenced_stream_start(fs, ctx, cfg, NULL, max_lines, NULL,
				     fp, live))
		return -1;
	fs->markdown_quote = true;
	return 0;
}

/* Remove the redundant state mark from a sub-agent's live region. */
void fyai_fenced_stream_clear_indicator(struct fyai_fenced_stream *fs)
{
	if (!fs)
		return;
	free(fs->first_margin);
	fs->first_margin = NULL;
	fs->indicator_state = FYMD_INDICATOR_SUCCESS;
	fs->indicator_interval_ms = 0;
}

int fyai_fenced_stream_set_indicator(struct fyai_fenced_stream *fs,
				     enum fymd_indicator_state state,
				     size_t frame)
{
	unsigned int interval_ms = 0;
	char *margin;

	/* The margin is as wide as the gutter, as every other title row. */
	margin = markdown_indicator_margin(fyai_fenced_stream_ctx(fs)->cfg,
					   fs->r, state, frame, &interval_ms);
	if (!margin)
		return -1;
	free(fs->first_margin);
	fs->first_margin = margin;
	fs->indicator_state = state;
	fs->indicator_frame = frame;
	fs->indicator_interval_ms = interval_ms;
	return 0;
}

/*
 * A stream paints a band, not its file: under a display, with a band of its
 * own, or with no file, as a stream of a worker whose band only a remote
 * client draws.
 */
static bool fenced_stream_banded(const struct fyai_fenced_stream *fs)
{
	return fyai_ui_active(fyai_fenced_stream_ctx(fs)) || fs->band || !fs->fp;
}


static void fenced_stream_band_update(struct fyai_fenced_stream *fs);
static int fenced_stream_render(struct fyai_fenced_stream *fs);

/* Remove the timer that the stream owns. */
static void fenced_stream_flush_disarm(struct fyai_fenced_stream *fs)
{
	if (!fs->flush_src)
		return;
	fyai_event_source_remove(fs->flush_src);
	fs->flush_src = NULL;
}

/* Render data that arrived during the throttle interval. */
static enum fyai_event_action fenced_stream_flush_timer(const struct fyai_event *ev)
{
	struct fyai_fenced_stream *fs = ev->userdata;

	fyai_event_source_remove(ev->src);
	fs->flush_src = NULL;
	if (fs->active && fs->render_pending)
		(void)fenced_stream_render(fs);
	return FYAIEA_CONTINUE;
}

/* Schedule a render for the end of the throttle interval. */
static int fenced_stream_flush_arm(struct fyai_fenced_stream *fs)
{
	struct fyai_event_loop *el;
	fyai_event_ms_t delay;
	int rc;

	assert(fs && fyai_fenced_stream_ctx(fs));
	if (fs->flush_src)
		return 0;
	el = fyai_ctx_loop(fyai_fenced_stream_ctx(fs));
	assert(el);
	delay = fs->next_render_ms - fyai_event_now_ms();
	if (delay < 1)
		delay = 1;
	rc = fyai_event_add_timer(el, delay, 0, fenced_stream_flush_timer, fs,
				  &fs->flush_src);
	fyai_error_check(fyai_fenced_stream_ctx(fs), !rc, err,
			 "failed to schedule a deferred Markdown render");
	return 0;
err:
	return -1;
}

/* Minimum interval between progressive repaints; zero repaints every push. */
static int fenced_stream_interval_ms(const struct fyai_fenced_stream *fs)
{
	assert(fs && fyai_fenced_stream_ctx(fs) && fyai_fenced_stream_ctx(fs)->cfg);
	return fyai_fenced_stream_ctx(fs)->cfg->tool_update_interval_ms;
}

/* Read a fence marker and its information string. */
static size_t fenced_line_marker(const char *line, size_t len,
				 const char **infop, size_t *info_len)
{
	size_t i = 0, run = 0;
	char c;

	while (i < len && i < 4 && line[i] == ' ')
		i++;
	if (i >= len || (line[i] != '`' && line[i] != '~'))
		return 0;
	c = line[i];
	while (i + run < len && line[i + run] == c)
		run++;
	if (run < 3)
		return 0;
	i += run;
	while (i < len && (line[i] == ' ' || line[i] == '\t'))
		i++;
	*infop = line + i;
	*info_len = len - i;
	return run;
}

/* Record new line starts and their fence state. */
static void fenced_stream_scan(struct fyai_fenced_stream *fs)
{
	struct fyai_fenced_mark *m;
	const char *base, *nl, *info;
	size_t off, len, run, info_len, n;

	if (!fs->mark_cap || !fs->accum.data)
		return;
	base = fs->accum.data;
	off = fs->scan_off;
	while (off < fs->accum.len) {
		nl = memchr(base + off, '\n', fs->accum.len - off);
		if (!nl)
			break;			/* keep a partial line for later */
		len = (size_t)(nl - (base + off));

		m = &fs->marks[fs->mark_head];
		m->off = off;
		m->in_fence = fs->scan_in_fence;
		memcpy(m->info, fs->scan_info, sizeof(m->info));
		fs->mark_head = (fs->mark_head + 1) % fs->mark_cap;
		if (fs->mark_count < fs->mark_cap)
			fs->mark_count++;
		fs->total_lines++;

		info = NULL;
		info_len = 0;
		run = fenced_line_marker(base + off, len, &info, &info_len);
		if (run) {
			if (!fs->scan_in_fence) {
				fs->scan_in_fence = true;
				n = info_len < sizeof(fs->scan_info) - 1 ?
					info_len : sizeof(fs->scan_info) - 1;
				memcpy(fs->scan_info, info, n);
				fs->scan_info[n] = '\0';
			} else if (!info_len) {
				/* A closing fence carries no info string. */
				fs->scan_in_fence = false;
				fs->scan_info[0] = '\0';
			}
		}
		off += len + 1;
	}
	fs->scan_off = off;
}

/* Select the source range for a live repaint. */
static size_t fenced_stream_window(struct fyai_fenced_stream *fs,
				   size_t *omitted,
				   const struct fyai_fenced_mark **markp)
{
	const struct fyai_fenced_mark *m;
	size_t oldest;

	*omitted = 0;
	*markp = NULL;
	if (!fs->mark_cap || fs->mark_count < fs->mark_cap)
		return 0;		/* still short enough to render whole */
	oldest = (fs->mark_head + fs->mark_cap - fs->mark_count) % fs->mark_cap;
	m = &fs->marks[oldest];
	*omitted = fs->total_lines - fs->mark_count;
	*markp = m;
	return m->off;
}

/* Render deferred data and advance the activity indicator. */
int fyai_fenced_stream_animate(struct fyai_fenced_stream *fs,
			       int64_t now)
{
	int rc;

	if (!fs->active)
		return 0;
	if (fs->render_pending && now >= fs->next_render_ms) {
		rc = fenced_stream_render(fs);
		fyai_error_check(fyai_fenced_stream_ctx(fs), !rc, err,
				 "failed to render deferred Markdown data");
	}
	if (fs->indicator_state != FYMD_INDICATOR_PENDING ||
	    now < fs->indicator_next_ms)
		return 0;
	if (!fs->indicator_next_ms) {
		fs->indicator_next_ms = now + fs->indicator_interval_ms;
		return 0;
	}
	rc = fyai_fenced_stream_set_indicator(fs, FYMD_INDICATOR_PENDING,
					      fs->indicator_frame + 1);
	fyai_error_check(fyai_fenced_stream_ctx(fs), !rc, err,
			 "failed to advance the Markdown activity indicator");
	fs->indicator_next_ms = now + fs->indicator_interval_ms;
	fenced_stream_band_update(fs);
	return 0;
err:
	return -1;
}

/* Repaint the band from the cached body. */
static void fenced_stream_band_update(struct fyai_fenced_stream *fs)
{
	if (!fs->band)
		return;
	fyai_sink_band_paint(fs->band, fs->title, fs->command,
			     fs->body.data ? fs->body.data : "", fs->body.len,
			     fs->first_margin);
}

void fyai_fenced_stream_repaint(struct fyai_fenced_stream *fs)
{
	fenced_stream_band_update(fs);
}

/* Render the rows again at the new width of the band tile. */
static bool fenced_stream_repaint(void *arg)
{
	struct fyai_fenced_stream *fs = arg;

	/* Without source only the head is presented again. */
	if (!fs->active || !fs->accum.len)
		return false;
	fs->full_render = true;
	return !fenced_stream_render(fs);
}

void fyai_fenced_stream_bind_band(struct fyai_fenced_stream *fs,
				  struct fyai_sink_band *band)
{
	fs->band = band;
	fyai_sink_band_set_repaint(band, fenced_stream_repaint, fs);
}

/* Rebuild the renderer after its band width changes. */
static bool fenced_stream_width_changed(struct fyai_fenced_stream *fs)
{
	struct fymd_renderer_cfg rcfg;
	struct fymd_renderer *r;
	int cols;

	/* Shared and unpainted bands use the terminal width. */
	cols = fyai_sink_band_cols(fs->band);
	if (cols <= 0)
		cols = markdown_effective_width(fyai_fenced_stream_ctx(fs)->cfg);
	if (cols <= 0 || cols == fs->render_cols)
		return false;

	markdown_renderer_cfg_indented(fyai_fenced_stream_ctx(fs)->cfg, &rcfg, cols,
				       fyai_indent_cols(fs->indent));

	r = markdown_renderer_new(fyai_fenced_stream_ctx(fs)->cfg, &rcfg);
	if (!r)
		return false;	/* retain the old renderer */
	markdown_set_line_limit(r, fs->max_lines);
	fymd_renderer_destroy(fs->r);
	fs->r = r;
	fs->render_cols = cols;
	/* Discard row state from the previous width. */
	fs->shown.len = 0;
	return true;
}

/* Apply the live scrolling row limit. */
static void fenced_stream_set_scroll_limit(struct fyai_fenced_stream *fs,
					   size_t omitted)
{
	struct fymd_line_limit_opts opts;
	size_t rows;

	if (!fs->max_lines)
		return;
	rows = fs->max_lines;
	if (omitted && rows > 1)
		rows--;
	memset(&opts, 0, sizeof(opts));
	opts.mode = FYMD_LLM_SCROLL;
	opts.max_lines = rows;
	fymd_renderer_set_line_limit(fs->r, &opts);
}

/* Render the accumulated block and repaint the band. */
static int fenced_stream_render(struct fyai_fenced_stream *fs)
{
	struct fymd_fenced_block_opts opts;
	struct fyai_buf quoted = { 0 };
	struct fyai_buf reopen = { 0 };
	struct fyai_buf out = { 0 };
	const struct fyai_fenced_mark *mark;
	const char *source, *p, *end;
	size_t lines, qlen, start, omitted, slen;
	char *rendered = NULL;
	char *indented;
	char sep[64];
	size_t rlen = 0;
	size_t common;
	size_t backtrack;
	size_t ilen;
	FILE *mf;
	int n;
	int rc;
	int close_rc;

	indented = NULL;
	ilen = 0;
	mf = NULL;

	fenced_stream_flush_disarm(fs);
	fs->render_pending = false;
	fs->next_render_ms = fyai_event_now_ms() +
			     fenced_stream_interval_ms(fs);

	/* Rerender all rows after a width change. */
	if (fenced_stream_width_changed(fs))
		fs->full_render = true;

	/* Select the live tail or the full final source. */
	start = 0;
	omitted = 0;
	mark = NULL;
	if (fs->live && !fs->full_render && fs->mark_cap) {
		fenced_stream_scan(fs);
		start = fenced_stream_window(fs, &omitted, &mark);
		fenced_stream_set_scroll_limit(fs, omitted);
	}
	if (start > fs->accum.len)
		start = fs->accum.len;
	source = fs->accum.data ? fs->accum.data + start : "";
	slen = fs->accum.len - start;
	/* Reopen a fence that starts before the live window. */
	if (mark && mark->in_fence) {
		rc = fyai_buf_reserve(&reopen,
					     slen + sizeof(mark->info) + 8);
		fyai_error_check(fyai_fenced_stream_ctx(fs), !rc, err_out,
				 "could not reserve the reopened Markdown fence");
		reopen.len = (size_t)snprintf(reopen.data,
					      sizeof(mark->info) + 8, "```%s\n",
					      mark->info);
		memcpy(reopen.data + reopen.len, source, slen);
		reopen.len += slen;
		reopen.data[reopen.len] = '\0';
		source = reopen.data;
		slen = reopen.len;
	}

	if (fs->markdown_quote) {
		lines = 1;
		for (p = source; p < source + slen; p++)
			if (*p == '\n')
				lines++;
		qlen = slen + lines * 2;
		rc = fyai_buf_reserve(&quoted, qlen + 1);
		fyai_error_check(fyai_fenced_stream_ctx(fs), !rc, err_out,
				 "could not reserve the quoted Markdown window");
		p = source;
		end = p + slen;
		while (p < end) {
			quoted.data[quoted.len++] = '>';
			quoted.data[quoted.len++] = ' ';
			while (p < end) {
				quoted.data[quoted.len++] = *p;
				if (*p++ == '\n')
					break;
			}
		}
		quoted.data[quoted.len] = '\0';
		rc = fymd_render(fs->r, quoted.data, quoted.len,
				 &rendered, &rlen);
		fyai_error_check(fyai_fenced_stream_ctx(fs), !rc, err_out,
				 "could not render the quoted Markdown window");
	} else {
		memset(&opts, 0, sizeof(opts));
		opts.language = fs->lang;
		opts.flags = (fs->lang && *fs->lang) ?
				FYMD_FBF_HIGHLIGHT : 0;
		rc = fymd_render_fenced_block(fs->r, source, slen, &opts,
					      &rendered, &rlen);
		fyai_error_check(fyai_fenced_stream_ctx(fs), !rc, err_out,
				 "could not render the fenced Markdown window");
	}
	/* Add the omitted source-line count before the rendered tail. */
	if (omitted) {
		n = snprintf(sep, sizeof(sep), "%s⋯ %zu more lines\n",
			     fs->markdown_quote ? "> " : "", omitted);
		fyai_error_check(fyai_fenced_stream_ctx(fs), n >= 0, err_out,
				 "could not format the Markdown omission line");
		rc = fyai_buf_reserve(&out, rlen + (size_t)n + 1);
		fyai_error_check(fyai_fenced_stream_ctx(fs), !rc, err_out,
				 "could not reserve the rendered Markdown window");
		memcpy(out.data, sep, (size_t)n);
		memcpy(out.data + n, rendered, rlen);
		out.len = rlen + (size_t)n;
	} else {
		rc = fyai_buf_reserve(&out, rlen + 1);
		fyai_error_check(fyai_fenced_stream_ctx(fs), !rc, err_out,
				 "could not reserve the rendered Markdown window");
		memcpy(out.data, rendered, rlen);
		out.len = rlen;
	}
	out.data[out.len] = '\0';

	if (fenced_stream_banded(fs)) {
		mf = open_memstream(&indented, &ilen);
		fyai_error_check(fyai_fenced_stream_ctx(fs), mf, err_out,
				 "could not open the Markdown indent buffer");
		fyai_fwrite_indented(mf, fs->indent, out.data, out.len);
		close_rc = fclose(mf);
		mf = NULL;
		fyai_error_check(fyai_fenced_stream_ctx(fs), !close_rc, err_out,
				 "could not close the Markdown indent buffer");
		/* Keep the body for indicator repaints. */
		fs->body.len = 0;
		rc = fyai_buf_reserve(&fs->body, ilen + 1);
		fyai_error_check(fyai_fenced_stream_ctx(fs), !rc, err_out,
				 "failed to reserve the Markdown band buffer");
		memcpy(fs->body.data, indented, ilen);
		fs->body.len = ilen;
		fs->body.data[ilen] = '\0';
		if (fs->band)
			fenced_stream_band_update(fs);
		else
			fyai_sink_band_paint(
				fyai_sink_band_shared(fyai_fenced_stream_ctx(fs)->out->sink), NULL,
				NULL, fs->body.data, fs->body.len, NULL);
		rc = 0;
		goto out;
	}
	/*
	 * Keep the trailing newline: each repaint must leave the cursor on a
	 * fresh line so the next diff's backtrack lands at a line start. Trimming
	 * it strands the cursor mid-line and the next push appends there,
	 * duplicating the last row.
	 */

	common = fyai_common_complete_lines(fs->shown.data ? fs->shown.data : "",
					    fs->shown.len, out.data, out.len);
	backtrack = fyai_count_newlines(fs->shown.data + common,
					fs->shown.len - common);
	if (backtrack)	/* up N rows, column 0, erase to end of screen */
		fprintf(fs->fp, "\033[%zuA\r\033[J", backtrack);
	fyai_fwrite_indented(fs->fp, fs->indent, out.data + common,
			     out.len - common);
	fflush(fs->fp);

	fs->shown.len = 0;
	rc = fyai_buf_reserve(&fs->shown, out.len + 1);
	fyai_error_check(fyai_fenced_stream_ctx(fs), !rc, err_out,
			 "could not reserve the displayed Markdown buffer");
	memcpy(fs->shown.data, out.data, out.len);
	fs->shown.len = out.len;
	fs->shown.data[out.len] = '\0';
	rc = 0;
	goto out;

err_out:
	rc = -1;
out:
	if (mf)
		(void)fclose(mf);
	free(indented);
	free(out.data);
	free(quoted.data);
	free(reopen.data);
	fymd_free(rendered);
	return rc;
}

/* Accumulate data and repaint at the configured interval. */
/*
 * Give the source to the work store of the band that the stream paints: its
 * own band, or the shared band of a live stream. Plain output is the bytes of
 * a program, which a renderer replays as a terminal does.
 */
static void fenced_stream_tap(struct fyai_fenced_stream *fs,
			      const char *data, size_t len)
{
	struct fyai_sink_band *band = fs->band;

	if (!band && fs->live)
		band = fyai_sink_band_shared(fyai_fenced_stream_ctx(fs)->out->sink);
	if (!band)
		return;
	fyai_uiwork_band_source(fyai_fenced_stream_ctx(fs), band, fs,
				fs->markdown_quote ? "markdown" :
				fs->lang ? "code" : "terminal",
				fs->lang, fs->max_lines, fs->indent != NULL,
				data, len);
}

int fyai_fenced_stream_push(struct fyai_fenced_stream *fs,
			    const char *data, size_t len)
{
	int rc;

	if (!fs->active)
		return -1;
	if (len) {
		rc = fyai_buf_reserve(&fs->accum,
					     fs->accum.len + len + 1);
		fyai_error_check(fyai_fenced_stream_ctx(fs), !rc, err,
				 "failed to reserve the Markdown input buffer");
		memcpy(fs->accum.data + fs->accum.len, data, len);
		fs->accum.len += len;
		fs->accum.data[fs->accum.len] = '\0';
	}
	fenced_stream_tap(fs, data, len);
	/* Off a terminal there is nothing to repaint; just accumulate and render
	 * once at finish (avoids re-rendering the whole block on every chunk). */
	if (!fs->live)
		return 0;
	if (len && fenced_stream_interval_ms(fs) &&
	    fyai_event_now_ms() < fs->next_render_ms) {
		fs->render_pending = true;
		rc = fenced_stream_flush_arm(fs);
		fyai_error_check(fyai_fenced_stream_ctx(fs), !rc, err,
				 "failed to defer the Markdown render");
		return 0;
	}
	rc = fenced_stream_render(fs);
	fyai_error_check(fyai_fenced_stream_ctx(fs), !rc, err, "failed to render Markdown data");
	return 0;
err:
	return -1;
}

void fyai_fenced_stream_finish(struct fyai_fenced_stream *fs)
{
	struct fymd_fenced_block_opts opts;
	struct fymd_renderer_cfg rcfg;
	char *rendered = NULL;
	size_t rlen = 0;

	if (!fs->active)
		return;
	fenced_stream_flush_disarm(fs);
	if (fs->live && fenced_stream_banded(fs)) {
		/*
		 * The live body is rendered at the width in effect when the tool
		 * started. Never promote those transient bytes into scrollback:
		 * rebuild from the raw accumulator at the settled/current width
		 * before the band close creates the final commit payload.
		 */
		fymd_renderer_destroy(fs->r);
		markdown_renderer_cfg_indented(fyai_fenced_stream_ctx(fs)->cfg, &rcfg, 0,
					       fyai_indent_cols(fs->indent));
		fs->r = markdown_renderer_new(fyai_fenced_stream_ctx(fs)->cfg, &rcfg);
		if (fs->r) {
			markdown_set_line_limit(fs->r, fs->max_lines);
			/* Render the full block for the commit payload. */
			fs->full_render = true;
			(void)fyai_fenced_stream_push(fs, NULL, 0);
		}
	} else if (fs->live) {
		fputc('\n', fs->fp);
	} else if (fs->fp && !fs->markdown_quote) {
		/* Non-terminal: render the whole accumulated block once, bounded,
		 * and write it indented (matches the history view). */
		memset(&opts, 0, sizeof(opts));
		opts.language = fs->lang;
		opts.flags = (fs->lang && *fs->lang) ? FYMD_FBF_HIGHLIGHT : 0;
		if (fs->accum.len &&
		    !fymd_render_fenced_block(fs->r, fs->accum.data,
					      fs->accum.len, &opts,
					      &rendered, &rlen)) {
			while (rlen && (rendered[rlen - 1] == '\n' ||
					rendered[rlen - 1] == '\r'))
				rlen--;
			if (rlen)
				fyai_fwrite_indented(fs->fp, fs->indent,
						     rendered, rlen);
			fputc('\n', fs->fp);
			fymd_free(rendered);
		}
	}
	if (fs->fp)
		fflush(fs->fp);
	if (fs->r)
	fymd_renderer_destroy(fs->r);
	free(fs->first_margin);
	free(fs->marks);
	free(fs->accum.data);
	free(fs->shown.data);
	free(fs->body.data);
	memset(fs, 0, sizeof(*fs));
}

int markdown_diff_render(struct fyai_cfg *cfg, const char *diff, size_t len,
			 char **outp, size_t *out_lenp)
{
	struct fymd_fenced_block_opts opts;
	struct fymd_renderer_cfg rcfg;
	struct fymd_renderer *r = NULL;
	struct fypal_ctx *palette = NULL;
	char name[128];
	const char *variant;
	bool color;
	int rc;

	*outp = NULL;
	*out_lenp = 0;
	rc = -1;
	color = markdown_color_enabled(cfg->color);
	/*
	 * A renderer of its own: no row limit, and a palette whose ground is
	 * the background of the terminal, so a wash mixes with what is under
	 * it and not with the ground of the theme.
	 */
	markdown_renderer_cfg(cfg, &rcfg, color, cfg->theme_variant, 0);
	r = fymd_renderer_create(&rcfg);
	fyai_cfg_error_check(cfg, r, out, "cannot create the diff renderer");
	if (color && cfg->palette &&
	    markdown_theme_split(cfg->theme, name, sizeof(name), &variant) &&
	    markdown_palette_theme(name)) {
		palette = markdown_palette_load(cfg, name,
				cfg->theme_variant ? cfg->theme_variant : variant,
				color);
		if (!palette)
			goto out;
		markdown_palette_terminal(cfg, palette, true);
		/*
		 * The block stands on the terminal: a bubble paints the ground
		 * of the theme under every row and over the washes of the
		 * changed ones. A rule on top names the block instead.
		 */
		rc = fypal_ctx_set_param_string(palette, "md.code.rules",
						FYPAL_SECTION_ALL, "top");
		fyai_cfg_error_check(cfg, !rc, out, "diff view: %s",
				     fypal_ctx_error(palette));
		rc = fymd_renderer_set_palette(r, palette);
		fyai_cfg_error_check(cfg, !rc, out, "cannot give the diff "
				     "renderer its palette");
		rc = -1;
	}
	memset(&opts, 0, sizeof(opts));
	opts.language = "diff";
	opts.flags = FYMD_FBF_DEFAULT;
	opts.template_vars = fy_invalid;
	rc = fymd_render_fenced_block(r, diff, len, &opts, outp, out_lenp);
	fyai_cfg_error_check(cfg, !rc, out, "cannot render the diff");
out:
	/* The renderer borrows the palette: it goes first. */
	fymd_renderer_destroy(r);
	fypal_ctx_destroy(palette);
	return rc;
}
