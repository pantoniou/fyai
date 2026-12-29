/*
 * fysandbox_diag.h - diagnostics of lib/libfysandbox
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYSANDBOX_DIAG_H
#define FYSANDBOX_DIAG_H

#include "libfydiag.h"

/* What lib/libfysandbox reports into the sink of its caller. */
#define fysandbox_error(_diag, _fmt, ...) \
	fyai_diag_type((_diag), FYAIET_ERROR, \
		       (_fmt) , ## __VA_ARGS__)

#endif
