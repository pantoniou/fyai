/* SPDX-License-Identifier: MIT */
#ifndef FYAI_DISPLAY_H
#define FYAI_DISPLAY_H

#include "fyai.h"

fy_generic fyai_stats_data(struct fyai_ctx *ctx, struct fy_generic_builder *gb);
int fyai_show_stats(struct fyai_ctx *ctx);
int fyai_display_view(struct fyai_ctx *ctx);
int fyai_display_recap(struct fyai_ctx *ctx, int max_exchanges, int max_rows);

struct fyai_turn_stack;
struct fyai_tool_meter;
/*
 * Render the turns @lo up to @hi of @stack, whole exchanges, through the sink
 * of @ctx, as a recap renders them. @after says that an exchange stands before
 * them, which a recap separates from them. Returns 0, or -1 with the cause
 * reported.
 */
int fyai_display_turn_range(struct fyai_ctx *ctx,
			    struct fyai_turn_stack *stack, size_t lo,
			    size_t hi, bool after);

struct fymd_renderer;
/*
 * The rows that the turns @lo up to @hi of @stack take at the width of the
 * measurer @m, by the measuring pass of a recap: an estimate, made without
 * rendering them.
 */
size_t fyai_display_turn_range_rows(struct fyai_ctx *ctx,
				    struct fymd_renderer *m,
				    struct fyai_turn_stack *stack, size_t lo,
				    size_t hi);
size_t fyai_display_source_rows(const struct fyai_cfg *cfg, const char *md,
				size_t len, size_t width);
/* Repaint recent stored exchanges at the current width. */
int fyai_display_repaint(struct fyai_ctx *ctx, int rows);
int fyai_export_view(struct fyai_ctx *ctx, const char *path,
		     const char *ref);
/* Present a raw patch on pipes and the configured diff renderer on terminals. */
int fyai_present_diff(struct fyai_ctx *ctx, const char *diff, bool unified);
/*
 * Show the diff of the exports of two ref-log entries: the unified text on
 * output that is not a terminal; on a terminal the diff view, or with
 * @unified the unified rows in colour.
 */
int fyai_export_diff(struct fyai_ctx *ctx, const char *from, const char *to,
		     bool unified);
int fyai_import_view(struct fyai_ctx *ctx, const char *path);
int fyai_replay_view(struct fyai_ctx *ctx, bool ignore_compact);
int fyai_dump_view(struct fyai_ctx *ctx);
fy_generic fyai_list_turns_data(struct fyai_ctx *ctx,
				struct fy_generic_builder *gb);
fy_generic fyai_list_exchanges_data(struct fyai_ctx *ctx,
				    struct fy_generic_builder *gb);
fy_generic fyai_list_reflog_data(struct fyai_ctx *ctx,
				 struct fy_generic_builder *gb);
void fyai_interactive_recap(struct fyai_ctx *ctx);
/* Apply the edit of the configuration that the user finished, if any: the step of the loop of a session, of a worker too. */
int fyai_interactive_config_edit_step(struct fyai_ctx *ctx);
/*
 * Commit any completed catalogue update between turns, including in a worker.
 */
void fyai_interactive_catalog_update_step(struct fyai_ctx *ctx);
void fyai_echo_user_turn(struct fyai_ctx *ctx, const char *line);
/*
 * Store the command @line and its @output (may be NULL) as a turn of the
 * conversation, when the head is still @head on @branch. The caller owns
 * @output.
 */
void fyai_command_record(struct fyai_ctx *ctx, const char *line,
			 fy_generic head, const char *branch, char *output);
void fyai_render_tool_exchange(struct fyai_ctx *ctx, fy_generic tool_call,
			       fy_generic tool_result, bool tool_ok);
int fyai_display_recorded_result(struct fyai_ctx *ctx, const char *md,
				 size_t len, const char *lang,
				 const char *tool);
/* Draw the recorded diff of a tool group as a local session draws it. */
int fyai_display_recorded_diff(struct fyai_ctx *ctx, const char *diff,
			       size_t len);
void fyai_render_tool_result_exchange(struct fyai_ctx *ctx,
				      fy_generic tool_call,
				      fy_generic tool_result);
/* Record a terminal session as one tool exchange. */
int fyai_record_shell_screen(struct fyai_ctx *ctx, const char *description,
			     const char *command, const char *output,
			     bool ok, const char *cause);
/* @shown: a band or a surface of the call presented it while it ran. */
int fyai_record_tool_exchange(struct fyai_ctx *ctx, fy_generic tool_call,
			      fy_generic tool_result, bool tool_ok, bool shown);
/* Draw the title row or a body of a recorded call that nothing presented. */
int fyai_display_recorded_head(struct fyai_ctx *ctx, const char *md,
			       size_t len, bool ok, const char *cause,
			       const struct fyai_tool_meter *meter);
int fyai_display_recorded_body(struct fyai_ctx *ctx, const char *md,
			       size_t len, const char *lang, const char *tool);
/*
 * Present and record a call that the provider ran, such as web_search. It
 * stores a title row with the outcome and no result fragment.
 */
/*
 * Present what a group of tool calls changed in the project, as the diff text,
 * under the calls. It is stored in the open assistant document as a `tool_text`
 * fragment with the language diff, so a replay draws it again from the record. Does
 * nothing for an empty diff or without an open document. Return 0, or -1 with the
 * cause reported.
 */
int fyai_present_tool_diff(struct fyai_ctx *ctx, const char *diff, const char *digest,
			   const char *storage, const char *before,
			   const char *after, fy_generic calls);

int fyai_present_hosted_call(struct fyai_ctx *ctx, const char *name,
			     fy_generic args, bool ok, const char *cause);
/*
 * Print @lead and @url, as a Markdown link labelled @label on a terminal (which
 * renders to an OSC 8 hyperlink) or as plain text otherwise. Keep @label short:
 * the raw URL does not fit a terminal row, and the transcript clips what does.
 */
void fyai_print_login_url(struct fyai_ctx *ctx, const char *lead,
			  const char *label, const char *url);
void fyai_render_tool_result(struct fyai_sink *sink, struct fyai_cfg *cfg,
			     fy_generic content,
			     const char *lang, int preview_lines);
/*
 * The language of a tool result that is Markdown written for the user by the
 * format_result function of the tool. The stored fragment keeps that Markdown.
 */
#define FYAI_RESULT_MARKDOWN "fyai:markdown"
/* Draw @len bytes of Markdown as the body of a tool call. */
void fyai_render_tool_markdown(struct fyai_sink *sink, struct fyai_cfg *cfg,
			       const char *md, size_t len);
/*
 * Cache image bytes @data of type @media_type (@px_w x @px_h) under @digest.
 * User cards render the image by @digest; standalone assistant lines matching
 * @target (or NULL if unused) render it in place when the terminal supports
 * kitty graphics. Evict images from other branches first, then least recently
 * drawn entries, to stay within media/image_cache_bytes. Return 0 on success
 * or -1 on invalid input.
 */
int fyai_display_image_keep(struct fyai_ctx *ctx, const char *digest,
			    const char *media_type, long long px_w,
			    long long px_h, fy_generic data, const char *target);
/* Forget the images that are kept: the terminal of the UI closes. */
void fyai_display_images_release(struct fyai_ctx *ctx);
int fyai_render_display_output(struct fyai_ctx *ctx, const char *tag,
			       const char *markdown);
/* Build the title and marked body of a tool call. */
int fyai_tool_call_view(struct fyai_ctx *ctx, const char *name, fy_generic args,
			int preview_lines, char **title,
			struct fyai_buf *body);
/* One fenced tool-body range in emitted Markdown. */
struct fyai_md_block {
	size_t start;
	size_t end;
	char *lang;
};

struct fyai_md_blocks {
	struct fyai_md_block *item;
	size_t count;
	size_t cap;
};

/*
 * As fyai_tool_call_view(), and *@sourcep the input of the render, built in
 * @gb: {text, blocks: [{start, end, lang}], preview}, which
 * fyai_tool_view_render() renders again.
 */
int fyai_tool_call_view_source(struct fyai_ctx *ctx, const char *name,
			       fy_generic args, int preview_lines, char **title,
			       struct fyai_buf *body,
			       struct fy_generic_builder *gb,
			       fy_generic *sourcep);
/* Render the @len bytes of the view @md with its code @blocks. */
int fyai_tool_view_render(struct fyai_ctx *ctx, const char *md, size_t len,
			  const struct fyai_md_blocks *blocks, size_t max_lines,
			  char **title, struct fyai_buf *body);

void fyai_md_blocks_free(struct fyai_md_blocks *blocks);
void fyai_emit_tool_call(struct fyai_ctx *ctx, FILE *mf,
			 struct fy_generic_builder *gb,
			 const char *name, fy_generic args, int preview_lines,
			 struct fyai_md_blocks *blocks);
/* Title rows of the tools whose head needs the block and patch emitters. */
void fyai_tool_head_shell(struct fyai_ctx *ctx, FILE *mf,
			  struct fy_generic_builder *gb, fy_generic args,
			  int preview_lines, struct fyai_md_blocks *blocks);
void fyai_tool_head_read_file(struct fyai_ctx *ctx, FILE *mf,
			      struct fy_generic_builder *gb, fy_generic args,
			      int preview_lines, struct fyai_md_blocks *blocks);
void fyai_tool_head_write_file(struct fyai_ctx *ctx, FILE *mf,
			       struct fy_generic_builder *gb, fy_generic args,
			       int preview_lines, struct fyai_md_blocks *blocks);
void fyai_tool_head_apply_patch(struct fyai_ctx *ctx, FILE *mf,
				struct fy_generic_builder *gb, fy_generic args,
				int preview_lines, struct fyai_md_blocks *blocks);
int fyai_tool_preview_lines(const struct fyai_cfg *cfg, const char *name);

/*
 * Call @fn for each stored turn of the exchanges that @sel selects, oldest
 * first. A nonzero return of @fn stops the walk. Returns 0, or -1.
 */
int fyai_display_foreach_turn(struct fyai_ctx *ctx,
			      const struct fyai_turn_selector_args *sel,
			      int (*fn)(void *arg, fy_generic turn), void *arg);

#endif
