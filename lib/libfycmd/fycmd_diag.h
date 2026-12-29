/*
 * fycmd_diag.h - diagnostics of lib/libfycmd
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYCMD_DIAG_H
#define FYCMD_DIAG_H

#include "libfydiag.h"

/* What lib/libfycmd reports into the sink of its caller. */
#define fycmd_error(_diag, _fmt, ...) \
	fyai_diag_type((_diag), FYAIET_ERROR, \
		       (_fmt) , ## __VA_ARGS__)

#endif
