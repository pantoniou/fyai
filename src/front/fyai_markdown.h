/* SPDX-License-Identifier: MIT */
#ifndef FYAI_MARKDOWN_H
#define FYAI_MARKDOWN_H

#include <stdint.h>

#include <libfyaml/libfyaml-generic.h>
#include <libfymd4c.h>

#include "utils.h"

struct fyai_cfg;
struct fyai_tool_meter;
struct fyai_event_source;
struct fyai_sink;
struct fyai_sink_band;
struct markdown_renderer {
	struct fymd_renderer *renderer;
	const struct fyai_cfg *cfg;	/* borrowed; outlives the renderer */
	bool active;
};

struct markdown_update {
	size_t backtrack;
	const char *content;
	size_t content_len;
	size_t freeze;
};

bool markdown_available(struct fyai_cfg *cfg);

/*
 * True if @name is a selectable libfymd4c theme (or NULL/empty, meaning the
 * library default). Used to validate the name part of display/theme.
 */
bool markdown_theme_valid(const char *name);
bool markdown_theme_selector_valid(const char *selector);
/* The valid theme names, comma separated, into @buf; returns @buf. */
const char *markdown_theme_names(char *buf, size_t bufsz);
/* Every theme selector - each libfymd4c and palette theme with :auto, :dark
 * and :light - as a NULL-terminated array. The array is made on the first
 * call and lives for the process. NULL when it cannot be made. */
const char *const *markdown_theme_selectors(void);

/*
 * Highlighter language name for a file path (from its extension), using the same
 * catalogue the fenced-code highlighter uses so the result is a valid info
 * string. Returns a newly allocated string the caller frees, or NULL when the
 * extension is unknown/unsupported.
 */
char *markdown_lang_for_path(const char *path);

/*
 * Install the shared markdown styling (a parsed libfymd4c style generic) and the
 * fenced-code theme name/path. Both are applied to every subsequent render, so
 * fyai's colours - and the fenced-code highlighter - come from YAML, not from
 * escapes in C. Locate and load the shipped styling YAML into @cfg->gb; safe to
 * skip (renderer falls back to the library default theme) if it is missing.
 */
/*
 * Probe the terminal the first time this is called for @cfg, and return the
 * result, which @cfg keeps. Keys typed during the probe go to
 * @cfg->terminal_input. Nothing is sent for a sub-agent, or when @cfg is
 * already marked as probed.
 */
const struct fypal_term *fyai_terminal_probe(struct fyai_cfg *cfg);
/* Where the theme puts an image in a line: image.align of the theme, or of
 * its palette. FYMD_IMG_LEFT when no renderer can be made. */
enum fymd_image_align markdown_image_align(const struct fyai_cfg *cfg);
/*
 * The same for a run that only writes: the input can be a pipe, as the probe
 * reads its replies from the controlling terminal.
 */
const struct fypal_term *fyai_terminal_probe_output(struct fyai_cfg *cfg);

/*
 * The terminal reported a change of colour scheme, @light or dark. Record it
 * in the probe result of @cfg and drop the background the probe measured,
 * which belongs to the old scheme. Return true when the theme of the auto
 * variant now resolves to another variant: the caller loads the style again.
 * A theme of a named variant, a sub-agent and an output without colour are
 * not changed.
 */
bool fyai_markdown_scheme_changed(struct fyai_cfg *cfg, bool light);

void fyai_markdown_load_style(struct fyai_cfg *cfg);
/* As fyai_markdown_load_style(), but a theme of the auto variant takes
 * @variant and the terminal is not asked. */
void fyai_markdown_load_style_as(struct fyai_cfg *cfg, const char *variant);
/*
 * The reverse-card foreground/background escape pair for the effective theme,
 * read from the loaded styling generic (elements.reverse, with the .light
 * override when cfg->theme is "light"). Returns false if no styling is loaded.
 */
bool markdown_reverse_pair(struct fyai_cfg *cfg, const char **on,
			   const char **off);
/* Return the configured runtime width or the terminal width. */
int markdown_effective_width(struct fyai_cfg *cfg);
/* Return the columns reserved by an ASCII indent. */
int fyai_indent_cols(const char *indent);
/* Reserve @cols render columns and return the previous width. */
int fyai_width_reserve_begin(struct fyai_cfg *cfg, int cols);
void fyai_width_reserve_end(struct fyai_cfg *cfg, int saved);
/* The escape that turns @role of the palette theme on or off, or @fallback
 * when the configuration has no palette or the palette no such role. The
 * escape stays valid while the palette lives. */
const char *markdown_role_on(const struct fyai_cfg *cfg, const char *role,
			     const char *fallback);
/* The same bar with SGR escapes, for the header Markdown. */
int markdown_progress_bar(const struct fyai_cfg *cfg, int percent,
			  struct fyai_buf *out);
/* Append the bar of the meter, @percent filled, as UI Markdown with the roles
 * of the tool meter. Nothing for a negative @percent. */
int markdown_progress_bar_ui(const struct fyai_cfg *cfg, int percent,
			     struct fyai_buf *out);
const char *markdown_role_off(const struct fyai_cfg *cfg, const char *role,
			      const char *fallback);
/* The ground of what holds the keys, the pane.focus wash of the palette theme,
 * as 0xRRGGBB in *@rgb. False when there is no palette, no colour or no wash. */
bool markdown_focus_ground(const struct fyai_cfg *cfg, uint32_t *rgb);
/*
 * The ground of the output of a slash command in the transcript into *@rgb:
 * display/command_bg as given, or with theme display/command_bg_mix percent
 * of the pane.focus wash of the palette over the ground under the text. That
 * ground is the theme's on a fullscreen page with a theme ground, else the
 * terminal's background from the probe. False for none, or when the colour
 * cannot be made.
 */
bool markdown_command_ground(const struct fyai_cfg *cfg, uint32_t *rgb);
/*
 * Append the @len bytes of @text rows to @out on the ground @rgb: each row
 * starts on it, takes it again after each reset, and runs to the render
 * width. Returns 0, or -1 when memory runs out.
 */
int markdown_ground_rows(const struct fyai_cfg *cfg, uint32_t rgb,
			 const char *text, size_t len,
			 struct fyai_buf *out);
/* Write the palette ground escape for a fullscreen page using theme ground,
 * with the ink of the theme (role `text`) as the foreground. Return its
 * length, or zero with an empty buffer when no ground applies. */
int markdown_fullscreen_ground_sgr(const struct fyai_cfg *cfg,
				   char *buf, size_t size);
/* Set the hue parameters of @palette from the ANSI colours that @term reports:
 * @mode is normal, bright or auto. Red, green, yellow, blue, magenta and cyan
 * are read from the slots that the ANSI spec names. */
void markdown_palette_terminal_ring(struct fyai_cfg *cfg,
				    struct fypal_ctx *palette,
				    const struct fypal_term *term,
				    const char *mode);
/* Create a renderer for @rcfg that takes the palette of @fcfg, if any. */
struct fymd_renderer *markdown_renderer_new(const struct fyai_cfg *fcfg,
					    const struct fymd_renderer_cfg *rcfg);
/*
 * Render @diff, unified text, as the diff view of libfymd4c into *@outp
 * (free with fymd_free()). The whole diff is rendered, with a palette whose
 * ground is the background of the terminal. -1 with a diagnostic.
 */
int markdown_diff_render(struct fyai_cfg *cfg, const char *diff, size_t len,
			 char **outp, size_t *out_lenp);
/* Free every palette that the theme loads made. */
void markdown_palettes_destroy(struct fyai_cfg *cfg);
void markdown_renderer_cfg(struct fyai_cfg *cfg,
			   struct fymd_renderer_cfg *renderer_cfg, bool color,
			   const char *theme, enum fymd_cfg_flags extra);
int markdown_measure_rows(const struct fyai_cfg *cfg, const char *text, size_t len,
			  size_t width, size_t *rows);

/* A renderer one measurement pass keeps. */
struct fymd_renderer *markdown_measurer_create(const struct fyai_cfg *cfg,
					       size_t width);

int markdown_renderer_start(struct fyai_cfg *cfg,
			    struct markdown_renderer *renderer, bool color,
			    const char *theme);
int markdown_renderer_push(struct markdown_renderer *renderer,
			   const char *text, size_t len,
			   struct markdown_update *update);
int markdown_renderer_finish(struct markdown_renderer *renderer,
			     struct fyai_buf *out);
void markdown_renderer_destroy(struct markdown_renderer *renderer);
int markdown_render(struct fyai_cfg *cfg, const char *text, size_t len,
		    struct fyai_buf *out, bool color, const char *theme);
/*
 * Render @text like markdown_render() without wrapping, keeping a paragraph
 * on one row for the caller to clip to width.
 */
int markdown_render_row(struct fyai_cfg *cfg, const char *text, size_t len,
			struct fyai_buf *out, bool color, const char *theme);
int markdown_render_margins(struct fyai_cfg *cfg, const char *text, size_t len,
			    struct fyai_buf *out,
			    const char *first_margin,
			    const char *next_margin);
/*
 * Render @text as a card, with UI Markdown: the caller escapes what it did
 * not write with markdown_ui_escape().
 */
int markdown_render_reverse(struct fyai_cfg *cfg, const char *text, size_t len,
			    struct fyai_buf *out, bool color,
			    const char *theme);
/* A clickable region of a UI Markdown render: its id and the cells of its
 * label, from the first cell of the render. */
struct markdown_region {
	char *id;
	size_t row;
	int col;
	int width;
};

void markdown_regions_free(struct markdown_region *regions, size_t count);
/*
 * A copy of @text in which no UI Markdown tag can open: "<fy-" becomes
 * "&lt;fy-". Text that a model or a program wrote goes into chrome through it,
 * so that it cannot place labels that fyai did not. The caller frees it.
 */
char *markdown_ui_escape(const char *text);
/*
 * markdown_render_margins() of chrome that fyai writes, with UI Markdown.
 * *regionsp and *countp receive the clickable regions, which the caller frees
 * with markdown_regions_free(); a build without UI Markdown renders the tags
 * as nothing and reports no regions.
 */
int markdown_render_margins_ui(struct fyai_cfg *cfg, const char *text,
			       size_t len, struct fyai_buf *out,
			       const char *first_margin,
			       const char *next_margin,
			       struct markdown_region **regionsp,
			       size_t *countp);
/* markdown_render_tool_head() through markdown_render_margins_ui(). */
int markdown_render_tool_head_ui(struct fyai_cfg *cfg, const char *title,
				 size_t len, const char *cause,
				 const struct fyai_tool_meter *meter,
				 const char *first_margin,
				 const char *next_margin,
				 struct fyai_buf *out,
				 struct markdown_region **regionsp,
				 size_t *countp);
/* Tool-state title rendering. Returned strings belong to the caller. */
char *markdown_indicator_margin(const struct fyai_cfg *cfg,
				struct fymd_renderer *r,
				enum fymd_indicator_state state, size_t frame,
				unsigned int *interval_msp);
/* The longest glyph a gutter mark holds, in bytes, with its padding. */
#define FYAI_GLYPH_MAX 32
/* The widest gutter a theme can ask for. */
#define FYAI_GUTTER_MAX 16

/* The columns of the transcript gutter: gutter.cols of a palette theme, else
 * two. */
int markdown_gutter_cols(const struct fyai_cfg *cfg);
/* A blank gutter. Static storage. */
const char *markdown_gutter_blank(const struct fyai_cfg *cfg);
/* The glyph @name of a palette theme, in the ASCII form under the ascii
 * diagram charset, or @fallback. Valid while the palette is. */
const char *markdown_glyph(const struct fyai_cfg *cfg, const char *name,
			   const char *fallback);
/* Write @on, @glyph and @off into @buf, with blanks after the glyph to @cols
 * columns. A gutter glyph takes one column for each character. */
void markdown_gutter_mark(const char *on, const char *glyph, const char *off,
			  int cols, char *buf, size_t size);
/* The indent of tool output: the blank gutter of a palette theme, so the
 * output starts at the text column, else FYAI_TOOL_OUTPUT_INDENT. Static
 * storage. */
const char *markdown_tool_output_indent(const struct fyai_cfg *cfg);
/* True when a palette theme draws reasoning as a quote under its gutter
 * mark, with no heading. */
bool markdown_reasoning_quoted(const struct fyai_cfg *cfg);
/* The tool result marker of the first row, FYAI_TOOL_MARKER_WIDTH wide. */
void markdown_tool_marker(const struct fyai_cfg *cfg, char *buf, size_t size);

char *markdown_indicator_margin_cfg(struct fyai_cfg *cfg,
				    enum fymd_indicator_state state);
/*
 * The title row of a tool call: @title, then @meter (or NULL) and the
 * failure @cause (or NULL) at the end of its last row.
 */
int markdown_render_tool_head(struct fyai_cfg *cfg, const char *title,
			      size_t len, const char *cause,
			      const struct fyai_tool_meter *meter,
			      const char *first_margin, const char *next_margin,
			      struct fyai_buf *out);
/* Render to @fp with @extra renderer flags. */
int fyai_fprint_markdown(FILE *fp, const char *text, struct fyai_cfg *cfg,
			 enum fymd_cfg_flags extra);
/*
 * Render to stdout and bound the rendered view to @max_lines terminal
 * rows (head + omission separator + tail), counted after wrapping/layout. A zero
 * limit renders unbounded. Used to cap tool-output previews to the configured
 * tool_preview_lines without truncating the markdown source.
 */
int fyai_print_markdown_limited(const char *text, struct fyai_cfg *cfg,
				size_t max_lines);
/*
 * Print @text/@len as a single fenced block via libfymd4c's fenced-block
 * renderer (no Markdown parsing, no theme fence decoration), bounded to
 * @max_lines rendered rows. @lang selects the highlighter (NULL/empty => plain,
 * for tool errors); @template_vars supplies {key} decoration values or may be
 * fy_invalid. Returns 0 on success, -1 on renderer failure (raw text printed).
 */
/* Print @len bytes of Markdown as the body of a tool call: rendered at the
 * width the indent leaves, then indented. */
int fyai_print_markdown_body(struct fyai_sink *sink, struct fyai_cfg *cfg,
			     const char *text, size_t len);
/* The same for UI Markdown: the fy-* tags that fyai wrote act, so the text
 * must carry no tag of a model or a program (markdown_ui_escape()). */
int fyai_print_markdown_body_ui(struct fyai_sink *sink, struct fyai_cfg *cfg,
				const char *text, size_t len);
int fyai_print_fenced(struct fyai_sink *sink, struct fyai_cfg *cfg,
		      const char *text, size_t len,
		      const char *lang, fy_generic template_vars,
		      size_t max_lines);
/* Render a marked, frameless fenced block into @out. */
int fyai_render_fenced_marked(struct fyai_ctx *ctx, const char *text,
			      size_t len, const char *lang, size_t max_lines,
			      const char *indent, struct fyai_buf *out);
/* As fyai_render_fenced_marked(), with the first @head rows and a row that
 * counts the rest; @head zero renders all of it. */
int fyai_render_fenced_marked_head(struct fyai_ctx *ctx, const char *text,
				   size_t len, const char *lang, size_t head,
				   const char *indent, struct fyai_buf *out);
/*
 * Render the fenced @text with its first @head rows and a row that counts the
 * rows left out; @head zero renders all of it.
 */
int fyai_render_fenced_head(struct fyai_cfg *cfg, const char *text,
			    size_t len, const char *lang, size_t head,
			    struct fyai_buf *out);
/* @extra adds renderer flags for this render only, such as
 * FYMD_RF_CODE_MARKER for the marked (hanging-indent) fenced-block shape. */
int fyai_render_fenced_buffer(struct fyai_cfg *cfg, const char *text,
			      size_t len, const char *lang,
			      struct fyai_buf *out,
			      enum fymd_cfg_flags extra);
/*
 * Write @data/@len to @fp with each non-empty line prefixed by the @ind indent
 * string. Used to manually decorate raw fenced tool output with a uniform
 * indent (content and the row-limit separator alike), in one-shot and
 * progressive rendering.
 */
void fyai_fwrite_indented(FILE *fp, const char *ind, const char *data,
			  size_t len);

/* A source line and its fence state in the live window. */
struct fyai_fenced_mark {
	size_t off;			/* line start offset in accum */
	bool in_fence;			/* a fenced block is open here */
	char info[24];			/* open fence info string, truncated */
};

/*
 * Render a progressive work band. The shell mode renders a fenced block. The
 * agent mode renders a Markdown quote. Both modes use the same row limit,
 * status indicator, update, resize, and cleanup lifecycle.
 */
struct fyai_fenced_stream {
	struct fyai_ctx *ctx;
	struct fyai_sink_band *band; /* optional independently owned band */
	const char *title;	     /* band invocation header */
	const char *command;	     /* frameless highlighted shell command */
	char *first_margin;	     /* theme-rendered activity marker */
	struct fymd_renderer *r;
	struct fyai_buf accum;	/* raw source accumulated so far */
	struct fyai_buf shown;	/* last rendered (un-indented) output */
	struct fyai_buf body;	/* last rendered band body, indented */
	struct fyai_event_source *flush_src;	/* deferred-render timer */
	const char *lang;		/* highlighter language, NULL => plain */
	const char *indent;		/* per-line indent decoration */
	size_t max_lines;		/* final rerender uses current terminal width */
	/* Width used to wrap the rendered rows. */
	int render_cols;
	size_t indicator_frame;
	int64_t indicator_next_ms;
	int64_t next_render_ms;		/* progressive repaint throttle */
	unsigned int indicator_interval_ms;
	enum fymd_indicator_state indicator_state;
	FILE *fp;
	bool live;			/* true: repaint in place; false: buffer */
	bool markdown_quote;
	bool render_pending;		/* bytes accumulated but not rendered */
	bool active;

	/* Live tail window state. */
	struct fyai_fenced_mark *marks;	/* ring of recent line starts */
	size_t mark_cap;		/* ring capacity; 0 => no windowing */
	size_t mark_head;		/* next ring slot to write */
	size_t mark_count;		/* live ring entries */
	size_t scan_off;		/* accumulator bytes already scanned */
	size_t total_lines;		/* complete source lines seen */
	char scan_info[24];		/* info string of the fence open at scan_off */
	bool scan_in_fence;		/* a fenced block is open at scan_off */
	bool full_render;		/* render the whole accumulator */
};

/* The context that this object stands on. */
static inline struct fyai_ctx *fyai_fenced_stream_ctx(const struct fyai_fenced_stream *o)
{
	return o->ctx;
}

int fyai_fenced_stream_start(struct fyai_fenced_stream *fs, struct fyai_ctx *ctx,
			     struct fyai_cfg *cfg,
			     const char *lang, size_t max_lines,
			     const char *indent, FILE *fp, bool live);
int fyai_markdown_quote_stream_start(struct fyai_fenced_stream *fs,
				     struct fyai_ctx *ctx,
				     struct fyai_cfg *cfg, size_t max_lines,
				     FILE *fp, bool live);
int fyai_fenced_stream_push(struct fyai_fenced_stream *fs, const char *data,
			    size_t len);
/* Bind an independent band. The stream renders it again at each new width. */
void fyai_fenced_stream_bind_band(struct fyai_fenced_stream *fs,
				  struct fyai_sink_band *band);
/* Draw the region with no state mark, for a caller whose state is shown
 * elsewhere. */
void fyai_fenced_stream_clear_indicator(struct fyai_fenced_stream *fs);
int fyai_fenced_stream_set_indicator(struct fyai_fenced_stream *fs,
				     enum fymd_indicator_state state,
				     size_t frame);
int fyai_fenced_stream_animate(struct fyai_fenced_stream *fs,
			       int64_t now);
void fyai_fenced_stream_finish(struct fyai_fenced_stream *fs);
/* Paint the band of @fs again: its head changed. */
void fyai_fenced_stream_repaint(struct fyai_fenced_stream *fs);
size_t fyai_common_complete_lines(const char *a, size_t alen,
				  const char *b, size_t blen);
size_t fyai_count_newlines(const char *data, size_t len);

#endif
