/*
 * fyai_diag.c - collected diagnostics
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-allocator.h>

#include "libfydiag.h"

/*
 * A diagnostic sink. Owns its builder outright: nothing else builds into @gb,
 * so a drain can reclaim every message at once with
 * fy_generic_builder_reset().
 *
 * It deliberately does not reuse an existing builder. ctx->transient_gb is
 * destroyed (not rewound) at the end of every turn and does not exist at all
 * before fyai_run() declares the context - which is where a third of the
 * diagnostics in the tree are raised. ctx->gb/durable_gb is the
 * content-addressed arena and must never see a diagnostic.
 *
 * @list is the raw generic word rather than an fy_generic so it can be updated
 * atomically: the builder is thread safe, but publishing an appended sequence
 * is a read-modify-write that would drop diagnostics if two threads raced. See
 * fyai_diagf() for the lock-free append and fyai_diag_drain() for the one
 * ordering rule the CAS does not buy.
 */
struct fyai_diag {
	struct fy_generic_builder *gb;
	FY_ATOMIC(fy_generic_value) list; /* sequence of diagnostic mappings */
	FILE *fp;			/* drain target, stderr by default */
	unsigned int mask;		/* 1u << type, per enabled severity */
	bool source;			/* drain the file/line/func origin */
	fyai_diag_record_fn record;	/* the writer of the logs */
	void *record_user;
	bool collect;			/* false: drain each diagnostic at once */
	/* The settings of the drain; the thread that drains uses them. */
	bool bare;			/* leave out the module prefix */
	enum fyai_error_type drained_max;
	fyai_diag_drain_fn tap;
	void *tap_user;
	/* The append-only, unbuffered trace log. */
	int trace_fd;			/* -1 when no file takes it */
	char *trace_file;
	enum fyai_error_type trace_level;
	char trace_tag[128];
	fyai_diag_tap_fn trace_tap;
	void *trace_tap_user;
};

/*
 * The severity label. An error carries none: it is the overwhelming default and
 * the subsystem prefix already reads as a failure, so labelling every one of
 * them would only add noise to the messages this replaces.
 */
static const char *const diag_type_names[FYAIET_COUNT] = {
	[FYAIET_DEBUG]		= "debug",
	[FYAIET_INFO]		= "info",
	[FYAIET_NOTICE]		= "note",
	[FYAIET_WARNING]	= "warning",
	[FYAIET_ERROR]		= NULL,
};

/*
 * A record of an earlier version holds its domain as a number, the index into
 * this list. Remove it at the next change of the protocol.
 */
static const char *const diag_old_modules[] = {
	NULL, "config", "auth", "catalog", "storage", "session", "tools",
	"stream", "display", "secret", "init", "logging", "event", "skill",
	"media", "remote",
};

/*
 * The domain in @module, the field of a record, or NULL for none. The result
 * can point into @module.
 */
static const char *diag_domain(const fy_generic *module)
{
	const char *domain;
	long long n;

	if (fy_is_string(*module)) {
		domain = fy_castp(module, "");
		return *domain ? domain : NULL;
	}
	n = fy_cast(*module, 0LL);
	if (n < 0 || n >= (long long)(sizeof(diag_old_modules) /
				      sizeof(diag_old_modules[0])))
		return NULL;
	return diag_old_modules[n];
}

/* Open the file of the trace, and fail without raising a diagnostic. */
static int trace_open_file(struct fyai_diag *diag)
{
	int rc;

	if (!diag->trace_file)
		return -1;
	diag->trace_fd = open(diag->trace_file,
			      O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
	if (diag->trace_fd < 0)
		return -1;
	/* Keep the trace clear of the tool-child control descriptors. */
	rc = fcntl(diag->trace_fd, F_DUPFD_CLOEXEC, 10);
	if (rc >= 0) {
		close(diag->trace_fd);
		diag->trace_fd = rc;
	}
	fyai_diag_tracef(diag, "start", "pid %ld, parent %ld",
			 (long)getpid(), (long)getppid());
	return 0;
}

/* Whether @diag holds trace state: the muted sink is shared and has none. */
static bool trace_owner(const struct fyai_diag *diag)
{
	return diag && diag != fyai_diag_muted();
}

static void trace_close(struct fyai_diag *diag)
{
	if (diag->trace_fd >= 0)
		close(diag->trace_fd);
	diag->trace_fd = -1;
	free(diag->trace_file);
	diag->trace_file = NULL;
}

int fyai_diag_trace_open(struct fyai_diag *diag,
			 const struct fyai_diag_trace_cfg *cfg)
{
	if (!trace_owner(diag))
		return cfg && cfg->path ? -1 : 0;
	trace_close(diag);
	diag->trace_level = FYAIET_DEBUG;
	if (!cfg || !cfg->path)
		return 0;
	diag->trace_level = cfg->level;
	if (cfg->tag)
		fyai_diag_trace_tag(diag, cfg->tag);
	diag->trace_file = strdup(cfg->path);
	return trace_open_file(diag);
}

void fyai_diag_trace_reopen(struct fyai_diag *diag)
{
	if (!trace_owner(diag))
		return;
	/* The inherited descriptor was closed and its number may be reused. */
	diag->trace_fd = -1;
	(void)trace_open_file(diag);
}

const char *fyai_diag_trace_path(const struct fyai_diag *diag)
{
	return diag && diag != fyai_diag_muted() && diag->trace_fd >= 0 ?
		diag->trace_file : NULL;
}

void fyai_diag_trace_tag(struct fyai_diag *diag, const char *tag)
{
	if (!trace_owner(diag))
		return;
	if (!tag)
		tag = "";
	snprintf(diag->trace_tag, sizeof(diag->trace_tag), "%s", tag);
}

/* One record, one write(2): a partial line would be read as another one. */
static void trace_write(const struct fyai_diag *diag, const char *head,
			const char *body)
{
	struct timespec ts;
	struct tm tm;
	char stamp[32];
	char *rec, *p, *cur;
	ssize_t wr;
	int len;

	if (clock_gettime(CLOCK_REALTIME, &ts) ||
	    !gmtime_r(&ts.tv_sec, &tm))
		return;
	len = (int)strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%S", &tm);
	if (!len)
		return;
	rec = fy_sprintfa("%s.%06ldZ %ld %s%s%s%s%s\n", stamp,
			   (long)(ts.tv_nsec / 1000), (long)getpid(),
			   *diag->trace_tag ? "[" : "", diag->trace_tag,
			   *diag->trace_tag ? "] " : "", head, body ? body : "");
	len = (int)strlen(rec);
	/* Replace line breaks in the trace record. */
	for (p = rec; *p; p++) {
		if (p[0] == '\n' && p[1])
			p[0] = ' ';
		else if (p[0] == '\r')
			p[0] = ' ';
	}
	/* Write the complete record. Continue after a short write. */
	cur = rec;
	while (len > 0) {
		wr = write(diag->trace_fd, cur, (size_t)len);
		if (wr < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (!wr)
			break;
		cur += wr;
		len -= (int)wr;
	}
}

void fyai_diag_trace_tap(struct fyai_diag *diag, fyai_diag_tap_fn fn,
			 void *user)
{
	if (!trace_owner(diag))
		return;
	diag->trace_tap = fn;
	diag->trace_tap_user = user;
}

void fyai_diag_tracef(struct fyai_diag *diag, const char *kind,
		      const char *fmt, ...)
{
	va_list ap;
	char *body;
	char *head;

	/* The tap sees the event even when no file takes it. */
	if (!trace_owner(diag) || !fmt ||
	    (diag->trace_fd < 0 && !diag->trace_tap))
		return;
	va_start(ap, fmt);
	body = fy_vsprintfa(fmt, ap);
	va_end(ap);
	if (diag->trace_tap)
		diag->trace_tap(kind ? kind : "trace", body,
				diag->trace_tap_user);
	if (diag->trace_fd < 0)
		return;
	head = fy_sprintfa("%s: ", kind ? kind : "trace");
	trace_write(diag, head, body);
}

/* Record one raise, whatever the sink then does with it. */
static void trace_diag(struct fyai_diag *diag, enum fyai_error_type type,
		       const char *domain, const char *msg, const char *file,
		       int line, const char *func)
{
	char *head, *body;

	if (!trace_owner(diag))
		return;
	if (diag->trace_tap && type >= FYAIET_WARNING)
		diag->trace_tap(diag_type_names[type] ?
					diag_type_names[type] : "error",
				msg, diag->trace_tap_user);
	if (diag->trace_fd < 0 || type < diag->trace_level)
		return;
	head = fy_sprintfa("%s %s: ",
			    diag_type_names[type] ? diag_type_names[type] : "error",
			    domain ? domain : "-");
	body = fy_sprintfa("%s (%s:%d %s)", msg, file ? file : "-", line,
			    func ? func : "-");
	trace_write(diag, head, body);
}

/*
 * The sink of a configuration that was given none, such as a scratch copy
 * that a function fills in to check it: nothing is enabled and nothing is
 * collected. It is shared by every such copy, so it never changes. A NULL
 * context or configuration is another case, and reports at once.
 */
static const struct fyai_diag diag_muted;

struct fyai_diag *fyai_diag_muted(void)
{
	/* Never written: every mutation checks for the muted sink first. */
	return (struct fyai_diag *)&diag_muted;
}

void fyai_diag_set_fp(struct fyai_diag *diag, FILE *fp)
{
	if (diag && diag != &diag_muted)
		diag->fp = fp;
}

void fyai_diag_enable(struct fyai_diag *diag, enum fyai_error_type type,
		      bool on)
{
	if (!diag || diag == &diag_muted)
		return;
	if (on)
		diag->mask |= 1u << type;
	else
		diag->mask &= ~(1u << type);
}

void fyai_diag_set_source(struct fyai_diag *diag, bool on)
{
	if (diag && diag != &diag_muted)
		diag->source = on;
}

bool fyai_diag_source(const struct fyai_diag *diag)
{
	return diag && diag->source;
}

void fyai_diag_set_bare(struct fyai_diag *diag, bool bare)
{
	if (diag && diag != &diag_muted)
		diag->bare = bare;
}

enum fyai_error_type fyai_diag_take_drained_max(struct fyai_diag *diag)
{
	enum fyai_error_type max;

	if (!diag || diag == &diag_muted)
		return FYAIET_DEBUG;
	max = diag->drained_max;
	diag->drained_max = FYAIET_DEBUG;
	return max;
}

void fyai_diag_set_record_tap(struct fyai_diag *diag, fyai_diag_record_fn fn,
			      void *user)
{
	if (!diag || diag == &diag_muted)
		return;
	diag->record = fn;
	diag->record_user = user;
}

void fyai_diag_record(struct fyai_diag *diag, const char *channel,
		      fy_generic record)
{
	if (diag && diag->record && channel)
		diag->record(diag->record_user, channel, record);
}

/* Format the first collected parser diagnostic without its input address. */
bool fyai_diag_parse_text(fy_generic v, char *buf, size_t size)
{
	fy_generic diag, rec, gmsg, gcontent;
	const char *msg, *content, *excerpt;
	long long line, column;
	size_t len;

	diag = fy_generic_get_diag(v);
	if (!fy_is_valid(diag) || fy_is_null(diag) || !fy_len(diag))
		return false;
	/* The first record is the cause; the rest follow from it. */
	rec = fy_is_sequence(diag) ? fy_get_at(diag, 0) : diag;
	gmsg = fy_get(rec, "message");
	msg = fy_is_string(gmsg) ? fy_castp(&gmsg, "") : "malformed JSON";
	line = fy_get(rec, "line", 0LL);
	column = fy_get(rec, "column", 0LL);
	gcontent = fy_get(rec, "content");
	content = fy_is_string(gcontent) ? fy_castp(&gcontent, "") : "";
	len = strlen(content);
	excerpt = len > 76 ? content + len - 76 : content;
	snprintf(buf, size, "%s at line %lld column %lld%s%s%s", msg, line,
		 column, *excerpt ? ": " : "", len > 76 ? "..." : "",
		 excerpt);
	return true;
}

struct fyai_diag *fyai_diag_create(void)
{
	struct fy_generic_builder_cfg gb_cfg;
	struct fyai_diag *diag;

	diag = calloc(1, sizeof(*diag));
	if (!diag)
		return NULL;

	memset(&gb_cfg, 0, sizeof(gb_cfg));
	gb_cfg.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED;
	diag->gb = fy_generic_builder_create(&gb_cfg);
	if (!diag->gb) {
		free(diag);
		return NULL;
	}

	/* Not the all-zero word: an empty sequence is a tagged value. */
	fy_atomic_store(&diag->list, fy_seq_empty_value);
	diag->fp = stderr;
	diag->collect = true;
	diag->source = false;
	diag->trace_fd = -1;
	diag->trace_level = FYAIET_DEBUG;
	/* Debug and info stay off until the configuration turns them on. */
	diag->mask = (1u << FYAIET_NOTICE) | (1u << FYAIET_WARNING) |
		     (1u << FYAIET_ERROR);
	return diag;
}

void fyai_diag_destroy(struct fyai_diag *diag)
{
	if (!diag || diag == &diag_muted)
		return;

	/* Nothing collected may be dropped silently. */
	fyai_diag_drain(diag);
	trace_close(diag);
	fy_generic_builder_destroy(diag->gb);
	free(diag);
}

/* Format one diagnostic onto @fp, in the shape the subsystems used to print by
 * hand: "<domain>: [<severity>: ]<message>". */
static void diag_emit(FILE *fp, bool source, bool module_prefix,
		      enum fyai_error_type type,
		      const char *domain, const char *msg,
		      const char *file, int line, const char *func)
{
	const char *typename;

	typename = (unsigned int)type < FYAIET_COUNT ?
			diag_type_names[type] : NULL;

	if (domain && module_prefix)
		fprintf(fp, "%s: ", domain);
	if (typename)
		fprintf(fp, "%s: ", typename);
	fprintf(fp, "%s\n", msg);

	if (source && file && *file)
		fprintf(fp, "  at %s:%d %s()\n", file, line, func ? func : "");
}

bool fyai_diag_pending(struct fyai_diag *diag)
{
	fy_generic item, list;

	if (!diag || !diag->gb)
		return false;
	list.v = fy_atomic_load(&diag->list);
	fy_foreach(item, list)
		if (fy_get(item, "type", 0LL) >= (long long)FYAIET_NOTICE)
			return true;
	return false;
}

bool fyai_diag_got_error(struct fyai_diag *diag)
{
	fy_generic item, list;

	if (!diag || !diag->gb)
		return false;

	list.v = fy_atomic_load(&diag->list);
	fy_foreach(item, list) {
		if (fy_get(item, "type", 0LL) == (long long)FYAIET_ERROR)
			return true;
	}
	return false;
}

void fyai_diag_reset(struct fyai_diag *diag)
{
	if (!diag || !diag->gb)
		return;

	fy_atomic_store(&diag->list, fy_seq_empty_value);
	fy_generic_builder_reset(diag->gb);
}

void fyai_diagf(struct fyai_diag *diag, enum fyai_error_type type,
		const char *domain, const char *file, int line,
		const char *func, const char *fmt, ...)
{
	fy_generic item, old, new;
	va_list ap;
	char *msg;

	if (!fmt)
		return;
	va_start(ap, fmt);
	msg = fy_vsprintfa(fmt, ap);
	va_end(ap);

	/* Record the severity before a filter changes it. */
	trace_diag(diag, type, domain, msg, file, line, func);

	/*
	 * The first error is the cause; the errors behind it are the callers
	 * unwinding, each noticing its callee failed. Demote those to debug so
	 * a generic "X failed" cannot bury the reason - and so a cleanup path
	 * does not have to choose between saying nothing and adding noise.
	 */
	if (type == FYAIET_ERROR && fyai_diag_got_error(diag))
		type = FYAIET_DEBUG;

	if (diag && !(diag->mask & (1u << type))) {
		return;
	}

	/*
	 * No sink, or one that is not collecting: report at once. This is the
	 * path every caller without a configuration takes, so a diagnostic is
	 * never lost merely because it was raised too early.
	 */
	if (!diag || !diag->gb || !diag->collect) {
		diag_emit(diag ? diag->fp : stderr,
			  diag ? diag->source : false,
			  !(diag && diag->bare), type, domain, msg, file,
			  line, func);
		return;
	}

	/*
	 * @msg is interned into the sink's own builder; nothing here points
	 * into another builder, which is what lets a drain reset @gb wholesale.
	 */
	item = fy_mapping(diag->gb,
			  "type", (long long)type,
			  "module", domain ? domain : "",
			  "msg", msg,
			  "file", file ? file : "",
			  "line", (long long)line,
			  "func", func ? func : "");
	if (fy_is_invalid(item))
		return;

	/*
	 * Publish lock-free. The builder is thread safe, but appending is a
	 * read-modify-write of the list word, so a plain store would drop a
	 * diagnostic whenever two threads raised at once. The CAS reloads the
	 * losing side's expectation, and the retry re-appends onto whatever
	 * won. A lost race orphans the sequence it built; that is garbage in
	 * @gb until the next drain resets it, which is cheaper than the
	 * coordination avoiding it would cost.
	 */
	old.v = fy_atomic_load(&diag->list);
	do {
		new = fy_append(diag->gb, old, item);
		if (fy_is_invalid(new))
			return;
	} while (!fy_atomic_compare_exchange_weak(&diag->list, &old.v, new.v));
}

/* Render one collected item onto @fp. The item may live in any builder. */
static void diag_emit_item(FILE *fp, bool source, bool module_prefix,
			   fy_generic item)
{
	fy_generic module, msg, file, func;

	msg = fy_get(item, "msg", fy_invalid);
	if (fy_is_invalid(msg))
		return;
	/* Held in locals so fy_castp() has stable storage to point into: a
	 * short string lives inline in the generic word. */
	file = fy_get(item, "file", fy_invalid);
	func = fy_get(item, "func", fy_invalid);
	module = fy_get(item, "module", fy_invalid);
	diag_emit(fp, source, module_prefix,
		  (enum fyai_error_type)fy_get(item, "type", 0LL),
		  diag_domain(&module),
		  fy_castp(&msg, ""), fy_castp(&file, ""),
		  (int)fy_get(item, "line", 0LL), fy_castp(&func, ""));
}

void fyai_diag_drain_tap(struct fyai_diag *diag, fyai_diag_drain_fn fn,
			 void *user)
{
	if (!diag || diag == &diag_muted)
		return;
	diag->tap = fn;
	diag->tap_user = user;
}

void fyai_diag_format_item(FILE *fp, fy_generic item, bool source,
			   bool module_prefix)
{
	diag_emit_item(fp, source, module_prefix, item);
}

void fyai_diag_drain(struct fyai_diag *diag)
{
	fy_generic item, list;

	if (!diag || !diag->gb)
		return;

	/* Claim the list, so a raiser racing the drain lands in the next one
	 * rather than being reported twice or not at all. */
	list.v = fy_atomic_exchange(&diag->list, fy_seq_empty_value);

	fy_foreach(item, list) {
		if (fy_get(item, "type", 0LL) > (long long)diag->drained_max)
			diag->drained_max = (enum fyai_error_type)
				fy_get(item, "type", 0LL);
		if (diag->tap)
			diag->tap(diag->tap_user, item);
		diag_emit_item(diag->fp, diag->source, !diag->bare, item);
	}
	fflush(diag->fp);

	/*
	 * Every message just reported lives in @gb and nothing else does, so
	 * the reset reclaims them all - along with any sequence orphaned by a
	 * lost publish race. It also invalidates anything a concurrent raiser
	 * is holding, which is why this runs only where they are quiescent.
	 */
	fy_generic_builder_reset(diag->gb);
}

char *fyai_diag_string(struct fyai_diag *diag)
{
	fy_generic item, list;
	char *text = NULL;
	size_t len = 0;
	FILE *fp;

	if (!diag || !diag->gb || !fyai_diag_got_error(diag))
		return NULL;
	fp = open_memstream(&text, &len);
	if (!fp)
		return NULL;
	/* Read the diagnostics but do not remove them. */
	list.v = fy_atomic_load(&diag->list);
	fy_foreach(item, list)
		diag_emit_item(fp, false, true, item);
	if (fclose(fp)) {
		free(text);
		return NULL;
	}
	return text;
}

fy_generic fyai_diag_take_generic(struct fyai_diag *diag,
				  struct fy_generic_builder *gb)
{
	fy_generic item, module, msg, file, func, list, out;
	const char *domain;

	if (!diag || !diag->gb || !gb)
		return fy_invalid;

	/* Move the list to the receiver. */
	list.v = fy_atomic_exchange(&diag->list, fy_seq_empty_value);
	out.v = fy_seq_empty_value;
	fy_foreach(item, list) {
		msg = fy_get(item, "msg", fy_invalid);
		if (fy_is_invalid(msg))
			continue;
		file = fy_get(item, "file", fy_invalid);
		func = fy_get(item, "func", fy_invalid);
		module = fy_get(item, "module", fy_invalid);
		domain = diag_domain(&module);
		/* Copy each item before the builder is reset. */
		out = fy_append(gb, out, fy_gb_mapping(gb,
				"type", fy_get(item, "type", 0LL),
				"module", domain ? domain : "",
				"msg", fy_castp(&msg, ""),
				"file", fy_castp(&file, ""),
				"line", fy_get(item, "line", 0LL),
				"func", fy_castp(&func, "")));
		if (fy_is_invalid(out))
			break;
	}
	fy_generic_builder_reset(diag->gb);
	return out;
}

void fyai_diag_adopt(struct fyai_diag *diag, fy_generic list,
		     const char *origin, fyai_diag_filter_fn filter, void *user)
{
	fy_generic item, module, msg, file, func;
	const char *text, *open, *mark, *close;

	fy_foreach(item, list) {
		if (filter && !filter(user, item))
			continue;
		msg = fy_get(item, "msg", fy_invalid);
		if (fy_is_invalid(msg))
			continue;
		file = fy_get(item, "file", fy_invalid);
		func = fy_get(item, "func", fy_invalid);
		module = fy_get(item, "module", fy_invalid);
		text = fy_castp(&msg, "");
		/* Keep a marker from a child delegation. */
		open = mark = close = "";
		if (*text != FYAI_DIAG_MARK_OPEN && !fy_str_empty(origin)) {
			open = "[";
			mark = origin;
			close = "] ";
		}
		/* Keep the recorded severity, domain, and source. */
		fyai_diagf(diag,
			   (enum fyai_error_type)fy_get(item, "type", 0LL),
			   diag_domain(&module),
			   fy_castp(&file, ""), (int)fy_get(item, "line", 0LL),
			   fy_castp(&func, ""), "%s%s%s%s",
			   open, mark, close, text);
	}
}
