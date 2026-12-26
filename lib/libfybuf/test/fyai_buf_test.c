/*
 * fyai_buf_test.c - unit tests for the growing byte buffer
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <string.h>

#include "fyai_buf.h"
#include "fyai_test.h"

#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(buf, append_keeps_a_nul, buf_append)
FYAI_TEST_ENTRY(buf, extend_counts_the_bytes, buf_extend)
FYAI_TEST_ENTRY(buf, a_queue_is_consumed_from_the_front, buf_queue)
FYAI_TEST_ENTRY(buf, a_queue_that_is_never_empty_stays_small, buf_queue_bounded)
FYAI_TEST_ENTRY(buf, trim_stops_at_the_front, buf_trim)
FYAI_TEST_ENTRY(buf, clear_keeps_the_memory, buf_clear)
FYAI_TEST_ENTRY(buf, drop_front_keeps_the_tail, buf_drop_front)
FYAI_TEST_ENTRY(queue, is_read_in_the_order_of_its_appends, queue_order)
FYAI_TEST_ENTRY(queue, finds_and_pulls_up, queue_find)
FYAI_TEST_ENTRY(queue, that_is_never_empty_stays_small, queue_bounded)

int buf_append(void)
{
	struct fyai_buf b = { 0 };

	FYAI_TCHECK(!fyai_buf_pending(&b));
	FYAI_TCHECK(!fyai_buf_append(&b, "ab"));
	FYAI_TCHECK(!fyai_buf_append_data(&b, "cd", 2));
	FYAI_TCHECK(!fyai_buf_append_line(&b, "ef", 2));
	FYAI_TCHECK(!strcmp(b.data, "abcdef\n") && fyai_buf_pending(&b) == 7);
	fyai_buf_free(&b);
	FYAI_TCHECK(!b.data && !b.len && !b.cap && !b.off);
	return 0;
}

int buf_extend(void)
{
	struct fyai_buf b = { 0 };
	char *at;
	size_t i;

	at = fyai_buf_extend(&b, 3);
	FYAI_TCHECK(at);
	memcpy(at, "xyz", 3);
	FYAI_TCHECK(fyai_buf_pending(&b) == 3 && !strcmp(b.data, "xyz"));
	/* The buffer grows past its first size and keeps what it holds. */
	for (i = 0; i < 5000; i++)
		FYAI_TCHECK(!fyai_buf_append_data(&b, "q", 1));
	FYAI_TCHECK(fyai_buf_pending(&b) == 5003 && !memcmp(b.data, "xyz", 3));
	fyai_buf_free(&b);
	return 0;
}

int buf_queue(void)
{
	struct fyai_buf b = { 0 };

	FYAI_TCHECK(!fyai_buf_append(&b, "abcde"));
	fyai_buf_consume(&b, 2);
	FYAI_TCHECK(fyai_buf_pending(&b) == 3 && !memcmp(b.data + b.off, "cde", 3));
	FYAI_TCHECK(!fyai_buf_append(&b, "fg"));
	FYAI_TCHECK(fyai_buf_pending(&b) == 5 && !memcmp(b.data + b.off, "cdefg", 5));
	/* A queue that was read to its end starts again at its front. */
	fyai_buf_consume(&b, 5);
	FYAI_TCHECK(!fyai_buf_pending(&b) && !b.off && !b.len);
	FYAI_TCHECK(!fyai_buf_append(&b, "h"));
	FYAI_TCHECK(b.off == 0 && !strcmp(b.data, "h"));
	fyai_buf_free(&b);
	return 0;
}

int buf_queue_bounded(void)
{
	struct fyai_buf b = { 0 };
	char block[1000];
	size_t i;

	/* One byte waits after each step, so the queue is never empty. */
	FYAI_TCHECK(!fyai_buf_append_data(&b, "a", 1));
	for (i = 0; i < 100000; i++) {
		memset(block, 'a' + (int)(i % 26), sizeof(block));
		FYAI_TCHECK(!fyai_buf_append_data(&b, block, sizeof(block)));
		fyai_buf_consume(&b, sizeof(block));
		FYAI_TCHECK(fyai_buf_pending(&b) == 1);
		FYAI_TCHECK(b.data[b.off] == 'a' + (int)(i % 26));
	}
	/* It never leaves its first allocation. */
	FYAI_TCHECK(b.cap <= 4096);
	fyai_buf_free(&b);
	return 0;
}

int buf_trim(void)
{
	struct fyai_buf b = { 0 };

	FYAI_TCHECK(!fyai_buf_append(&b, "ab\r\n\n"));
	fyai_buf_trim(&b);
	FYAI_TCHECK(!strcmp(b.data, "ab"));
	/* The bytes already consumed are not content to trim. */
	fyai_buf_consume(&b, 1);
	fyai_buf_trim(&b);
	FYAI_TCHECK(fyai_buf_pending(&b) == 1);
	fyai_buf_free(&b);
	return 0;
}

int buf_clear(void)
{
	struct fyai_buf b = { 0 };
	const char *data;
	size_t cap;

	/* An empty buffer can be cleared. */
	fyai_buf_clear(&b);
	FYAI_TCHECK(!b.data);

	FYAI_TCHECK(!fyai_buf_append(&b, "abc"));
	data = b.data;
	cap = b.cap;
	fyai_buf_clear(&b);
	FYAI_TCHECK(!fyai_buf_pending(&b) && !*b.data);
	FYAI_TCHECK(b.data == data && b.cap == cap);
	fyai_buf_free(&b);
	return 0;
}

int buf_drop_front(void)
{
	struct fyai_buf b = { 0 };

	fyai_buf_drop_front(&b, 1);
	FYAI_TCHECK(!b.data);
	FYAI_TCHECK(!fyai_buf_append(&b, "abcde"));
	fyai_buf_drop_front(&b, 2);
	FYAI_TCHECK(b.len == 3 && !strcmp(b.data, "cde"));
	fyai_buf_drop_front(&b, 10);
	FYAI_TCHECK(!b.len && !*b.data);
	fyai_buf_free(&b);
	return 0;
}

int queue_order(void)
{
	struct fyai_buf_queue q = { 0 };
	struct iovec iov[2];
	const char *p;
	char *at;
	size_t n;

	/* A queue of nothing answers every call. */
	p = fyai_buf_queue_peek(&q, &n);
	FYAI_TCHECK(p && !n && !fyai_buf_queue_len(&q));
	FYAI_TCHECK(!fyai_buf_queue_iovec(&q, iov, 2));
	fyai_buf_queue_consume(&q, 3);
	fyai_buf_queue_clear(&q);

	FYAI_TCHECK(!fyai_buf_queue_append(&q, "abc", 3));
	at = fyai_buf_queue_extend(&q, 2);
	FYAI_TCHECK(at);
	memcpy(at, "de", 2);
	FYAI_TCHECK(fyai_buf_queue_len(&q) == 5);
	fyai_buf_queue_consume(&q, 2);
	p = fyai_buf_queue_peek(&q, &n);
	FYAI_TCHECK(n == 3 && !memcmp(p, "cde", 3));
	FYAI_TCHECK(!fyai_buf_queue_iovec(&q, iov, 0));
	FYAI_TCHECK(fyai_buf_queue_iovec(&q, iov, 2) == 1);
	FYAI_TCHECK(iov[0].iov_len == 3 && !memcmp(iov[0].iov_base, "cde", 3));

	/* To take more than waits takes all. */
	fyai_buf_queue_consume(&q, 100);
	FYAI_TCHECK(!fyai_buf_queue_len(&q));
	FYAI_TCHECK(!fyai_buf_queue_append(&q, "f", 1));
	p = fyai_buf_queue_peek(&q, &n);
	FYAI_TCHECK(n == 1 && *p == 'f');
	fyai_buf_queue_clear(&q);
	FYAI_TCHECK(!fyai_buf_queue_len(&q));
	fyai_buf_queue_free(&q);
	return 0;
}

int queue_find(void)
{
	struct fyai_buf_queue q = { 0 };
	const char *p;

	FYAI_TCHECK(fyai_buf_queue_find(&q, 0, '\n') == -1);
	FYAI_TCHECK(!fyai_buf_queue_append(&q, "xx\nab\ncd", 8));
	fyai_buf_queue_consume(&q, 3);
	/* The offsets count from the front, not from the start of memory. */
	FYAI_TCHECK(fyai_buf_queue_find(&q, 0, '\n') == 2);
	FYAI_TCHECK(fyai_buf_queue_find(&q, 2, '\n') == 2);
	FYAI_TCHECK(fyai_buf_queue_find(&q, 3, '\n') == -1);
	FYAI_TCHECK(fyai_buf_queue_find(&q, 100, '\n') == -1);
	p = fyai_buf_queue_pullup(&q, 3);
	FYAI_TCHECK(p && !memcmp(p, "ab\n", 3));
	p = fyai_buf_queue_pullup(&q, 5);
	FYAI_TCHECK(p && !strcmp(p, "ab\ncd"));
	FYAI_TCHECK(!fyai_buf_queue_pullup(&q, 6));
	fyai_buf_queue_free(&q);
	return 0;
}

int queue_bounded(void)
{
	struct fyai_buf_queue q = { 0 };
	char block[1000];
	const char *p;
	size_t i, n;

	/* One byte waits after each step, so the queue is never empty. */
	FYAI_TCHECK(!fyai_buf_queue_append(&q, "a", 1));
	for (i = 0; i < 100000; i++) {
		memset(block, 'a' + (int)(i % 26), sizeof(block));
		FYAI_TCHECK(!fyai_buf_queue_append(&q, block, sizeof(block)));
		fyai_buf_queue_consume(&q, sizeof(block));
		p = fyai_buf_queue_peek(&q, &n);
		FYAI_TCHECK(n == 1 && *p == 'a' + (int)(i % 26));
	}
	/* The one test that looks inside: it never leaves its first allocation. */
	FYAI_TCHECK(q.priv_buf.cap <= 4096);
	fyai_buf_queue_free(&q);
	return 0;
}
