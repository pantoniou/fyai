/* SPDX-License-Identifier: MIT */
#ifndef FYAI_CALL_PANE_H
#define FYAI_CALL_PANE_H

#include <stdbool.h>
#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

struct fyai_ctx;

/*
 * Show the call @call (its call_id) of the branch of this session in full, as
 * `fyai session call` does. Use a pane of the terminal host that
 * display/terminal_host selects (auto finds tmux or Rex), or a tile of the
 * work pane when there is none. Return 0, or -1 with the cause reported.
 */
int fyai_call_pane_open(struct fyai_ctx *ctx, const char *call);

/*
 * Find the group of the call @id: the calls of its response that run in
 * parallel, which share one diff, or the call alone when it runs on its own.
 * *@callsp is the sequence of the calls in order and *@outsp the sequence of
 * their outputs, null for a call with none. Both are built in @gb, which
 * rendering does not reset, as it does the transient builder. The display
 * records of the exchange and *@donep (every call has its output) are as for
 * fyai_call_find(). Return false when the branch has no such call.
 */
bool fyai_call_group(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		     const char *id, fy_generic *callsp, fy_generic *outsp,
		     fy_generic *outputsp, bool *donep);

/*
 * Find the call @id in the branch of this session. Return the call, its output
 * (invalid when it has none) and the display records of its exchange. *@donep
 * is true when the output exists. Return false when the branch has no such
 * call.
 */
bool fyai_call_find(struct fyai_ctx *ctx, const char *id, fy_generic *callp,
		    fy_generic *outp, fy_generic *outputsp, bool *donep);

#endif
