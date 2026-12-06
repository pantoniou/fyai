/*
 * fyai_resume_report.c - program resume reports (OSC 7577)
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <openssl/evp.h>
#include <openssl/crypto.h>

#include "fyai_auth_util.h"
#include "fyai_resume_report.h"

#define TOKEN_MIN	22
#define TOKEN_MAX	64
#define KEY_MAX		(FYAI_RESUME_MAX_BYTES * 2)

/*
 * The reporter that owns the token of this process, and the process that took
 * it. The environment is process-wide, so the handoff to an exec is as well.
 */
static struct fyai_resume_report *active;
static pid_t active_pid;

struct fyai_resume_report {
	char token[TOKEN_MAX + 1];
	int fd;			/* -1 until /dev/tty is opened */
	bool own_fd;
	enum fyai_resume_state state;
	time_t (*now)(void);
	char key[KEY_MAX];	/* the command of the live record */
};

/* Standard base64 with padding. Returns the length written, or -1. */
static int b64_encode(char *out, size_t cap, const char *in, size_t len)
{
	char *enc = fyai_base64_encode((const unsigned char *)in, len);
	size_t n;

	if (!enc)
		return -1;
	n = strlen(enc);
	if (n + 1 > cap) {
		free(enc);
		return -1;
	}
	memcpy(out, enc, n + 1);
	free(enc);
	return (int)n;
}

/*
 * True when @s is valid UTF-8 with no control character: not U+0000 to U+001F,
 * U+007F, or U+0080 to U+009F. The protocol keeps a command simple to store
 * and to pass on as lines of text.
 */
static bool text_ok(const char *s)
{
	const uint8_t *p = (const uint8_t *)s;
	uint32_t cp;
	int i, n;

	while (*p) {
		if (*p < 0x80) {
			cp = *p;
			n = 1;
		} else if (*p >= 0xC2 && *p <= 0xDF) {
			cp = *p & 0x1F;
			n = 2;
		} else if (*p >= 0xE0 && *p <= 0xEF) {
			cp = *p & 0x0F;
			n = 3;
		} else if (*p >= 0xF0 && *p <= 0xF4) {
			cp = *p & 0x07;
			n = 4;
		} else {
			return false;
		}
		for (i = 1; i < n; i++) {
			if ((p[i] & 0xC0) != 0x80)
				return false;
			cp = cp << 6 | (p[i] & 0x3F);
		}
		if ((n == 3 && cp < 0x800) || (n == 4 && cp < 0x10000) ||
		    cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
			return false;
		if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp <= 0x9F))
			return false;
		p += n;
	}
	return true;
}

/* A bare command name has no separator and cannot start with a dash. */
static bool program_ok(const char *p)
{
	if (!*p)
		return false;
	if (*p == '/')
		return true;
	return *p != '-' && !strchr(p, '/') && !strchr(p, '\\') &&
	       !(((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) &&
		 p[1] == ':');
}

bool fyai_resume_token_valid(const char *token)
{
	size_t i, len;
	char c;

	if (!token)
		return false;
	len = strlen(token);
	if (len < TOKEN_MIN || len > TOKEN_MAX)
		return false;
	for (i = 0; i < len; i++) {
		c = token[i];
		if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
		      (c >= '0' && c <= '9') || c == '_' || c == '-'))
			return false;
	}
	return true;
}

/* The hash of "BODY:TOKEN" as 64 lowercase hex characters. */
static int mac_hex(char hex[65], const char *body, size_t blen,
		   const char *token)
{
	static const char digits[] = "0123456789abcdef";
	size_t tlen = strlen(token);
	unsigned char md[EVP_MAX_MD_SIZE];
	unsigned int mdlen = 0;
	char *buf;
	int rc, i;

	buf = malloc(blen + 1 + tlen);
	if (!buf)
		return -1;
	memcpy(buf, body, blen);
	buf[blen] = ':';
	memcpy(buf + blen + 1, token, tlen);
	rc = EVP_Digest(buf, blen + 1 + tlen, md, &mdlen, EVP_sha256(), NULL);
	OPENSSL_cleanse(buf, blen + 1 + tlen);
	free(buf);
	if (rc != 1 || mdlen != 32)
		return -1;
	for (i = 0; i < 32; i++) {
		hex[i * 2] = digits[md[i] >> 4];
		hex[i * 2 + 1] = digits[md[i] & 15];
	}
	hex[64] = '\0';
	return 0;
}

int fyai_resume_build(char *out, size_t cap, pid_t pid, time_t now,
		      const char *token, const char *const *argv, size_t argc,
		      const char *cwd)
{
	char body[FYAI_RESUME_MAX_BYTES];
	char hex[65];
	size_t i, n;
	int w;

	if (!out || !cap || pid <= 0 || now <= 0 ||
	    !fyai_resume_token_valid(token) || argc > FYAI_RESUME_MAX_ARGV)
		return -1;

	w = snprintf(body, sizeof(body), "pid=%lld:time=%lld",
		     (long long)pid, (long long)now);
	if (w < 0 || (size_t)w >= sizeof(body))
		return -1;
	n = (size_t)w;

	if (!argc) {
		if (n + sizeof(":clear=1") > sizeof(body))
			return -1;
		memcpy(body + n, ":clear=1", sizeof(":clear=1"));
		n += sizeof(":clear=1") - 1;
	} else {
		if (!argv || !argv[0] || !program_ok(argv[0]) ||
		    n + sizeof(":argv=") > sizeof(body))
			return -1;
		memcpy(body + n, ":argv=", sizeof(":argv="));
		n += sizeof(":argv=") - 1;
		for (i = 0; i < argc; i++) {
			if (!argv[i] || !text_ok(argv[i]))
				return -1;
			if (i)
				if (n + 2 > sizeof(body))
					return -1;
			if (i)
				body[n++] = ',';
			w = b64_encode(body + n, sizeof(body) - n, argv[i],
				       strlen(argv[i]));
			if (w < 0)
				return -1;
			n += (size_t)w;
		}
		if (cwd) {
			if (*cwd != '/' || !text_ok(cwd) ||
			    n + sizeof(":cwd=") > sizeof(body))
				return -1;
			memcpy(body + n, ":cwd=", sizeof(":cwd="));
			n += sizeof(":cwd=") - 1;
			w = b64_encode(body + n, sizeof(body) - n, cwd,
				       strlen(cwd));
			if (w < 0)
				return -1;
			n += (size_t)w;
		}
	}

	if (mac_hex(hex, body, n, token))
		return -1;
	/* OSC 7577 ; body : mac = hex ST */
	w = snprintf(out, cap, "\033]7577;%.*s:mac=%s\033\\", (int)n, body, hex);
	if (w < 0 || (size_t)w >= cap || w > FYAI_RESUME_MAX_BYTES)
		return -1;
	return w;
}

struct fyai_resume_report *fyai_resume_report_open(void)
{
	struct fyai_resume_report *r;
	const char *env = getenv(FYAI_RESUME_TOKEN_ENV);
	char token[TOKEN_MAX + 2];
	size_t len;

	if (!env)
		return NULL;
	len = strlen(env);
	/* Copy, then remove, before anything can start a child. */
	memcpy(token, env, len < sizeof(token) ? len : sizeof(token) - 1);
	token[len < sizeof(token) ? len : sizeof(token) - 1] = '\0';
	unsetenv(FYAI_RESUME_TOKEN_ENV);

	if (!fyai_resume_token_valid(token)) {
		OPENSSL_cleanse(token, sizeof(token));
		return NULL;
	}
	r = calloc(1, sizeof(*r));
	if (r) {
		memcpy(r->token, token, strlen(token) + 1);
		r->fd = -1;
		r->now = NULL;
		active = r;
		active_pid = getpid();
	}
	OPENSSL_cleanse(token, sizeof(token));
	return r;
}

/*
 * The life of the record at the terminal:
 *
 *   state     enable    set(cmd)            clear               lost
 *   INERT     IDLE      -                   -                   ENDING
 *   IDLE      -         send, REPORTED      -                   ENDING
 *   REPORTED  -         send if new         send, IDLE          ENDING
 *   ENDING    -         -                   -                   -
 *
 * INERT is a token that no frontend has enabled. ENDING is a terminal that is
 * going away: its record is what brings the program back, so nothing may
 * change it. A failed write leaves the state as it was, so the next call
 * sends again.
 */
void fyai_resume_report_enable(struct fyai_resume_report *r)
{
	if (r && r->state == FYAI_RESUME_INERT)
		r->state = FYAI_RESUME_IDLE;
}

void fyai_resume_report_lost(struct fyai_resume_report *r)
{
	if (r)
		r->state = FYAI_RESUME_ENDING;
}

enum fyai_resume_state fyai_resume_report_state(const struct fyai_resume_report *r)
{
	return r ? r->state : FYAI_RESUME_INERT;
}

void fyai_resume_report_set_fd(struct fyai_resume_report *r, int fd)
{
	if (!r)
		return;
	if (r->own_fd && r->fd >= 0)
		close(r->fd);
	r->fd = fd;
	r->own_fd = false;
}

void fyai_resume_report_set_clock(struct fyai_resume_report *r,
				  time_t (*now)(void))
{
	if (r)
		r->now = now;
}

static int tty_fd(struct fyai_resume_report *r)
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
	size_t off = 0;
	ssize_t n;

	while (off < len) {
		n = write(fd, buf + off, len - off);
		if (n > 0) {
			off += (size_t)n;
			continue;
		}
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && errno == EAGAIN && off) {
			/* Part is out; finish it rather than leave junk. */
			if (poll(&pfd, 1, 100) > 0)
				continue;
		}
		return -1;
	}
	return 0;
}

/*
 * The key of a report: the command and the directory, joined by newlines,
 * which a reportable element cannot hold. An unreportable one has the key "!".
 */
static bool make_key(char *key, size_t cap, const char *const *argv,
		     size_t argc, const char *cwd)
{
	size_t i, n = 0;
	int w;

	for (i = 0; i < argc; i++) {
		w = snprintf(key + n, cap - n, "%s\n", argv[i]);
		if (w < 0 || (size_t)w >= cap - n)
			return false;
		n += (size_t)w;
	}
	w = snprintf(key + n, cap - n, "\n%s", cwd ? cwd : "");
	return w >= 0 && (size_t)w < cap - n;
}

static int emit(struct fyai_resume_report *r, const char *const *argv,
		size_t argc, const char *cwd, const char *key)
{
	char out[FYAI_RESUME_MAX_BYTES + 1];
	time_t now = r->now ? r->now() : time(NULL);
	int fd, len;

	if (r->state == FYAI_RESUME_REPORTED && !strcmp(r->key, key))
		return 0;
	fd = tty_fd(r);
	if (fd < 0)
		return -1;
	len = fyai_resume_build(out, sizeof(out), getpid(), now, r->token,
				argv, argc, cwd);
	if (len < 0)
		return -2;
	if (send_all(fd, out, (size_t)len))
		return -1;
	r->state = argc ? FYAI_RESUME_REPORTED : FYAI_RESUME_IDLE;
	snprintf(r->key, sizeof(r->key), "%s", argc ? key : "");
	return 0;
}

int fyai_resume_report_clear(struct fyai_resume_report *r)
{
	if (!r)
		return -1;
	switch (r->state) {
	case FYAI_RESUME_REPORTED:
		return emit(r, NULL, 0, NULL, "") ? -1 : 0;
	case FYAI_RESUME_IDLE:
	case FYAI_RESUME_ENDING:
		/* No record, or one that must stay. */
		return 0;
	default:
		return -1;
	}
}

int fyai_resume_report_set(struct fyai_resume_report *r,
			   const char *const *argv, size_t argc,
			   const char *cwd)
{
	char key[KEY_MAX];
	int rc;

	if (!r || r->state == FYAI_RESUME_INERT)
		return -1;
	if (r->state == FYAI_RESUME_ENDING)
		return 0;
	if (!argc || !make_key(key, sizeof(key), argv, argc, cwd))
		return fyai_resume_report_clear(r);
	rc = emit(r, argv, argc, cwd, key);
	if (rc == -2)
		/* Not reportable: do not leave the earlier command behind. */
		return fyai_resume_report_clear(r);
	return rc ? -1 : 0;
}

void fyai_resume_handoff(void)
{
	if (!active || active->state == FYAI_RESUME_INERT ||
	    active->state == FYAI_RESUME_ENDING || active_pid != getpid())
		return;
	setenv(FYAI_RESUME_TOKEN_ENV, active->token, 1);
}

void fyai_resume_handoff_end(void)
{
	unsetenv(FYAI_RESUME_TOKEN_ENV);
}

void fyai_resume_report_close(struct fyai_resume_report *r)
{
	if (!r)
		return;
	if (r == active)
		active = NULL;
	if (r->own_fd && r->fd >= 0)
		close(r->fd);
	OPENSSL_cleanse(r, sizeof(*r));
	free(r);
}
