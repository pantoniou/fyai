/* SPDX-License-Identifier: MIT */
#ifndef FYAI_OUTPUT_H
#define FYAI_OUTPUT_H

#include <stdbool.h>
#include <stddef.h>

#include "fyai.h"

struct fyai_tool_meter;

enum fyai_output_tag {
	FYAI_OUTPUT_SYSTEM,
	FYAI_OUTPUT_USER,
	FYAI_OUTPUT_AGENT,
	FYAI_OUTPUT_ASSISTANT,
};

int fyai_output_begin(struct fyai_ctx *ctx, enum fyai_output_tag tag);
int fyai_output_append(struct fyai_ctx *ctx, const char *text, size_t len);
/* Append durable source that another path has already presented. */
int fyai_output_append_recorded(struct fyai_ctx *ctx, const char *text,
				size_t len);
int fyai_output_append_string(struct fyai_ctx *ctx, const char *text);
int fyai_output_printf(struct fyai_ctx *ctx, const char *fmt, ...)
	__attribute__((format(printf, 2, 3)));
int fyai_output_start_block(struct fyai_ctx *ctx);
int fyai_output_reasoning_append(struct fyai_ctx *ctx, const char *text);
int fyai_output_reasoning_finish(struct fyai_ctx *ctx);
/* Whether the assistant document holds an open reasoning section. */
bool fyai_output_reasoning_open(const struct fyai_ctx *ctx);
const char *fyai_output_markdown(const struct fyai_ctx *ctx, size_t *len);
long long fyai_output_estimated_tokens(const struct fyai_ctx *ctx);
bool fyai_output_renders_live(const struct fyai_ctx *ctx);
/* Close the rows presented so far, ahead of a tool block. */
int fyai_output_checkpoint(struct fyai_ctx *ctx);
int fyai_output_resume(struct fyai_ctx *ctx);
int fyai_output_add_fragment(struct fyai_ctx *ctx, const char *kind,
			     size_t start, size_t end, const char *lang,
			     const char *tool);
/*
 * Mark a tool title row and store the outcome that replay draws from.
 * @shown says that a path a mirror sees (a band, a session screen) presented
 * the call; the transcript store carries it, the stored fragment does not.
 */
bool fyai_output_owns_builder(struct fyai_ctx *ctx, struct fy_generic_builder *gb);
/*
 * Store a tool diff fragment. @digest names the object that holds the diff in
 * the CAS of @storage; either may be NULL when the diff was not stored.
 * @before and @after are the root hashes of the project states that the diff
 * lies between; they may be NULL. @calls is the sequence of the call ids of
 * the group that made the diff.
 */
int fyai_output_add_diff_fragment(struct fyai_ctx *ctx, size_t start, size_t end,
				  const char *digest, const char *storage,
				  const char *before, const char *after,
				  fy_generic calls);
int fyai_output_add_tool_head_fragment(struct fyai_ctx *ctx, size_t start,
				       size_t end, const char *tool,
				       const char *call, bool ok,
				       const char *cause,
				       const struct fyai_tool_meter *meter,
				       bool shown);
fy_generic fyai_output_finalize(struct fyai_ctx *ctx, fy_generic turn,
				bool aborted);
fy_generic fyai_output_record(struct fyai_ctx *ctx, fy_generic turn,
			      enum fyai_output_tag tag, const char *markdown);
void fyai_output_abort(struct fyai_ctx *ctx);
void fyai_output_cleanup(struct fyai_ctx *ctx);

const char *fyai_output_tag_name(enum fyai_output_tag tag);

#endif
