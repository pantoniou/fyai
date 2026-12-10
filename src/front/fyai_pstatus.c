/*
 * fyai_pstatus.c - program status reports (OSC 7501)
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <time.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <libfypalette.h>

#include "fyai_auth_util.h"
#include "utils.h"
#include "fyai.h"
#include "fyai_markdown.h"
#include "fyai_pstatus.h"

/*
 * XTWINOPS: save the window title on the stack of the terminal before the
 * first title report, and take it back when the reporter closes.
 */
#define FYAI_PSTATUS_TITLE_PUSH	"\033[22;2t"
#define FYAI_PSTATUS_TITLE_POP	"\033[23;2t"

static const char *const state_names[] = {
	[FYAI_PSTATUS_IDLE] = "idle",
	[FYAI_PSTATUS_WORKING] = "working",
	[FYAI_PSTATUS_DONE] = "done",
	[FYAI_PSTATUS_BLOCKED] = "blocked",
	[FYAI_PSTATUS_ERROR] = "error",
};

static const char *const kind_names[] = {
	[FYAI_PSTATUS_PERMISSION] = "permission",
	[FYAI_PSTATUS_QUESTION] = "question",
	[FYAI_PSTATUS_AUTH] = "auth",
};

const char *fyai_pstatus_state_name(enum fyai_pstatus_state s)
{
	return s > FYAI_PSTATUS_NONE && s <= FYAI_PSTATUS_ERROR ?
	       state_names[s] : NULL;
}

const char *fyai_pstatus_kind_name(enum fyai_pstatus_kind k)
{
	return k > FYAI_PSTATUS_KIND_NONE && k <= FYAI_PSTATUS_AUTH ?
	       kind_names[k] : NULL;
}

enum fyai_pstatus_state fyai_pstatus_state_parse(const char *s)
{
	int i;

	for (i = FYAI_PSTATUS_IDLE; s && i <= FYAI_PSTATUS_ERROR; i++)
		if (!strcmp(s, state_names[i]))
			return (enum fyai_pstatus_state)i;
	return FYAI_PSTATUS_NONE;
}

enum fyai_pstatus_kind fyai_pstatus_kind_parse(const char *s)
{
	int i;

	for (i = FYAI_PSTATUS_PERMISSION; s && i <= FYAI_PSTATUS_AUTH; i++)
		if (!strcmp(s, kind_names[i]))
			return (enum fyai_pstatus_kind)i;
	return FYAI_PSTATUS_KIND_NONE;
}

/* Make @s of @size bytes one clean line: no controls, no bad UTF-8, trimmed. */
static void clean_text(char *s, size_t size)
{
	char tmp[FYAI_PSTATUS_TEXT_MAX + 1 > FYAI_PSTATUS_ID_MAX + 1 ?
		 FYAI_PSTATUS_TEXT_MAX + 1 : FYAI_PSTATUS_ID_MAX + 1];
	const unsigned char *u = (const unsigned char *)s;
	size_t i = 0, o = 0, n, len = strnlen(s, size - 1);
	bool space = true;

	/* Collapse every run of controls and blanks into one space. */
	while (i < len) {
		n = fyai_utf8_text_len(u + i, len - i);
		if (!n || (n == 1 && fyai_char_is_blank(u[i]))) {
			if (!space && o + 1 < size)
				tmp[o++] = ' ';
			space = true;
			i += n ? n : 1;
			continue;
		}
		if (o + n >= size)
			break;
		memcpy(tmp + o, u + i, n);
		o += n;
		i += n;
		space = false;
	}
	while (o && tmp[o - 1] == ' ')
		o--;
	memcpy(s, tmp, o);
	s[o] = '\0';
}

/* Whether @c may stand in a segment of a record id. */
static bool id_char_ok(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
	       (c >= '0' && c <= '9') || c == '_' || c == '.' ||
	       c == '+' || c == '-';
}

bool fyai_pstatus_id_valid(const char *id)
{
	size_t seg = 0, depth = 1, len = 0;

	if (!id || !*id)
		return true;
	for (; *id; id++, len++) {
		if (*id == '/') {
			if (!seg || ++depth > 8)
				return false;
			seg = 0;
			continue;
		}
		if (!id_char_ok(*id) || ++seg > 32)
			return false;
	}
	return seg && len <= FYAI_PSTATUS_ID_MAX;
}

fy_generic fyai_pstatus_to_generic(struct fy_generic_builder *gb,
				   const struct fyai_pstatus *st)
{
	const char *state = fyai_pstatus_state_name(st->state);
	const char *kind = fyai_pstatus_kind_name(st->kind);

	if (!state)
		state = "";
	if (!kind)
		kind = "";
	return fy_mapping(gb, "id", st->id, "title", st->title,
			  "state", state, "kind", kind,
			  "progress", (long long)st->progress, "msg", st->msg);
}

/* Copy the text member @key of @v into @out of @size bytes. */
static void generic_text(fy_generic v, const char *key, char *out, size_t size)
{
	const char *t = fy_get(v, key, "");

	snprintf(out, size, "%s", t);
}

void fyai_pstatus_from_generic(fy_generic v, struct fyai_pstatus *st)
{
	char word[16];

	memset(st, 0, sizeof(*st));
	st->progress = -1;
	if (!fy_is_mapping(v))
		return;
	generic_text(v, "state", word, sizeof(word));
	st->state = fyai_pstatus_state_parse(word);
	generic_text(v, "kind", word, sizeof(word));
	st->kind = fyai_pstatus_kind_parse(word);
	st->progress = (int)fy_get(v, "progress", -1LL);
	generic_text(v, "msg", st->msg, sizeof(st->msg));
	generic_text(v, "id", st->id, sizeof(st->id));
	generic_text(v, "title", st->title, sizeof(st->title));
}

bool fyai_pstatus_from_args(fy_generic args, struct fyai_pstatus *st)
{
	const char *state = fy_get(args, "state", "");
	const char *kind = fy_get(args, "kind", "");
	const char *msg = fy_get(args, "message", "");
	long long progress = fy_get(args, "progress", -1LL);

	memset(st, 0, sizeof(*st));
	st->progress = -1;
	if (strcmp(state, "clear") && !fyai_pstatus_state_parse(state))
		return false;
	st->state = fyai_pstatus_state_parse(state);
	st->kind = fyai_pstatus_kind_parse(kind);
	st->progress = progress >= 0 && progress <= 100 ? (int)progress : -1;
	snprintf(st->msg, sizeof(st->msg), "%s", msg);
	fyai_pstatus_normalize(st);
	return true;
}

void fyai_pstatus_msg_cut(struct fyai_pstatus *st, size_t max)
{
	size_t i = 0, len = strnlen(st->msg, sizeof(st->msg) - 1);
	ssize_t n;

	if (len <= max)
		return;
	while (i < len) {
		n = fyai_utf8_scan((const unsigned char *)st->msg + i, len - i);
		if (n <= 0 || i + (size_t)n > max)
			break;
		i += (size_t)n;
	}
	st->msg[i] = '\0';
}

/* Whether a record in @state may carry a progress. */
static bool state_has_progress(enum fyai_pstatus_state state)
{
	return state == FYAI_PSTATUS_WORKING || state == FYAI_PSTATUS_BLOCKED;
}

void fyai_pstatus_normalize(struct fyai_pstatus *st)
{
	clean_text(st->msg, sizeof(st->msg));
	clean_text(st->title, sizeof(st->title));
	if (st->state != FYAI_PSTATUS_BLOCKED)
		st->kind = FYAI_PSTATUS_KIND_NONE;
	if (!state_has_progress(st->state) || st->progress < -1)
		st->progress = -1;
	if (st->progress > 100)
		st->progress = 100;
}

/*
 * Close the memory stream @f that wrote @buf of @len bytes, and copy the text
 * to @out of @cap bytes. Return its length, or -1 when it does not fit.
 */
static int memstream_out(FILE *f, char **buf, size_t *len, char *out,
			 size_t cap)
{
	int w = -1;

	if (fclose(f) == 0 && *buf && *len < cap) {
		memcpy(out, *buf, *len + 1);
		w = (int)*len;
	}
	free(*buf);
	return w;
}

int fyai_pstatus_build(char *out, size_t cap, const struct fyai_pstatus *st)
{
	struct fyai_pstatus n;
	const char *state;
	char *buf = NULL, *enc = NULL;
	size_t len = 0;
	FILE *f;

	/* An id that is not valid would fall back to the root record. */
	if (st && !fyai_pstatus_id_valid(st->id))
		return -1;
	f = open_memstream(&buf, &len);
	if (!f)
		return -1;
	if (!st || st->state == FYAI_PSTATUS_NONE) {
		fputs("\033]7501;state=clear", f);
		if (st && st->id[0])
			fprintf(f, ":id=%s", st->id);
	} else {
		n = *st;
		fyai_pstatus_normalize(&n);
		state = fyai_pstatus_state_name(n.state);
		if (!state)
			goto err_close;
		fprintf(f, "\033]7501;state=%s:app=%s", state, FYAI_PSTATUS_APP);
		if (n.id[0])
			fprintf(f, ":id=%s", n.id);
		if (n.title[0]) {
			enc = fyai_base64_encode((const unsigned char *)n.title,
						 strlen(n.title));
			if (!enc)
				goto err_close;
			fprintf(f, ":title=%s", enc);
			free(enc);
			enc = NULL;
		}
		if (n.kind)
			fprintf(f, ":kind=%s", fyai_pstatus_kind_name(n.kind));
		if (n.progress >= 0)
			fprintf(f, ":progress=%d", n.progress);
		if (n.msg[0]) {
			enc = fyai_base64_encode((const unsigned char *)n.msg,
						 strlen(n.msg));
			if (!enc)
				goto err_close;
			fprintf(f, ":msg=%s", enc);
			free(enc);
			enc = NULL;
		}
	}
	fputs("\033\\", f);
	return memstream_out(f, &buf, &len, out, cap);

err_close:
	free(enc);
	fclose(f);
	free(buf);
	return -1;
}

int fyai_pstatus_build_title(char *out, size_t cap, const struct fyai_pstatus *st)
{
	struct fyai_pstatus n;
	char *buf = NULL;
	size_t len = 0;
	FILE *f;

	f = open_memstream(&buf, &len);
	if (!f)
		return -1;
	if (!st || st->state <= FYAI_PSTATUS_IDLE) {
		fprintf(f, "\033]2;%s", FYAI_PSTATUS_APP);
	} else {
		n = *st;
		fyai_pstatus_normalize(&n);
		fprintf(f, "\033]2;%s: %s", FYAI_PSTATUS_APP,
			fyai_pstatus_state_name(n.state));
		if (n.kind && n.state == FYAI_PSTATUS_BLOCKED)
			fprintf(f, " (%s)", fyai_pstatus_kind_name(n.kind));
		if (n.msg[0])
			fprintf(f, " - %s", n.msg);
	}
	fputs("\033\\", f);
	return memstream_out(f, &buf, &len, out, cap);
}

/* Whether @st says something the user cannot see already. */
static bool state_shows_row(const struct fyai_pstatus *st)
{
	return st && st->state != FYAI_PSTATUS_NONE &&
	       st->state != FYAI_PSTATUS_IDLE;
}

size_t fyai_pstatus_row(char *out, size_t cap, const struct fyai_pstatus *st)
{
	struct fyai_pstatus n;
	const char *p;
	char *buf = NULL;
	size_t len = 0;
	FILE *f;
	int w;

	if (!cap)
		return 0;
	out[0] = '\0';
	/* A status that says nothing the user cannot see is not worth a row. */
	if (!state_shows_row(st))
		return 0;
	n = *st;
	fyai_pstatus_normalize(&n);
	f = open_memstream(&buf, &len);
	if (!f)
		return 0;
	fputs(fyai_pstatus_state_name(n.state), f);
	if (n.kind)
		fprintf(f, " (%s)", fyai_pstatus_kind_name(n.kind));
	if (n.progress >= 0)
		fprintf(f, " %d%%", n.progress);
	/* The message goes in whole characters of the room that is left. */
	if (n.msg[0] && (size_t)ftell(f) + 5 < cap) {
		fputs(": ", f);
		for (p = n.msg; *p && (size_t)ftell(f) + 3 < cap; p++) {
			/* The message is the model's: no markup of it reaches
			 * the page. */
			if (strchr("\\`*_[]<>&#|~", *p))
				fputc('\\', f);
			fputc(*p, f);
		}
	}
	w = memstream_out(f, &buf, &len, out, cap);
	return w < 0 ? 0 : (size_t)w;
}

enum fyai_pstatus_mode fyai_pstatus_mode_parse(const char *s)
{
	if (!s || !strcmp(s, "auto") || !strcmp(s, "osc"))
		return FYAI_PSTATUS_OSC;
	if (!strcmp(s, "title"))
		return FYAI_PSTATUS_TITLE;
	if (!strcmp(s, "both"))
		return FYAI_PSTATUS_BOTH;
	return FYAI_PSTATUS_OFF;
}

enum fyai_pstatus_mode fyai_pstatus_mode_resolve(struct fyai_cfg *cfg)
{
	const struct fypal_term *term;
	enum fyai_pstatus_mode mode;

	mode = fyai_pstatus_mode_parse(cfg->program_status);
	if (mode != FYAI_PSTATUS_OSC || !cfg->program_status ||
	    strcmp(cfg->program_status, "auto"))
		return mode;
	term = fyai_terminal_probe(cfg);
	if ((term->flags & FYPAL_TERM_ANSWERED) &&
	    !(term->flags & FYPAL_TERM_PROGRAM_STATUS))
		return FYAI_PSTATUS_TITLE;
	return mode;
}

static bool mode_has_osc(enum fyai_pstatus_mode mode)
{
	return mode == FYAI_PSTATUS_OSC || mode == FYAI_PSTATUS_BOTH;
}

static bool mode_has_title(enum fyai_pstatus_mode mode)
{
	return mode == FYAI_PSTATUS_TITLE || mode == FYAI_PSTATUS_BOTH;
}

struct fyai_pstatus_reporter {
	enum fyai_pstatus_mode mode;
	int fd;
	bool own_fd;
	bool pushed;		/* the window title was saved */
	/* The limit: a bucket that holds FYAI_PSTATUS_BURST reports. */
	long long (*now_ms)(void);
	long long refilled;
	int tokens;
	/* The last status the title sent; a channel sends only a change. */
	bool title_sent;
	struct fyai_pstatus last_title;
	/* The last report of each record at the terminal, by id; the root has "". */
	struct {
		bool used;
		struct fyai_pstatus last;
	} rec[FYAI_PSTATUS_RECORDS];
};

struct fyai_pstatus_reporter *fyai_pstatus_reporter_open(enum fyai_pstatus_mode mode,
							 int fd)
{
	struct fyai_pstatus_reporter *r;

	if (mode == FYAI_PSTATUS_OFF)
		return NULL;
	r = calloc(1, sizeof(*r));
	if (!r)
		return NULL;
	r->mode = mode;
	r->fd = fd;
	r->tokens = FYAI_PSTATUS_BURST;
	return r;
}

static long long clock_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void fyai_pstatus_reporter_set_clock(struct fyai_pstatus_reporter *r,
				     long long (*now_ms)(void))
{
	if (r)
		r->now_ms = now_ms;
}

/* Take one report out of the bucket, after giving back what time earned. */
static bool bucket_take(struct fyai_pstatus_reporter *r)
{
	long long now = (r->now_ms ? r->now_ms : clock_ms)();
	long long earned;

	if (!r->refilled)
		r->refilled = now;
	earned = (now - r->refilled) / FYAI_PSTATUS_REFILL_MS;
	if (earned > 0) {
		r->tokens += earned > FYAI_PSTATUS_BURST ? FYAI_PSTATUS_BURST :
							   (int)earned;
		if (r->tokens > FYAI_PSTATUS_BURST)
			r->tokens = FYAI_PSTATUS_BURST;
		r->refilled += earned * FYAI_PSTATUS_REFILL_MS;
	}
	if (r->tokens <= 0)
		return false;
	r->tokens--;
	return true;
}

static int rep_fd(struct fyai_pstatus_reporter *r)
{
	if (r->fd < 0) {
		r->fd = open("/dev/tty",
			     O_WRONLY | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
		r->own_fd = r->fd >= 0;
	}
	return r->fd;
}

/* Write the whole sequence or none of it; a cut-off sequence would show. */
static int send_all(int fd, const char *buf, size_t len)
{
	struct pollfd pfd = { .fd = fd, .events = POLLOUT };
	ssize_t n;

	if (poll(&pfd, 1, 0) != 1 || !(pfd.revents & POLLOUT))
		return -1;
	n = write(fd, buf, len);
	if (n == (ssize_t)len)
		return 0;
	/* A partial write of a short sequence: finish it, or the title breaks. */
	if (n > 0) {
		size_t off = (size_t)n;

		while (off < len) {
			poll(&pfd, 1, 50);
			n = write(fd, buf + off, len - off);
			if (n > 0)
				off += (size_t)n;
			else if (n < 0 && errno != EAGAIN && errno != EINTR)
				return -1;
			else if (n == 0)
				return -1;
		}
		return 0;
	}
	return -1;
}

static bool has_records(const struct fyai_pstatus_reporter *r)
{
	int i;

	for (i = 0; i < FYAI_PSTATUS_RECORDS; i++)
		if (r->rec[i].used)
			return true;
	return false;
}

bool fyai_pstatus_same(const struct fyai_pstatus *a, const struct fyai_pstatus *b)
{
	return a->state == b->state && a->kind == b->kind &&
	       a->progress == b->progress && !strcmp(a->msg, b->msg) &&
	       !strcmp(a->id, b->id) && !strcmp(a->title, b->title);
}

/* The slot of record @id; a free one when @make, NULL when none is left. */
static int rec_find(struct fyai_pstatus_reporter *r, const char *id, bool make)
{
	int i, freei = -1;

	for (i = 0; i < FYAI_PSTATUS_RECORDS; i++) {
		if (r->rec[i].used && !strcmp(r->rec[i].last.id, id))
			return i;
		if (!r->rec[i].used && freei < 0)
			freei = i;
	}
	return make ? freei : -1;
}

/* Whether @id is @parent or beneath it; the empty parent holds every id. */
static bool id_is_under(const char *id, const char *parent)
{
	size_t n = strlen(parent);

	if (!n)
		return true;
	return !strncmp(id, parent, n) && (!id[n] || id[n] == '/');
}

/* Whether slot @slot holds exactly what @n says: nothing to send. */
static bool rec_is_current(const struct fyai_pstatus_reporter *r, int slot,
			   const struct fyai_pstatus *n)
{
	return r->rec[slot].used && fyai_pstatus_same(&r->rec[slot].last, n);
}

/* Whether the root status @n is new to the window title. */
static bool title_due(const struct fyai_pstatus_reporter *r,
		      const struct fyai_pstatus *n)
{
	if (!mode_has_title(r->mode) || n->id[0])
		return false;
	return !(r->title_sent && fyai_pstatus_same(&r->last_title, n));
}

/* Whether the terminal holds anything of this reporter to take back. */
static bool has_anything_live(const struct fyai_pstatus_reporter *r)
{
	return r->title_sent || r->pushed || has_records(r);
}

/* Forget the record @id and, with it, the records beneath it. */
static void rec_drop(struct fyai_pstatus_reporter *r, const char *id)
{
	int i;

	for (i = 0; i < FYAI_PSTATUS_RECORDS; i++)
		if (r->rec[i].used && id_is_under(r->rec[i].last.id, id))
			r->rec[i].used = false;
}

int fyai_pstatus_report(struct fyai_pstatus_reporter *r,
			const struct fyai_pstatus *st)
{
	struct fyai_pstatus n = { .progress = -1 };
	char buf[FYAI_PSTATUS_OUT_MAX + 64];
	int fd, len, slot = -1;
	bool taken = false;

	if (!r)
		return -1;
	if (st)
		n = *st;
	fyai_pstatus_normalize(&n);
	if (!fyai_pstatus_id_valid(n.id))
		return -1;
	fd = rep_fd(r);
	if (fd < 0)
		return -1;
	if (mode_has_osc(r->mode)) {
		slot = rec_find(r, n.id, true);
		if (slot < 0)
			return -1;
		if (!rec_is_current(r, slot, &n)) {
			if (!(taken = bucket_take(r)))
				return -EAGAIN;
			len = fyai_pstatus_build(buf, sizeof(buf), &n);
			if (len < 0 || send_all(fd, buf, (size_t)len))
				return -1;
			/* A clear removes the records beneath it as well. */
			if (n.state == FYAI_PSTATUS_NONE) {
				rec_drop(r, n.id);
			} else {
				r->rec[slot].last = n;
				r->rec[slot].used = true;
			}
		}
	}
	/* The title is the root's: a child record has no window title. */
	if (title_due(r, &n)) {
		if (!taken && !bucket_take(r))
			return -EAGAIN;
		if (!r->pushed) {
			if (send_all(fd, FYAI_PSTATUS_TITLE_PUSH,
				    sizeof(FYAI_PSTATUS_TITLE_PUSH) - 1))
				return -1;
			r->pushed = true;
		}
		len = fyai_pstatus_build_title(buf, sizeof(buf), &n);
		if (len < 0 || send_all(fd, buf, (size_t)len))
			return -1;
		r->last_title = n;
		r->title_sent = true;
	}
	return 0;
}

int fyai_pstatus_report_clear(struct fyai_pstatus_reporter *r, const char *id)
{
	struct fyai_pstatus st = { .state = FYAI_PSTATUS_NONE, .progress = -1 };

	if (!r || !id || !*id || !fyai_pstatus_id_valid(id))
		return -1;
	/* Nothing was sent for it: there is nothing to remove. */
	if (!mode_has_osc(r->mode) || rec_find(r, id, false) < 0)
		return 0;
	snprintf(st.id, sizeof(st.id), "%s", id);
	return fyai_pstatus_report(r, &st);
}

size_t fyai_pstatus_live_ids(const struct fyai_pstatus_reporter *r,
			     char (*ids)[FYAI_PSTATUS_ID_MAX + 1], size_t max)
{
	size_t n = 0;
	int i;

	for (i = 0; r && i < FYAI_PSTATUS_RECORDS && n < max; i++)
		if (r->rec[i].used && r->rec[i].last.id[0])
			memcpy(ids[n++], r->rec[i].last.id, FYAI_PSTATUS_ID_MAX + 1);
	return n;
}

void fyai_pstatus_reporter_close(struct fyai_pstatus_reporter *r)
{
	char buf[64];
	int len;

	if (!r)
		return;
	if (r->fd >= 0 && has_anything_live(r)) {
		if (mode_has_osc(r->mode)) {
			len = fyai_pstatus_build(buf, sizeof(buf), NULL);
			if (len > 0)
				(void)send_all(r->fd, buf, (size_t)len);
		}
		if (r->pushed)
			(void)send_all(r->fd, FYAI_PSTATUS_TITLE_POP,
					 sizeof(FYAI_PSTATUS_TITLE_POP) - 1);
	}
	if (r->own_fd && r->fd >= 0)
		close(r->fd);
	free(r);
}
