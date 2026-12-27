/*
 * fyai_buf_api_test.c - formats, UTF-8 and refusals of the byte buffer
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <stdint.h>
#include <string.h>
#include <wchar.h>

#include "fyai_buf.h"
#include "fyai_test.h"

#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(buf, reserve, buf_reserve)
FYAI_TEST_ENTRY(buf, appendf, buf_appendf)
FYAI_TEST_ENTRY(buf, append_utf8, buf_utf8)
FYAI_TEST_ENTRY(buf, empty_additions, buf_empty)
FYAI_TEST_ENTRY(buf, refuses_what_cannot_fit, buf_refusals)
FYAI_TEST_ENTRY(queue, empty_edges, queue_empty)

int buf_reserve(void)
{
	struct fyai_buf b = { 0 };
	char *data;

	FYAI_TCHECK(!fyai_buf_reserve(&b, 0));
	FYAI_TCHECK(!b.data && !b.cap);
	FYAI_TCHECK(!fyai_buf_reserve(&b, 1));
	FYAI_TCHECK(b.data && b.cap >= 1 && !b.len);
	data = b.data;
	FYAI_TCHECK(!fyai_buf_reserve(&b, b.cap));
	FYAI_TCHECK(b.data == data);
	FYAI_TCHECK(!fyai_buf_reserve(&b, 100000));
	FYAI_TCHECK(b.cap >= 100000 && !b.len);
	fyai_buf_free(&b);
	return 0;
}

int buf_appendf(void)
{
	struct fyai_buf b = { 0 };
	int rc;

	FYAI_TCHECK(!fyai_buf_appendf(&b, "%s=%d;", "a", 12));
	FYAI_TCHECK(!strcmp(b.data, "a=12;") && b.len == 5);
	FYAI_TCHECK(!fyai_buf_appendf(&b, "%09000d", 7));
	FYAI_TCHECK(b.len == 9005 && b.data[9004] == '7' && !b.data[9005]);
	/* A format that fails adds nothing: the C locale has no U+0100. */
	rc = fyai_buf_appendf(&b, "%ls", L"\x100");
	FYAI_TCHECK(rc == -1 && b.len == 9005);
	fyai_buf_free(&b);
	return 0;
}

int buf_utf8(void)
{
	/* Each length at both of its ends. */
	const struct {
		unsigned int cp;
		const char *want;
	} v[] = {
		{ 0x24, "$" }, { 0x7f, "\x7f" },
		{ 0x80, "\xc2\x80" }, { 0x7ff, "\xdf\xbf" },
		{ 0x800, "\xe0\xa0\x80" }, { 0xffff, "\xef\xbf\xbf" },
		{ 0x10000, "\xf0\x90\x80\x80" },
		{ 0x10ffff, "\xf4\x8f\xbf\xbf" },
	};
	struct fyai_buf b = { 0 };
	size_t i;

	for (i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		fyai_buf_clear(&b);
		FYAI_TCHECK(!fyai_buf_append_utf8(&b, v[i].cp));
		FYAI_TCHECK(b.len == strlen(v[i].want) &&
			    !strcmp(b.data, v[i].want));
	}
	fyai_buf_clear(&b);
	FYAI_TCHECK(!fyai_buf_append_utf8(&b, 0));
	FYAI_TCHECK(b.len == 1 && !b.data[0]);
	fyai_buf_free(&b);
	return 0;
}

int buf_empty(void)
{
	struct fyai_buf b = { 0 };

	fyai_buf_trim(&b);
	FYAI_TCHECK(!b.data);
	/* Adding nothing still makes a C string. */
	FYAI_TCHECK(!fyai_buf_append(&b, ""));
	FYAI_TCHECK(b.data && !*b.data && !b.len);
	FYAI_TCHECK(!fyai_buf_append_data(&b, NULL, 0) && !b.len);
	FYAI_TCHECK(!fyai_buf_append_line(&b, "", 0));
	FYAI_TCHECK(!strcmp(b.data, "\n"));
	fyai_buf_trim(&b);
	FYAI_TCHECK(!b.len && !*b.data);
	/* Only line ends go, and only from the end. */
	FYAI_TCHECK(!fyai_buf_append(&b, "\na \t\r"));
	fyai_buf_trim(&b);
	FYAI_TCHECK(!strcmp(b.data, "\na \t"));
	/* Embedded NUL bytes are content. */
	fyai_buf_clear(&b);
	FYAI_TCHECK(!fyai_buf_append_data(&b, "a\0b", 3));
	FYAI_TCHECK(fyai_buf_pending(&b) == 3 && !memcmp(b.data, "a\0b", 4));
	fyai_buf_drop_front(&b, 3);
	FYAI_TCHECK(!b.len);
	fyai_buf_free(&b);
	fyai_buf_free(&b);
	return 0;
}

int buf_refusals(void)
{
	struct fyai_buf_queue q = { 0 };
	struct fyai_buf b = { 0 };
	char *at;

	FYAI_TCHECK(!fyai_buf_append(&b, "keep"));
	FYAI_TCHECK(fyai_buf_reserve(&b, SIZE_MAX) == -1);
	at = fyai_buf_extend(&b, SIZE_MAX);
	FYAI_TCHECK(!at);
	at = fyai_buf_extend(&b, SIZE_MAX - 5);
	FYAI_TCHECK(!at);
	FYAI_TCHECK(fyai_buf_append_data(&b, "x", SIZE_MAX) == -1);
	FYAI_TCHECK(fyai_buf_append_line(&b, "x", SIZE_MAX) == -1);
	FYAI_TCHECK(b.len == 4 && !strcmp(b.data, "keep"));
	fyai_buf_free(&b);

	FYAI_TCHECK(!fyai_buf_queue_append(&q, "keep", 4));
	at = fyai_buf_queue_extend(&q, SIZE_MAX);
	FYAI_TCHECK(!at);
	FYAI_TCHECK(fyai_buf_queue_append(&q, "x", SIZE_MAX) == -1);
	FYAI_TCHECK(fyai_buf_queue_len(&q) == 4);
	fyai_buf_queue_free(&q);
	return 0;
}

int queue_empty(void)
{
	struct fyai_buf_queue q = { 0 };
	struct iovec iov;
	const char *p;
	size_t n = 9;

	p = fyai_buf_queue_pullup(&q, 0);
	FYAI_TCHECK(p && !*p);
	FYAI_TCHECK(!fyai_buf_queue_pullup(&q, 1));
	FYAI_TCHECK(!fyai_buf_queue_append(&q, NULL, 0));
	FYAI_TCHECK(!fyai_buf_queue_len(&q));
	FYAI_TCHECK(!fyai_buf_queue_iovec(&q, &iov, 1));
	FYAI_TCHECK(!fyai_buf_queue_append(&q, "ab", 2));
	/* Consuming nothing changes nothing. */
	fyai_buf_queue_consume(&q, 0);
	FYAI_TCHECK(fyai_buf_queue_len(&q) == 2);
	fyai_buf_queue_free(&q);
	p = fyai_buf_queue_peek(&q, &n);
	FYAI_TCHECK(p && !n);
	return 0;
}
