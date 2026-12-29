/*
 * fymcp_diag.h - diagnostics of lib/libfymcp
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYMCP_DIAG_H
#define FYMCP_DIAG_H

#include "libfydiag.h"

/* What lib/libfymcp reports into the sink of the client, or of the client of a server. */
#define fymcp_error(_mc, _fmt, ...) \
	fyai_diag_type((_mc)->diag, FYAIET_ERROR, \
		       (_fmt) , ## __VA_ARGS__)

#define fymcp_warning(_mc, _fmt, ...) \
	fyai_diag_type((_mc)->diag, FYAIET_WARNING, \
		       (_fmt) , ## __VA_ARGS__)

#define fymcp_notice(_mc, _fmt, ...) \
	fyai_diag_type((_mc)->diag, FYAIET_NOTICE, \
		       (_fmt) , ## __VA_ARGS__)

#define fymcp_error_check(_mc, _cond, _label, _fmt, ...) \
	fyai_diag_check((_mc)->diag, (_cond), _label, (_fmt) , \
			## __VA_ARGS__)

#define fymcp_server_error(_mcp, _fmt, ...) \
	fyai_diag_type(fymcp_owner(_mcp)->diag, FYAIET_ERROR, \
		       (_fmt) , ## __VA_ARGS__)

#define fymcp_server_warning(_mcp, _fmt, ...) \
	fyai_diag_type(fymcp_owner(_mcp)->diag, FYAIET_WARNING, \
		       (_fmt) , ## __VA_ARGS__)

#define fymcp_server_debug(_mcp, _fmt, ...) \
	fyai_diag_type(fymcp_owner(_mcp)->diag, FYAIET_DEBUG, \
		       (_fmt) , ## __VA_ARGS__)

#define fymcp_server_error_check(_mcp, _cond, _label, _fmt, ...) \
	fyai_diag_check(fymcp_owner(_mcp)->diag, (_cond), _label, (_fmt) , \
			## __VA_ARGS__)

/* The events of a server, in the trace. */
#define fymcp_event_trace(_mcp, ...) \
	fyai_diag_tracef(fymcp_owner(_mcp)->diag, "event", __VA_ARGS__)

#endif
