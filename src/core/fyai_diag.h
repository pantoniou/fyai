/*
 * fyai_diag.h - diagnostics of a context or a configuration
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_DIAG_H
#define FYAI_DIAG_H

#include "libfydiag.h"

struct fyai_ctx;
struct fyai_cfg;

/* NULL-safe sink accessors; keep this header free of the context layout. */
struct fyai_diag *fyai_ctx_diag(struct fyai_ctx *ctx);
struct fyai_diag *fyai_cfg_diag(struct fyai_cfg *cfg);

/* Context-scoped: the common case. */
#define fyai_error(_ctx, _fmt, ...) \
	fyai_diag_type(fyai_ctx_diag(_ctx), FYAIET_ERROR, (_fmt) , ## __VA_ARGS__)
#define fyai_warning(_ctx, _fmt, ...) \
	fyai_diag_type(fyai_ctx_diag(_ctx), FYAIET_WARNING, (_fmt) , ## __VA_ARGS__)
#define fyai_notice(_ctx, _fmt, ...) \
	fyai_diag_type(fyai_ctx_diag(_ctx), FYAIET_NOTICE, (_fmt) , ## __VA_ARGS__)
#define fyai_info(_ctx, _fmt, ...) \
	fyai_diag_type(fyai_ctx_diag(_ctx), FYAIET_INFO, (_fmt) , ## __VA_ARGS__)
#define fyai_debug(_ctx, _fmt, ...) \
	fyai_diag_type(fyai_ctx_diag(_ctx), FYAIET_DEBUG, (_fmt) , ## __VA_ARGS__)

/*
 * Report and jump to a cleanup label when @_cond does not hold. Only the error
 * severity jumps; a warning does not interrupt the flow.
 */
#define fyai_error_check(_ctx, _cond, _label, _fmt, ...) \
	do { \
		if (!(_cond)) { \
			fyai_error((_ctx), (_fmt) , ## __VA_ARGS__); \
			goto _label; \
		} \
	} while (0)

/* Configuration-scoped: option parsing and the verb argument hooks, which run
 * before there is a context to report into. */
#define fyai_cfg_error(_cfg, _fmt, ...) \
	fyai_diag_type(fyai_cfg_diag(_cfg), FYAIET_ERROR, (_fmt) , ## __VA_ARGS__)
#define fyai_cfg_warning(_cfg, _fmt, ...) \
	fyai_diag_type(fyai_cfg_diag(_cfg), FYAIET_WARNING, (_fmt) , ## __VA_ARGS__)
#define fyai_cfg_notice(_cfg, _fmt, ...) \
	fyai_diag_type(fyai_cfg_diag(_cfg), FYAIET_NOTICE, (_fmt) , ## __VA_ARGS__)

#define fyai_cfg_error_check(_cfg, _cond, _label, _fmt, ...) \
	do { \
		if (!(_cond)) { \
			fyai_cfg_error((_cfg), (_fmt) , ## __VA_ARGS__); \
			goto _label; \
		} \
	} while (0)

#endif
