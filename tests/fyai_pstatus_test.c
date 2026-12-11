/*
 * fyai_pstatus_test.c - unit tests for OSC 7501 program status reports
 *
 * The vector is the first example of the Program Status Protocol.
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fyai_pstatus.h"
#include "fyai_test.h"

#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(pstatus, spec_vector_matches, pstatus_vector)
FYAI_TEST_ENTRY(pstatus, normalize_cleans_text, pstatus_normalize)
FYAI_TEST_ENTRY(pstatus, keys_follow_the_state, pstatus_keys)
FYAI_TEST_ENTRY(pstatus, title_and_row, pstatus_title_row)
FYAI_TEST_ENTRY(pstatus, reporter_sends_changes_only, pstatus_reporter)
FYAI_TEST_ENTRY(pstatus, child_records, pstatus_children)
FYAI_TEST_ENTRY(pstatus, generic_and_live_ids, pstatus_generic)
FYAI_TEST_ENTRY(pstatus, rate_limit, pstatus_limit)
FYAI_TEST_ENTRY(pstatus, failed_write_is_retried, pstatus_retry)
FYAI_TEST_ENTRY(pstatus, host_writes_the_reports, pstatus_emit)

static void set(struct fyai_pstatus *st, enum fyai_pstatus_state s,
		enum fyai_pstatus_kind k, int progress, const char *msg)
{
	size_t n;

	memset(st, 0, sizeof(*st));
	st->state = s;
	st->kind = k;
	st->progress = progress;
	n = strlen(msg);
	if (n >= sizeof(st->msg))
		n = sizeof(st->msg) - 1;
	memcpy(st->msg, msg, n);
}

int pstatus_vector(void)
{
	struct fyai_pstatus st;
	char out[FYAI_PSTATUS_OUT_MAX];

	set(&st, FYAI_PSTATUS_BLOCKED, FYAI_PSTATUS_PERMISSION, -1,
	    "Apply 3 to add, 1 to change, 0 to destroy?");
	FYAI_TCHECK(fyai_pstatus_build(out, sizeof(out), &st) > 0);
	FYAI_TCHECK(!strcmp(out, "\033]7501;state=blocked:app=fyai:kind=permission:"
		"msg=QXBwbHkgMyB0byBhZGQsIDEgdG8gY2hhbmdlLCAwIHRvIGRlc3Ryb3k/"
		"\033\\"));
	FYAI_TCHECK(fyai_pstatus_build(out, sizeof(out), NULL) > 0);
	FYAI_TCHECK(!strcmp(out, "\033]7501;state=clear\033\\"));
	/* Padding is part of the base64 of a one and a two byte tail. */
	set(&st, FYAI_PSTATUS_DONE, 0, -1, "ab");
	FYAI_TCHECK(fyai_pstatus_build(out, sizeof(out), &st) > 0);
	FYAI_TCHECK(strstr(out, "msg=YWI=") != NULL);
	set(&st, FYAI_PSTATUS_DONE, 0, -1, "a");
	FYAI_TCHECK(fyai_pstatus_build(out, sizeof(out), &st) > 0);
	FYAI_TCHECK(strstr(out, "msg=YQ==") != NULL);
	return 0;
}

int pstatus_normalize(void)
{
	struct fyai_pstatus st;

	set(&st, FYAI_PSTATUS_DONE, 0, -1, "  a\nb\t\x1b[31mc\x7f  ");
	fyai_pstatus_normalize(&st);
	FYAI_TCHECK(!strcmp(st.msg, "a b [31mc"));
	/* C1 controls and invalid UTF-8 never reach the terminal. */
	set(&st, FYAI_PSTATUS_DONE, 0, -1, "a\xc2\x85" "b\xff" "c\xc0\x80" "d");
	fyai_pstatus_normalize(&st);
	FYAI_TCHECK(!strcmp(st.msg, "a b c d"));
	set(&st, FYAI_PSTATUS_DONE, 0, -1, "caf\xc3\xa9 \xe2\x9c\x93");
	fyai_pstatus_normalize(&st);
	FYAI_TCHECK(!strcmp(st.msg, "caf\xc3\xa9 \xe2\x9c\x93"));
	return 0;
}

int pstatus_keys(void)
{
	struct fyai_pstatus st;
	char out[FYAI_PSTATUS_OUT_MAX];
	char big[FYAI_PSTATUS_TEXT_MAX + 64];

	/* kind is for blocked only, progress for working and blocked. */
	set(&st, FYAI_PSTATUS_WORKING, FYAI_PSTATUS_QUESTION, 40, "");
	FYAI_TCHECK(fyai_pstatus_build(out, sizeof(out), &st) > 0);
	FYAI_TCHECK(!strcmp(out, "\033]7501;state=working:app=fyai:progress=40\033\\"));
	set(&st, FYAI_PSTATUS_DONE, FYAI_PSTATUS_AUTH, 40, "");
	FYAI_TCHECK(fyai_pstatus_build(out, sizeof(out), &st) > 0);
	FYAI_TCHECK(!strcmp(out, "\033]7501;state=done:app=fyai\033\\"));
	set(&st, FYAI_PSTATUS_WORKING, 0, 400, "");
	FYAI_TCHECK(fyai_pstatus_build(out, sizeof(out), &st) > 0);
	FYAI_TCHECK(strstr(out, "progress=100") != NULL);
	/* The longest message stays under the limit of the whole sequence. */
	memset(big, 'x', sizeof(big) - 1);
	big[sizeof(big) - 1] = '\0';
	set(&st, FYAI_PSTATUS_ERROR, 0, -1, big);
	FYAI_TCHECK(fyai_pstatus_build(out, sizeof(out), &st) > 0);
	FYAI_TCHECK(strlen(out) < 4096);
	/* Names. */
	FYAI_TCHECK(fyai_pstatus_state_parse("blocked") == FYAI_PSTATUS_BLOCKED);
	FYAI_TCHECK(fyai_pstatus_state_parse("clear") == FYAI_PSTATUS_NONE);
	FYAI_TCHECK(fyai_pstatus_state_parse(NULL) == FYAI_PSTATUS_NONE);
	FYAI_TCHECK(fyai_pstatus_kind_parse("auth") == FYAI_PSTATUS_AUTH);
	FYAI_TCHECK(fyai_pstatus_kind_parse("nope") == FYAI_PSTATUS_KIND_NONE);
	FYAI_TCHECK(fyai_pstatus_mode_parse("auto") == FYAI_PSTATUS_OSC);
	FYAI_TCHECK(fyai_pstatus_mode_parse("off") == FYAI_PSTATUS_OFF);
	return 0;
}

int pstatus_title_row(void)
{
	struct fyai_pstatus st;
	char out[FYAI_PSTATUS_OUT_MAX];

	set(&st, FYAI_PSTATUS_BLOCKED, FYAI_PSTATUS_QUESTION, -1, "Which branch?");
	FYAI_TCHECK(fyai_pstatus_build_title(out, sizeof(out), &st) > 0);
	FYAI_TCHECK(!strcmp(out, "\033]2;fyai: blocked (question) - Which branch?\033\\"));
	set(&st, FYAI_PSTATUS_IDLE, 0, -1, "ignored");
	FYAI_TCHECK(fyai_pstatus_build_title(out, sizeof(out), &st) > 0);
	FYAI_TCHECK(!strcmp(out, "\033]2;fyai\033\\"));

	set(&st, FYAI_PSTATUS_WORKING, 0, 30, "run *tests*");
	FYAI_TCHECK(fyai_pstatus_row(out, sizeof(out), &st) > 0);
	FYAI_TCHECK(!strcmp(out, "working 30%: run \\*tests\\*"));
	set(&st, FYAI_PSTATUS_IDLE, 0, -1, "x");
	FYAI_TCHECK(fyai_pstatus_row(out, sizeof(out), &st) == 0);
	FYAI_TCHECK(fyai_pstatus_row(out, sizeof(out), NULL) == 0);
	return 0;
}

int pstatus_reporter(void)
{
	struct fyai_pstatus_reporter *r;
	struct fyai_pstatus st;
	char path[] = "/tmp/fyai_pstatus_XXXXXX";
	char buf[1024];
	ssize_t n;
	int fd, rfd;

	fd = mkstemp(path);
	FYAI_TCHECK(fd >= 0);
	unlink(path);
	/* The reporter does not own the descriptor: it needs a writable one. */
	r = fyai_pstatus_reporter_open(FYAI_PSTATUS_OSC, fd);
	FYAI_TCHECK(r != NULL);
	set(&st, FYAI_PSTATUS_WORKING, 0, -1, "a");
	FYAI_TCHECK(fyai_pstatus_report(r, &st) == 0);
	FYAI_TCHECK(fyai_pstatus_report(r, &st) == 0);	/* same: nothing sent */
	set(&st, FYAI_PSTATUS_DONE, 0, -1, "a");
	FYAI_TCHECK(fyai_pstatus_report(r, &st) == 0);
	fyai_pstatus_reporter_close(r);			/* sends the clear */
	rfd = fd;
	FYAI_TCHECK(lseek(rfd, 0, SEEK_SET) == 0);
	n = read(rfd, buf, sizeof(buf) - 1);
	FYAI_TCHECK(n > 0);
	buf[n] = '\0';
	FYAI_TCHECK(!strcmp(buf,
		"\033]7501;state=working:app=fyai:msg=YQ==\033\\"
		"\033]7501;state=done:app=fyai:msg=YQ==\033\\"
		"\033]7501;state=clear\033\\"));
	close(fd);
	FYAI_TCHECK(fyai_pstatus_reporter_open(FYAI_PSTATUS_OFF, -1) == NULL);
	return 0;
}

static void child(struct fyai_pstatus *st, const char *id, const char *title,
		  enum fyai_pstatus_state s, const char *msg)
{
	set(st, s, 0, -1, msg);
	snprintf(st->id, sizeof(st->id), "%s", id);
	snprintf(st->title, sizeof(st->title), "%s", title);
}

int pstatus_children(void)
{
	struct fyai_pstatus_reporter *r;
	struct fyai_pstatus st;
	char path[] = "/tmp/fyai_pstatus_XXXXXX";
	char buf[2048], out[FYAI_PSTATUS_OUT_MAX];
	ssize_t n;
	int fd;

	FYAI_TCHECK(fyai_pstatus_id_valid(""));
	FYAI_TCHECK(fyai_pstatus_id_valid("shell/build.1"));
	FYAI_TCHECK(!fyai_pstatus_id_valid("/a"));
	FYAI_TCHECK(!fyai_pstatus_id_valid("a/"));
	FYAI_TCHECK(!fyai_pstatus_id_valid("a//b"));
	FYAI_TCHECK(!fyai_pstatus_id_valid("a b"));
	FYAI_TCHECK(!fyai_pstatus_id_valid("a/b/c/d/e/f/g/h/i"));
	FYAI_TCHECK(!fyai_pstatus_id_valid("0123456789012345678901234567890123"));

	child(&st, "shell/a", "A", FYAI_PSTATUS_WORKING, "");
	FYAI_TCHECK(fyai_pstatus_build(out, sizeof(out), &st) > 0);
	FYAI_TCHECK(!strcmp(out, "\033]7501;state=working:app=fyai:id=shell/a:title=QQ==\033\\"));
	/* A clear of a child names it; a bad id is refused, never the root. */
	child(&st, "shell/a", "", FYAI_PSTATUS_NONE, "");
	FYAI_TCHECK(fyai_pstatus_build(out, sizeof(out), &st) > 0);
	FYAI_TCHECK(!strcmp(out, "\033]7501;state=clear:id=shell/a\033\\"));
	child(&st, "bad id", "", FYAI_PSTATUS_WORKING, "");
	FYAI_TCHECK(fyai_pstatus_build(out, sizeof(out), &st) < 0);

	fd = mkstemp(path);
	FYAI_TCHECK(fd >= 0);
	unlink(path);
	r = fyai_pstatus_reporter_open(FYAI_PSTATUS_OSC, fd);
	FYAI_TCHECK(r != NULL);
	child(&st, "shell/a", "A", FYAI_PSTATUS_WORKING, "");
	FYAI_TCHECK(fyai_pstatus_report(r, &st) == 0);
	FYAI_TCHECK(fyai_pstatus_report(r, &st) == 0);	/* same: nothing sent */
	child(&st, "shell/b", "B", FYAI_PSTATUS_WORKING, "");
	FYAI_TCHECK(fyai_pstatus_report(r, &st) == 0);
	child(&st, "shell/a", "A", FYAI_PSTATUS_DONE, "");
	FYAI_TCHECK(fyai_pstatus_report(r, &st) == 0);
	FYAI_TCHECK(fyai_pstatus_report_clear(r, "shell/a") == 0);
	FYAI_TCHECK(fyai_pstatus_report_clear(r, "shell/a") == 0);	/* none left */
	FYAI_TCHECK(fyai_pstatus_report_clear(r, "shell/zzz") == 0);	/* never sent */
	FYAI_TCHECK(fyai_pstatus_report_clear(r, "") < 0);
	fyai_pstatus_reporter_close(r);	/* records are left: a clear of all */
	FYAI_TCHECK(lseek(fd, 0, SEEK_SET) == 0);
	n = read(fd, buf, sizeof(buf) - 1);
	FYAI_TCHECK(n > 0);
	buf[n] = '\0';
	FYAI_TCHECK(!strcmp(buf,
		"\033]7501;state=working:app=fyai:id=shell/a:title=QQ==\033\\"
		"\033]7501;state=working:app=fyai:id=shell/b:title=Qg==\033\\"
		"\033]7501;state=done:app=fyai:id=shell/a:title=QQ==\033\\"
		"\033]7501;state=clear:id=shell/a\033\\"
		"\033]7501;state=clear\033\\"));
	close(fd);
	return 0;
}

int pstatus_generic(void)
{
	struct fy_generic_builder *gb;
	struct fyai_pstatus a, b;
	struct fyai_pstatus_reporter *r;
	char ids[4][FYAI_PSTATUS_ID_MAX + 1];
	char path[] = "/tmp/fyai_pstatus_XXXXXX";
	int fd;

	gb = fy_generic_builder_create(NULL);
	FYAI_TCHECK(gb != NULL);
	set(&a, FYAI_PSTATUS_BLOCKED, FYAI_PSTATUS_AUTH, 70, "log in");
	snprintf(a.id, sizeof(a.id), "agent/x");
	snprintf(a.title, sizeof(a.title), "X");
	fyai_pstatus_from_generic(fyai_pstatus_to_generic(gb, &a), &b);
	FYAI_TCHECK(b.state == a.state && b.kind == a.kind && b.progress == 70);
	FYAI_TCHECK(!strcmp(b.msg, "log in") && !strcmp(b.id, "agent/x") &&
		    !strcmp(b.title, "X"));
	/* No mapping reads as no state. */
	fyai_pstatus_from_generic(fy_null, &b);
	FYAI_TCHECK(b.state == FYAI_PSTATUS_NONE && b.progress == -1);
	fy_generic_builder_destroy(gb);

	fd = mkstemp(path);
	FYAI_TCHECK(fd >= 0);
	unlink(path);
	r = fyai_pstatus_reporter_open(FYAI_PSTATUS_OSC, fd);
	FYAI_TCHECK(r != NULL);
	FYAI_TCHECK(fyai_pstatus_live_ids(r, ids, 4) == 0);
	FYAI_TCHECK(fyai_pstatus_report(r, &a) == 0);
	FYAI_TCHECK(fyai_pstatus_live_ids(r, ids, 4) == 1 &&
		    !strcmp(ids[0], "agent/x"));
	FYAI_TCHECK(fyai_pstatus_report_clear(r, "agent/x") == 0);
	FYAI_TCHECK(fyai_pstatus_live_ids(r, ids, 4) == 0);
	fyai_pstatus_reporter_close(r);
	close(fd);
	return 0;
}

static long long fake_ms;

static long long fake_clock(void)
{
	return fake_ms;
}

int pstatus_limit(void)
{
	struct fyai_pstatus_reporter *r;
	struct fyai_pstatus st;
	char path[] = "/tmp/fyai_pstatus_XXXXXX";
	char buf[16384];
	const char *clear;
	ssize_t n;
	int fd, i;

	fd = mkstemp(path);
	FYAI_TCHECK(fd >= 0);
	unlink(path);
	r = fyai_pstatus_reporter_open(FYAI_PSTATUS_OSC, fd);
	FYAI_TCHECK(r != NULL);
	fake_ms = 1000;
	fyai_pstatus_reporter_set_clock(r, fake_clock);
	/* A burst goes out, then the limit holds a changed status back. */
	for (i = 0; i < FYAI_PSTATUS_BURST; i++) {
		set(&st, FYAI_PSTATUS_WORKING, 0, i, "");
		FYAI_TCHECK(fyai_pstatus_report(r, &st) == 0);
	}
	set(&st, FYAI_PSTATUS_WORKING, 0, 99, "");
	FYAI_TCHECK(fyai_pstatus_report(r, &st) == -EAGAIN);
	/* An unchanged status takes nothing from the bucket. */
	set(&st, FYAI_PSTATUS_WORKING, 0, FYAI_PSTATUS_BURST - 1, "");
	FYAI_TCHECK(fyai_pstatus_report(r, &st) == 0);
	/* Time gives one report back; the held status goes out then. */
	fake_ms += FYAI_PSTATUS_REFILL_MS;
	set(&st, FYAI_PSTATUS_WORKING, 0, 99, "");
	FYAI_TCHECK(fyai_pstatus_report(r, &st) == 0);
	FYAI_TCHECK(fyai_pstatus_report(r, &st) == 0);
	set(&st, FYAI_PSTATUS_DONE, 0, -1, "");
	FYAI_TCHECK(fyai_pstatus_report(r, &st) == -EAGAIN);
	fyai_pstatus_reporter_close(r);
	/* Closing is never held back: the record is removed. */
	FYAI_TCHECK(lseek(fd, 0, SEEK_SET) == 0);
	n = read(fd, buf, sizeof(buf) - 1);
	FYAI_TCHECK(n > 0);
	buf[n] = '\0';
	FYAI_TCHECK(strstr(buf, "progress=99") != NULL);
	FYAI_TCHECK(strstr(buf, "state=done") == NULL);
	clear = "\033]7501;state=clear\033\\";
	FYAI_TCHECK(n > (ssize_t)strlen(clear) &&
		    !strcmp(buf + n - strlen(clear), clear));
	close(fd);
	return 0;
}

/* A write that fails leaves the report to be sent again, and sends it once. */
int pstatus_retry(void)
{
	struct fyai_pstatus_reporter *r;
	struct fyai_pstatus st;
	char path[] = "/tmp/fyai_pstatus_XXXXXX";
	char buf[1024];
	ssize_t n;
	int fd, ro;

	fd = mkstemp(path);
	FYAI_TCHECK(fd >= 0);
	ro = open(path, O_RDONLY);
	FYAI_TCHECK(ro >= 0);
	unlink(path);
	/* A descriptor that cannot be written to: the report is dropped. */
	r = fyai_pstatus_reporter_open(FYAI_PSTATUS_OSC, ro);
	FYAI_TCHECK(r != NULL);
	set(&st, FYAI_PSTATUS_WORKING, 0, -1, "a");
	FYAI_TCHECK(fyai_pstatus_report(r, &st) < 0);
	fyai_pstatus_reporter_close(r);
	close(ro);
	/* On a good descriptor a repeat after a drop is sent, then not again. */
	r = fyai_pstatus_reporter_open(FYAI_PSTATUS_OSC, fd);
	FYAI_TCHECK(r != NULL);
	FYAI_TCHECK(fyai_pstatus_report(r, &st) == 0);
	FYAI_TCHECK(fyai_pstatus_report(r, &st) == 0);
	fyai_pstatus_reporter_close(r);
	FYAI_TCHECK(lseek(fd, 0, SEEK_SET) == 0);
	n = read(fd, buf, sizeof(buf) - 1);
	FYAI_TCHECK(n > 0);
	buf[n] = '\0';
	FYAI_TCHECK(!strcmp(buf, "\033]7501;state=working:app=fyai:msg=YQ==\033\\"
				"\033]7501;state=clear\033\\"));
	close(fd);
	return 0;
}

static char emitted[512];
static size_t emitted_len;
static int emit_rc;

static int emit_cb(void *ctx, const char *buf, size_t len)
{
	(void)ctx;
	if (emit_rc)
		return emit_rc;
	memcpy(emitted + emitted_len, buf, len);
	emitted_len += len;
	emitted[emitted_len] = '\0';
	return 0;
}

/* The host writes: the reporter has no descriptor, and a failure is retried. */
int pstatus_emit(void)
{
	struct fyai_pstatus_reporter *r;
	struct fyai_pstatus st;

	FYAI_TCHECK(fyai_pstatus_reporter_open_emit(FYAI_PSTATUS_OSC, NULL, NULL) == NULL);
	r = fyai_pstatus_reporter_open_emit(FYAI_PSTATUS_OSC, emit_cb, NULL);
	FYAI_TCHECK(r != NULL);
	set(&st, FYAI_PSTATUS_WORKING, 0, -1, "a");
	emit_rc = -1;
	FYAI_TCHECK(fyai_pstatus_report(r, &st) < 0);
	FYAI_TCHECK(emitted_len == 0);
	emit_rc = 0;
	FYAI_TCHECK(fyai_pstatus_report(r, &st) == 0);
	FYAI_TCHECK(fyai_pstatus_report(r, &st) == 0);
	fyai_pstatus_reporter_close(r);
	FYAI_TCHECK(!strcmp(emitted, "\033]7501;state=working:app=fyai:msg=YQ==\033\\"
				     "\033]7501;state=clear\033\\"));
	return 0;
}
