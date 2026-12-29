/*
 * fyai_trace.h - the trace records of each subsystem
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_TRACE_H
#define FYAI_TRACE_H

#include "fyai_diag.h"

/* Each trace record has a kind: its subsystem has one helper for it. */

/* Subsystems that stand on a context. */
#define fyai_agent_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "agent", __VA_ARGS__)
#define fyai_claude_cli_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "claude-code", __VA_ARGS__)
#define fyai_event_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "event", __VA_ARGS__)
#define fyai_exec_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "exec", __VA_ARGS__)
#define fyai_fleet_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "fleet", __VA_ARGS__)
#define fyai_flowfence_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "flowfence", __VA_ARGS__)
#define fyai_model_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "model", __VA_ARGS__)
#define fyai_page_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "page", __VA_ARGS__)
#define fyai_query_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "query", __VA_ARGS__)
#define fyai_reap_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "reap", __VA_ARGS__)
#define fyai_reqcache_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "request-cache", __VA_ARGS__)
#define fyai_session_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "session", __VA_ARGS__)
#define fyai_shell_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "shell", __VA_ARGS__)
#define fyai_sinkunit_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "sinkunit", __VA_ARGS__)
#define fyai_spawn_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "spawn", __VA_ARGS__)
#define fyai_sync_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "sync", __VA_ARGS__)
#define fyai_terminal_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "terminal", __VA_ARGS__)
#define fyai_title_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "title", __VA_ARGS__)
#define fyai_tool_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "tool", __VA_ARGS__)
#define fyai_turn_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "turn", __VA_ARGS__)
#define fyai_ui_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "ui", __VA_ARGS__)
#define fyai_workpane_trace(_ctx, ...) \
	fyai_diag_tracef(fyai_ctx_diag(_ctx), "workpane", __VA_ARGS__)

/* Components that have a sink of their own. */
#define fyai_evcore_trace(_core, ...) \
	fyai_diag_tracef((_core)->ops->diag(_core), "event", __VA_ARGS__)
#define fyai_scope_trace(_scope, ...) \
	fyai_diag_tracef((_scope)->diag, "scope", __VA_ARGS__)
#define fyai_transport_trace(_tp, ...) \
	fyai_diag_tracef((_tp)->diag, "transport", __VA_ARGS__)
#define fyai_waitq_trace(_q, ...) \
	fyai_diag_tracef((_q)->diag, "event", __VA_ARGS__)

#endif
