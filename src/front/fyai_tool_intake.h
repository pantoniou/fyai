/* SPDX-License-Identifier: MIT */
#ifndef FYAI_TOOL_INTAKE_H
#define FYAI_TOOL_INTAKE_H

#include <stddef.h>

struct fyai_ctx;
struct fyai_tool_intake;

enum fyai_tool_intake_state {
	FYAI_TOOL_INTAKE_IDLE,
	FYAI_TOOL_INTAKE_WAITING,
	FYAI_TOOL_INTAKE_SHOWN,
};

/*
 * Live indicator shown while the model streams a tool call: a band displaying
 * the call title and accumulated argument size. The title incorporates the
 * initial complete scalar argument values (such as a shell description). Like
 * a shell band, it opens after display/work_open_delay_ms in the work pane or
 * immediately inline, so short calls do not flash. Owned by a stream response.
 */
struct fyai_tool_intake *fyai_tool_intake_create(struct fyai_ctx *ctx);

/*
 * Record @len bytes of streamed argument @text for call @index. @name is the
 * tool name, or "" before the provider sends it. A new @index closes the
 * indicator for the previous call.
 */
void fyai_tool_intake_grow(struct fyai_tool_intake *in, size_t index,
			   const char *name, const char *text, size_t len);

/* Close the indicator for call @index once its arguments are complete. */
void fyai_tool_intake_end(struct fyai_tool_intake *in, size_t index);

/* Close any active indicator when the response stops or retries. */
void fyai_tool_intake_stop(struct fyai_tool_intake *in);

/* Return the current state of @in (IDLE when NULL). */
enum fyai_tool_intake_state fyai_tool_intake_state(const struct fyai_tool_intake *in);

void fyai_tool_intake_destroy(struct fyai_tool_intake *in);

#endif
