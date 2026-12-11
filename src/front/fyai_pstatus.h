/* SPDX-License-Identifier: MIT */
/*
 * Program status (OSC 7501, the Program Status Protocol). The program tells
 * its terminal what it is doing: idle, working, done, blocked or error. The
 * same status is shown under the prompt and, for a terminal that does not
 * know the protocol, written to the window title.
 *
 * The builders are pure functions of their arguments. The reporter writes to
 * the controlling terminal, never to the sink, and drops a write that would
 * block.
 */
#ifndef FYAI_PSTATUS_H
#define FYAI_PSTATUS_H

#include <stdbool.h>
#include <stddef.h>

#include <libfyaml/libfyaml-generic.h>

#define FYAI_PSTATUS_APP	"fyai"
/* Decoded msg limit of the protocol; the encoded form is under 2732 bytes. */
#define FYAI_PSTATUS_MSG_MAX	2048
/* Longest msg the model may set; one line, shown under the prompt. */
#define FYAI_PSTATUS_TEXT_MAX	200
#define FYAI_PSTATUS_OUT_MAX	4096
/* The id of a child record: segments of [A-Za-z0-9_.+-], 8 deep, 128 bytes. */
#define FYAI_PSTATUS_ID_MAX	128
#define FYAI_PSTATUS_TITLE_MAX	128
/* Child records one reporter keeps; the protocol guarantees 64 per terminal. */
#define FYAI_PSTATUS_RECORDS	32

enum fyai_pstatus_state {
	FYAI_PSTATUS_NONE = 0,
	FYAI_PSTATUS_IDLE,
	FYAI_PSTATUS_WORKING,
	FYAI_PSTATUS_DONE,
	FYAI_PSTATUS_BLOCKED,
	FYAI_PSTATUS_ERROR,
};

enum fyai_pstatus_kind {
	FYAI_PSTATUS_KIND_NONE = 0,
	FYAI_PSTATUS_PERMISSION,
	FYAI_PSTATUS_QUESTION,
	FYAI_PSTATUS_AUTH,
};

struct fyai_pstatus {
	enum fyai_pstatus_state state;
	enum fyai_pstatus_kind kind;	/* blocked only */
	int progress;			/* 0..100, -1 when indeterminate */
	char msg[FYAI_PSTATUS_TEXT_MAX + 1];	/* UTF-8, one line, may be empty */
	/* A child record, such as "shell/build"; empty for the root record. */
	char id[FYAI_PSTATUS_ID_MAX + 1];
	char title[FYAI_PSTATUS_TITLE_MAX + 1];	/* its label, may be empty */
};

/*
 * A status as a mapping {id, title, state, kind, progress, msg}, for the
 * session store, and back. A value that is not a mapping, or that names no
 * state, reads as the NONE state.
 */
fy_generic fyai_pstatus_to_generic(struct fy_generic_builder *gb,
				   const struct fyai_pstatus *st);
void fyai_pstatus_from_generic(fy_generic v, struct fyai_pstatus *st);

/*
 * Read the arguments of a program_status call into @st. False when the state
 * is not one of the tool; "clear" gives the state NONE.
 */
bool fyai_pstatus_from_args(fy_generic args, struct fyai_pstatus *st);

/* Whether @a and @b say the same: state, kind, progress, texts and id. */
bool fyai_pstatus_same(const struct fyai_pstatus *a, const struct fyai_pstatus *b);

/* Cut the msg of @st to at most @max bytes, at a character boundary. */
void fyai_pstatus_msg_cut(struct fyai_pstatus *st, size_t max);

/* Whether @id is a record id of the protocol; the empty id is the root. */
bool fyai_pstatus_id_valid(const char *id);

/* The wire word of a state or kind, and the reverse. NULL / NONE if unknown. */
const char *fyai_pstatus_state_name(enum fyai_pstatus_state s);
const char *fyai_pstatus_kind_name(enum fyai_pstatus_kind k);
enum fyai_pstatus_state fyai_pstatus_state_parse(const char *s);
enum fyai_pstatus_kind fyai_pstatus_kind_parse(const char *s);

/*
 * Make @st safe to report: cut msg to FYAI_PSTATUS_TEXT_MAX bytes at a UTF-8
 * boundary, replace control characters (and invalid UTF-8 bytes) by a space,
 * trim it, drop kind unless blocked, and progress unless working or blocked.
 */
void fyai_pstatus_normalize(struct fyai_pstatus *st);

/*
 * Build the OSC 7501 report for @st into @out of @cap bytes, with a NUL
 * after it. A NONE state builds a "clear". Returns the length, or -1.
 */
int fyai_pstatus_build(char *out, size_t cap, const struct fyai_pstatus *st);

/*
 * Build the window title fallback (OSC 2) for @st, such as
 * "fyai: working - msg". A NONE or idle state builds the plain title "fyai".
 * Returns the length, or -1.
 */
int fyai_pstatus_build_title(char *out, size_t cap, const struct fyai_pstatus *st);

/*
 * Build the single row shown under the prompt, as Markdown that holds no
 * markup of the message. Returns the length, 0 for nothing to show.
 */
size_t fyai_pstatus_row(char *out, size_t cap, const struct fyai_pstatus *st);

/* How a status leaves the process. */
enum fyai_pstatus_mode {
	FYAI_PSTATUS_OFF = 0,
	FYAI_PSTATUS_OSC,	/* OSC 7501 */
	FYAI_PSTATUS_TITLE,	/* the window title only */
	FYAI_PSTATUS_BOTH,
};

/* Parse the display/program_status values: auto, osc, title, both, off. */
enum fyai_pstatus_mode fyai_pstatus_mode_parse(const char *s);

struct fyai_cfg;

/*
 * The mode that display/program_status of @cfg means for this terminal. With
 * auto, a terminal that answered the startup probe without the protocol gets
 * the window title instead.
 */
enum fyai_pstatus_mode fyai_pstatus_mode_resolve(struct fyai_cfg *cfg);

struct fyai_pstatus_reporter;

/* A reporter for @mode on @fd; the caller owns @fd. */
struct fyai_pstatus_reporter *fyai_pstatus_reporter_open(enum fyai_pstatus_mode mode,
							 int fd);

/*
 * Write @len bytes to the terminal, whole, and return 0, or -1 when the
 * terminal cannot be written. The host owns the terminal, and a write that it
 * is slow to take is the business of the host, not of the reporter.
 */
typedef int (*fyai_pstatus_emit_fn)(void *ctx, const char *buf, size_t len);

/* A reporter for @mode that writes through @emit. */
struct fyai_pstatus_reporter *
fyai_pstatus_reporter_open_emit(enum fyai_pstatus_mode mode,
				fyai_pstatus_emit_fn emit, void *emit_ctx);
/*
 * The most reports sent in a burst, and the time that gives one back. A
 * program can change its status as fast as it writes: what a terminal does
 * outside itself for a record (a notification, a sound) must not follow it.
 */
#define FYAI_PSTATUS_BURST	16
#define FYAI_PSTATUS_REFILL_MS	100

/* The clock of the limit, in milliseconds; the tests set it. NULL: monotonic. */
void fyai_pstatus_reporter_set_clock(struct fyai_pstatus_reporter *r,
				     long long (*now_ms)(void));

/*
 * Report @st unless it equals the last report. Never blocks; a dropped write
 * is sent again by the next call. Returns 0, -EAGAIN when the limit held the
 * report back (call again later; nothing is lost), or -1 when it was dropped.
 */
int fyai_pstatus_report(struct fyai_pstatus_reporter *r,
			const struct fyai_pstatus *st);
/*
 * Remove the child record @id and forget its last report. The root record is
 * removed by fyai_pstatus_reporter_close(). Returns as fyai_pstatus_report().
 */
int fyai_pstatus_report_clear(struct fyai_pstatus_reporter *r, const char *id);
/*
 * Copy the ids of the child records that the terminal holds for this reporter
 * into @ids, at most @max. Returns how many.
 */
size_t fyai_pstatus_live_ids(const struct fyai_pstatus_reporter *r,
			     char (*ids)[FYAI_PSTATUS_ID_MAX + 1], size_t max);
/* Remove the records and restore the title. Sends nothing in mode off. */
void fyai_pstatus_reporter_close(struct fyai_pstatus_reporter *r);

#endif
