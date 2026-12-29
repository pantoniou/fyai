/*
 * fyrpc_diag.h - diagnostics of lib/libfyrpc
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYRPC_DIAG_H
#define FYRPC_DIAG_H

#include "libfydiag.h"

/* What lib/libfyrpc reports into the sink of the caller, or of a connection. */
#define fyrpc_error(_diag, _fmt, ...) \
	fyai_diag_type((_diag), FYAIET_ERROR, \
		       (_fmt) , ## __VA_ARGS__)

#define fyrpc_debug(_diag, _fmt, ...) \
	fyai_diag_type((_diag), FYAIET_DEBUG, \
		       (_fmt) , ## __VA_ARGS__)

#define fyrpc_error_check(_diag, _cond, _label, _fmt, ...) \
	fyai_diag_check((_diag), (_cond), _label, (_fmt) , \
			## __VA_ARGS__)

#define fyrpc_conn_error(_conn, _fmt, ...) \
	fyai_diag_type((_conn)->diag, FYAIET_ERROR, \
		       (_fmt) , ## __VA_ARGS__)

#define fyrpc_conn_warning(_conn, _fmt, ...) \
	fyai_diag_type((_conn)->diag, FYAIET_WARNING, \
		       (_fmt) , ## __VA_ARGS__)

#define fyrpc_conn_debug(_conn, _fmt, ...) \
	fyai_diag_type((_conn)->diag, FYAIET_DEBUG, \
		       (_fmt) , ## __VA_ARGS__)

#define fyrpc_conn_error_check(_conn, _cond, _label, _fmt, ...) \
	fyai_diag_check((_conn)->diag, (_cond), _label, (_fmt) , \
			## __VA_ARGS__)

#endif
