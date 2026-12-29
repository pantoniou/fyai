/*
 * libfydiag.h - collected diagnostics
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef LIBFYDIAG_H
#define LIBFYDIAG_H

#include <stdbool.h>
#include <stdio.h>

#include <libfyaml/libfyaml-atomics.h>
#include <libfyaml/libfyaml-generic.h>
#include <libfyaml/libfyaml-util.h>

enum fyai_error_type {
	FYAIET_DEBUG,
	FYAIET_INFO,
	FYAIET_NOTICE,
	FYAIET_WARNING,
	FYAIET_ERROR,
	FYAIET_COUNT,
};

/*
 * The domain of a diagnostic is the subsystem that it belongs to; drained as
 * the message prefix, so FYAIEM_CONFIG prints "config: ...". It is a string
 * with the life of the program, a literal; NULL is no domain. A record holds
 * its own copy. These are the domains of fyai.
 */
#define FYAIEM_UNKNOWN	NULL
#define FYAIEM_CONFIG	"config"
#define FYAIEM_AUTH	"auth"
#define FYAIEM_CATALOG	"catalog"
#define FYAIEM_STORAGE	"storage"
#define FYAIEM_SESSION	"session"
#define FYAIEM_TOOLS	"tools"
#define FYAIEM_STREAM	"stream"
#define FYAIEM_DISPLAY	"display"
#define FYAIEM_SECRET	"secret"
#define FYAIEM_INIT	"init"
#define FYAIEM_LOG	"logging"
#define FYAIEM_EVENT	"event"
#define FYAIEM_SKILL	"skill"
#define FYAIEM_MEDIA	"media"
#define FYAIEM_REMOTE	"remote"

/*
 * A diagnostic sink. It is opaque: make it with fyai_diag_create() and release
 * it with fyai_diag_destroy().
 */
struct fyai_diag;

/*
 * A bare drain leaves out the module prefix: the popup of the log shows the
 * cause. A NULL sink is never bare.
 */
void fyai_diag_set_bare(struct fyai_diag *diag, bool bare)
	FY_EXPORT;
/* The highest severity drained since the last call, and clear it. */
enum fyai_error_type fyai_diag_take_drained_max(struct fyai_diag *diag)
	FY_EXPORT;

/* Enable or disable the severity @type. A NULL sink has no mask. */
void fyai_diag_enable(struct fyai_diag *diag, enum fyai_error_type type,
		      bool on)
	FY_EXPORT;
/* Drain the file, the line and the function of each diagnostic, or not. */
void fyai_diag_set_source(struct fyai_diag *diag, bool on)
	FY_EXPORT;
bool fyai_diag_source(const struct fyai_diag *diag)
	FY_EXPORT;

/* A new sink, which collects and reports to standard error. NULL: no memory. */
struct fyai_diag *fyai_diag_create(void)
	FY_EXPORT;
/* Drain @diag and release it. NULL is permitted. */
void fyai_diag_destroy(struct fyai_diag *diag)
	FY_EXPORT;
/*
 * The sink that drops everything. It never changes and is never released;
 * fyai_diag_destroy() ignores it.
 */
struct fyai_diag *fyai_diag_muted(void)
	FY_EXPORT;
/* Set the drain target. */
void fyai_diag_set_fp(struct fyai_diag *diag, FILE *fp)
	FY_EXPORT;

/*
 * Print every collected diagnostic to the target of @diag and reset the sink. Call at a
 * point where stderr output cannot tear an in-flight render - the end of a
 * turn, of a slash command, or of a verb - never in the middle of one.
 *
 * The reset invalidates every generic built into the builder of @diag, which is sound
 * only because a diagnostic holds no reference to any other builder: see
 * fyai_diagf().
 *
 * Raising is safe from any thread, but draining is not concurrent with it: the
 * list is claimed atomically, yet the reset that follows invalidates @gb for
 * everyone, including a raiser that has just built an item and not yet
 * published it. Drain only where the raisers are quiescent - which is what the
 * turn and verb boundaries are.
 */
void fyai_diag_drain(struct fyai_diag *diag)
	FY_EXPORT;

/*
 * Give each record that a drain reports to @fn, before it is written: a
 * mapping of type, module, msg, file, line and func, borrowed for the call.
 * The tap belongs to the sink; NULL removes it.
 */
typedef void (*fyai_diag_drain_fn)(void *user, fy_generic item);
void fyai_diag_drain_tap(struct fyai_diag *diag, fyai_diag_drain_fn fn,
			 void *user)
	FY_EXPORT;

/* Write @item, a record of a drain, as the drain writes it. */
void fyai_diag_format_item(FILE *fp, fy_generic item, bool source,
			   bool module_prefix)
	FY_EXPORT;

/* Render collected errors but do not remove them. The caller owns the string. */
char *fyai_diag_string(struct fyai_diag *diag)
	FY_EXPORT;

/* Move collected diagnostics to @gb. Another process receives them. */
fy_generic fyai_diag_take_generic(struct fyai_diag *diag,
				  struct fy_generic_builder *gb)
	FY_EXPORT;

/* This prefix identifies a diagnostic from another process. */
#define FYAI_DIAG_MARK_OPEN '['

/*
 * Adopt transferred diagnostics. Add @origin if they have no marker. Keep a
 * record only when @filter returns true for it; a NULL filter keeps all. The
 * record is borrowed for the call.
 */
typedef bool (*fyai_diag_filter_fn)(void *user, fy_generic item);
void fyai_diag_adopt(struct fyai_diag *diag, fy_generic list,
		     const char *origin, fyai_diag_filter_fn filter,
		     void *user)
	FY_EXPORT;

/* True once an error has been raised and not yet drained or reset. */
bool fyai_diag_got_error(struct fyai_diag *diag)
	FY_EXPORT;

/*
 * True while a notice, a warning, or an error waits for a drain. Debug and
 * info records are a trace of the run, not a message to the user.
 */
bool fyai_diag_pending(struct fyai_diag *diag)
	FY_EXPORT;

/*
 * Discard the collected diagnostics without reporting them: the caller
 * recovered, so its complaints are moot - and dropping the error with them lets
 * the next failure be reported as the cause again. Use it where a failure is
 * tried and then worked around, not to silence one.
 */
void fyai_diag_reset(struct fyai_diag *diag)
	FY_EXPORT;

/*
 * Raise one diagnostic. @diag may be NULL, in which case the message goes
 * straight to stderr - which is what keeps the sink-less callers (anything
 * running before the configuration is set up, and the leaf helpers that take
 * neither a context nor a configuration) working unchanged.
 *
 * The format is expanded into a plain buffer before it is interned, so the
 * result never points into another builder's storage. Do not hand a foreign
 * fy_generic to a diagnostic; format it first, or fyai_diag_drain()'s reset
 * would leave a dangling reference behind.
 *
 * An error raised while an error is already collected is demoted to debug: the
 * first one is the cause, and the ones behind it are only each caller noticing
 * that its callee failed. That is what lets a cleanup path keep its "could not
 * do X" without burying the reason underneath it. Draining reports the cause
 * and clears the state, so the next failure is a cause again.
 */
void fyai_diagf(struct fyai_diag *diag, enum fyai_error_type type,
		const char *domain, const char *file, int line,
		const char *func, const char *fmt, ...)
	FY_FORMAT(printf, 7, 8)
	FY_EXPORT;

/*
 * A record is structured data for a named log, such as one finished request.
 * A component hands it to its sink, and the application that owns the sink
 * installs the writer. @record is borrowed for the call. A sink with no
 * writer, a muted sink and NULL drop it.
 */
typedef void (*fyai_diag_record_fn)(void *user, const char *channel,
				    fy_generic record);
void fyai_diag_set_record_tap(struct fyai_diag *diag, fyai_diag_record_fn fn,
			      void *user)
	FY_EXPORT;
void fyai_diag_record(struct fyai_diag *diag, const char *channel,
		      fy_generic record)
	FY_EXPORT;

/*
 * The cause of the failed parse that made @v, with its line and column, in
 * @buf. False when @v carries no diagnostic.
 */
bool fyai_diag_parse_text(fy_generic v, char *buf, size_t size)
	FY_EXPORT;

/*
 * The trace file of a sink. The caller configures it: the library reads no
 * variable and makes no directory. A NULL or muted sink traces nothing.
 * fyai_diag_destroy() closes it.
 */
struct fyai_diag_trace_cfg {
	const char *path;		/* its directory must exist */
	enum fyai_error_type level;	/* the lowest severity recorded */
	const char *tag;		/* NULL: keep the present label */
};

/*
 * Open the trace, in place of one that is open. NULL, or a NULL path, turns
 * tracing off. -1 when the file does not open, or when there is no sink to
 * keep it; nothing is reported.
 */
int fyai_diag_trace_open(struct fyai_diag *diag,
			 const struct fyai_diag_trace_cfg *cfg)
	FY_EXPORT;

/* Set the process label used in later trace records. */
void fyai_diag_trace_tag(struct fyai_diag *diag, const char *tag)
	FY_EXPORT;

/* Reopen the trace after a forked child closes inherited descriptors. */
void fyai_diag_trace_reopen(struct fyai_diag *diag)
	FY_EXPORT;

/* The trace file that @diag writes, or NULL when tracing is off. */
const char *fyai_diag_trace_path(const struct fyai_diag *diag)
	FY_EXPORT;

/*
 * Give each trace record to @fn, whether or not the trace file is on: the kind
 * (`error`, `warning`, or the kind of an event), and its text. The recording of
 * a session takes the records as markers. The tap belongs to this process: a
 * forked child clears it. NULL removes it.
 */
typedef void (*fyai_diag_tap_fn)(const char *kind, const char *text, void *user);
void fyai_diag_trace_tap(struct fyai_diag *diag, fyai_diag_tap_fn fn,
			 void *user)
	FY_EXPORT;

/* Record a non-diagnostic process event. */
void fyai_diag_tracef(struct fyai_diag *diag, const char *kind,
		      const char *fmt, ...)
	FY_FORMAT(printf, 3, 4)
	FY_EXPORT;

/*
 * Each source file using the macros below names its subsystem first:
 *
 *	#define FYAI_MODULE FYAIEM_CONFIG
 *
 * FYAI_MODULE is read where a macro is expanded, not where this header is
 * included, so the define only has to precede the first use. There is no
 * default on purpose: a file that raises diagnostics without naming its module
 * fails to compile rather than reporting them as coming from nowhere.
 */

#define fyai_diag_type(_diag, _type, _fmt, ...) \
	fyai_diagf((_diag), (_type), FYAI_MODULE, __FILE__, __LINE__, \
		   __func__, (_fmt) , ## __VA_ARGS__)

/*
 * The same over the sink of a component: a component holds the sink as a
 * dependency, and no context stands behind it.
 */
#define fyai_diag_check(_diag, _cond, _label, _fmt, ...) \
	do { \
		if (!(_cond)) { \
			fyai_diag_type((_diag), FYAIET_ERROR, (_fmt) , \
				       ## __VA_ARGS__); \
			goto _label; \
		} \
	} while (0)

#endif
