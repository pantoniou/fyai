/*
 * fyai_http_mock.c - a scripted HTTP server for tests
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "fyai_http_mock.h"
#include "fyai_httpd.h"
#include "fyai_test.h"

#define JSON_TYPE "Content-Type: application/json\r\n"

static void mock_answer_send(struct fyai_http_mock *m, struct fyai_httpd_conn *c,
			     const struct fyai_http_answer *a)
{
	const char *headers = a->headers ? a->headers : JSON_TYPE;
	const char *body = a->body ? a->body : "";
	char head[1024];
	int len;

	if (!a->stream) {
		fyai_httpd_respond(c, a->status, NULL, headers, body,
				   strlen(body));
		return;
	}
	len = snprintf(head, sizeof(head),
		       "HTTP/1.1 %d Mock\r\n%sConnection: close\r\n\r\n",
		       a->status, headers);
	FYAI_TCHECK(len > 0 && (size_t)len < sizeof(head));
	fyai_httpd_conn_hold(c);
	if (fyai_httpd_conn_write(c, head, (size_t)len) ||
	    (*body && fyai_httpd_conn_write(c, body, strlen(body))))
		return;
	if (a->cut) {
		fyai_httpd_conn_done(c, true);
		return;
	}
	m->stream = c;
}

static void mock_record(struct fyai_http_seen *s,
			const struct fyai_http_request *req)
{
	size_t i, len = 0;
	int rc;

	memset(s, 0, sizeof(*s));
	snprintf(s->method, sizeof(s->method), "%s",
		 req->method ? req->method : "");
	snprintf(s->target, sizeof(s->target), "%s",
		 req->target ? req->target : "");
	snprintf(s->bearer, sizeof(s->bearer), "%s",
		 req->bearer ? req->bearer : "");
	snprintf(s->body, sizeof(s->body), "%s", req->body ? req->body : "");
	for (i = 0; i < req->nheaders && len < sizeof(s->headers); i++) {
		rc = snprintf(s->headers + len, sizeof(s->headers) - len,
			      "%s: %s\n", req->headers[i].name,
			      req->headers[i].value);
		FYAI_TCHECK(rc >= 0);
		len += (size_t)rc;
	}
}

static void mock_request(void *data, struct fyai_httpd_conn *c,
			 const struct fyai_http_request *req)
{
	struct fyai_http_mock *m = data;
	struct fyai_http_answer a = {};
	struct fyai_http_seen over, *seen;

	seen = m->nseen < FYAI_HTTP_MOCK_SEEN_MAX ? &m->seen[m->nseen++] : &over;
	mock_record(seen, req);
	if (!m->handler || !m->handler(m->data, seen, &a)) {
		if (m->next >= m->n) {
			m->extra++;
			fyai_httpd_respond(c, 500, NULL, NULL, "{}", 2);
			return;
		}
		a = m->script[m->next++];
	}
	if (a.hold) {
		FYAI_TCHECK(m->nheld < FYAI_HTTP_MOCK_HELD_MAX);
		fyai_httpd_conn_hold(c);
		m->held[m->nheld].c = c;
		m->held[m->nheld].a = a;
		m->nheld++;
		return;
	}
	mock_answer_send(m, c, &a);
}

static void mock_forget_held(struct fyai_http_mock *m, size_t i)
{
	memmove(&m->held[i], &m->held[i + 1],
		(m->nheld - i - 1) * sizeof(m->held[0]));
	m->nheld--;
}

static void mock_closed(void *data, struct fyai_httpd_conn *c)
{
	struct fyai_http_mock *m = data;
	size_t i;

	/* Closed before the test ended it: the client dropped it. */
	if (m->stream == c) {
		m->stream = NULL;
		m->dropped++;
		return;
	}
	for (i = 0; i < m->nheld; i++) {
		if (m->held[i].c != c)
			continue;
		m->dropped++;
		mock_forget_held(m, i);
		return;
	}
}

void fyai_http_mock_start(struct fyai_http_mock *m, struct fyai_event_loop *loop,
			  struct fyai_diag *diag,
			  const struct fyai_http_answer *script, size_t n)
{
	const struct fyai_httpd_opts opts = {
		.loop = loop, .max_conns = 16, .max_output = 1u << 20,
		.max_body = 65536,
	};
	const struct fyai_httpd_ops ops = {
		.request = mock_request, .closed = mock_closed, .data = m,
	};
	sigset_t mask;
	int rc;

	/* A write to a client that left is an error, not the end of the test. */
	sigemptyset(&mask);
	sigaddset(&mask, SIGPIPE);
	sigprocmask(SIG_BLOCK, &mask, NULL);

	memset(m, 0, sizeof(*m));
	m->script = script;
	m->n = n;
	m->h = fyai_httpd_new(diag, &opts, &ops);
	FYAI_TCHECK(m->h);
	rc = fyai_httpd_listen(m->h, "127.0.0.1:0", NULL, m->bound,
			       sizeof(m->bound));
	FYAI_TCHECK(!rc);
	snprintf(m->url, sizeof(m->url), "http://%s/", m->bound);
}

void fyai_http_mock_stop(struct fyai_http_mock *m)
{
	m->stream = NULL;
	m->nheld = 0;
	fyai_httpd_close(m->h);
	m->h = NULL;
}

void fyai_http_mock_release(struct fyai_http_mock *m)
{
	struct fyai_httpd_conn *c;
	struct fyai_http_answer a;

	FYAI_TCHECK(m->nheld > 0);
	c = m->held[0].c;
	a = m->held[0].a;
	mock_forget_held(m, 0);
	mock_answer_send(m, c, &a);
}

void fyai_http_mock_push(struct fyai_http_mock *m, const char *text)
{
	int rc;

	FYAI_TCHECK(m->stream);
	rc = fyai_httpd_conn_write(m->stream, text, strlen(text));
	FYAI_TCHECK(!rc);
}

void fyai_http_mock_end(struct fyai_http_mock *m)
{
	struct fyai_httpd_conn *c = m->stream;

	FYAI_TCHECK(c);
	m->stream = NULL;
	fyai_httpd_conn_done(c, true);
}

bool fyai_http_mock_header(const struct fyai_http_mock *m, size_t i,
			   const char *name, char *buf, size_t size)
{
	const char *line, *end;
	size_t len = strlen(name);

	FYAI_TCHECK(i < m->nseen);
	for (line = m->seen[i].headers; *line; line = *end ? end + 1 : end) {
		end = line + strcspn(line, "\n");
		if (strncasecmp(line, name, len) || line[len] != ':')
			continue;
		line += len + 1;
		line += strspn(line, " ");
		snprintf(buf, size, "%.*s", (int)(end - line), line);
		return true;
	}
	return false;
}
