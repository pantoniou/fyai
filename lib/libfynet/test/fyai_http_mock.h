/*
 * fyai_http_mock.h - a scripted HTTP server for tests
 *
 * The server is fyai_httpd on the loop of the test: no process, no thread. A
 * request takes the next answer of the script, or the answer of a handler,
 * and the server records what it got. An answer can be held until the test
 * releases it, or stay open as a stream that the test writes to and ends.
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_HTTP_MOCK_H
#define FYAI_HTTP_MOCK_H

#include <stdbool.h>
#include <stddef.h>

struct fyai_diag;
struct fyai_event_loop;
struct fyai_httpd;
struct fyai_httpd_conn;

/* One answer. The strings must last as long as the server does. */
struct fyai_http_answer {
	int status;
	const char *body;	/* NULL: none; of a stream, its first part */
	bool hold;		/* wait for fyai_http_mock_release() */
	const char *headers;	/* CRLF lines; NULL: the type of JSON */
	/*
	 * Send the head and the body with no length, and keep the connection:
	 * fyai_http_mock_push() writes more, fyai_http_mock_end() ends it.
	 */
	bool stream;
	bool cut;		/* of a stream: end it after the body */
};

/* A request that the server got. A long value is cut. */
struct fyai_http_seen {
	char method[8];
	char target[256];
	char bearer[96];
	char headers[1024];	/* "name: value\n" for each */
	char body[2048];
};

/* Set @a to the answer of @req. False takes the next answer of the script. */
typedef bool (*fyai_http_mock_fn)(void *data, const struct fyai_http_seen *req,
				  struct fyai_http_answer *a);

#define FYAI_HTTP_MOCK_SEEN_MAX 16
#define FYAI_HTTP_MOCK_HELD_MAX 4

struct fyai_http_mock {
	struct fyai_httpd *h;
	char bound[64];			/* HOST:PORT */
	char url[72];			/* http://HOST:PORT/ */
	const struct fyai_http_answer *script;
	size_t n, next;
	fyai_http_mock_fn handler;	/* set after the start, or NULL */
	void *data;
	struct fyai_http_seen seen[FYAI_HTTP_MOCK_SEEN_MAX];
	size_t nseen;
	struct {
		struct fyai_httpd_conn *c;
		struct fyai_http_answer a;
	} held[FYAI_HTTP_MOCK_HELD_MAX];
	size_t nheld;
	struct fyai_httpd_conn *stream;	/* the newest open stream, or NULL */
	size_t dropped;		/* held or streamed, that the client closed */
	size_t extra;		/* requests after the end of the script */
};

/*
 * Serve the @n answers of @script on a free port of the loopback. A request
 * after the last one gets 500. It blocks SIGPIPE. A failure ends the test.
 */
void fyai_http_mock_start(struct fyai_http_mock *m, struct fyai_event_loop *loop,
			  struct fyai_diag *diag,
			  const struct fyai_http_answer *script, size_t n);
void fyai_http_mock_stop(struct fyai_http_mock *m);

/* Answer the oldest held request. */
void fyai_http_mock_release(struct fyai_http_mock *m);

/* Write @text to the open stream. */
void fyai_http_mock_push(struct fyai_http_mock *m, const char *text);
/* End the open stream. */
void fyai_http_mock_end(struct fyai_http_mock *m);

/*
 * The value of the header @name of request @i in @buf, compared without case.
 * False when the request had none.
 */
bool fyai_http_mock_header(const struct fyai_http_mock *m, size_t i,
			   const char *name, char *buf, size_t size);

#endif
