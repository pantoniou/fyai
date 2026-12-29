/*
 * fydiff_diag.h - diagnostics of lib/libfydiff
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYDIFF_DIAG_H
#define FYDIFF_DIAG_H

#include "libfydiag.h"

/* What lib/libfydiff reports into the sink of its caller. */
#define fydiff_error_check(_diag, _cond, _label, _fmt, ...) \
	fyai_diag_check((_diag), (_cond), _label, (_fmt) , \
			## __VA_ARGS__)

#endif
