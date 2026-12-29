/*
 * fybroker_diag.h - diagnostics of lib/libfybroker
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYBROKER_DIAG_H
#define FYBROKER_DIAG_H

#include "libfydiag.h"

/* What lib/libfybroker reports into the sink of its caller. */
#define fybroker_error_check(_diag, _cond, _label, _fmt, ...) \
	fyai_diag_check((_diag), (_cond), _label, (_fmt) , \
			## __VA_ARGS__)

/* The rate limits that a provider reports, in the trace. */
#define fybroker_ratelimit_trace(_diag, ...) \
	fyai_diag_tracef((_diag), "ratelimit", __VA_ARGS__)

#endif
