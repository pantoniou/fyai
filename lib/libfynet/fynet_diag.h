/*
 * fynet_diag.h - diagnostics of lib/libfynet
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYNET_DIAG_H
#define FYNET_DIAG_H

#include "libfydiag.h"

/* What lib/libfynet reports into the sink of its caller. */
#define fynet_error(_diag, _fmt, ...) \
	fyai_diag_type((_diag), FYAIET_ERROR, \
		       (_fmt) , ## __VA_ARGS__)

#define fynet_error_check(_diag, _cond, _label, _fmt, ...) \
	fyai_diag_check((_diag), (_cond), _label, (_fmt) , \
			## __VA_ARGS__)

#endif
