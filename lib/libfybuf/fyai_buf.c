/* SPDX-License-Identifier: MIT */
#include "config.h"
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "fyai_buf.h"

int fyai_buf_reserve(struct fyai_buf *buf, size_t need)
{
	size_t cap;
	char *data;

	if (need <= buf->cap)
		return 0;

	/*
	 * Give the consumed front of a queue back before it grows. Wait until
	 * the front is not smaller than the content: a byte is then not moved
	 * again and again, and the buffer stays near the size of what waits.
	 */
	if (buf->off && buf->off >= buf->len - buf->off) {
		memmove(buf->data, buf->data + buf->off, buf->len - buf->off);
		need -= buf->off;
		buf->len -= buf->off;
		buf->off = 0;
		buf->data[buf->len] = '\0';
		if (need <= buf->cap)
			return 0;
	}

	cap = buf->cap ? buf->cap : 4096;
	while (cap < need) {
		if (cap > SIZE_MAX / 2)
			return -1;
		cap *= 2;
	}

	data = realloc(buf->data, cap);
	if (!data)
		return -1;

	buf->data = data;
	buf->cap = cap;
	return 0;
}

char *fyai_buf_extend(struct fyai_buf *buf, size_t n)
{
	char *at;

	/* A queue that was read to its end starts again at its front. */
	if (buf->off && buf->off == buf->len)
		buf->off = buf->len = 0;
	if (n > SIZE_MAX - buf->len - 1 || fyai_buf_reserve(buf, buf->len + n + 1))
		return NULL;
	at = buf->data + buf->len;
	buf->len += n;
	buf->data[buf->len] = '\0';
	return at;
}

int fyai_buf_append_data(struct fyai_buf *buf, const void *data, size_t len)
{
	char *at = fyai_buf_extend(buf, len);

	if (!at)
		return -1;
	if (len)
		memcpy(at, data, len);
	return 0;
}

int fyai_buf_append(struct fyai_buf *buf, const char *text)
{
	return fyai_buf_append_data(buf, text, strlen(text));
}

int fyai_buf_appendf(struct fyai_buf *buf, const char *fmt, ...)
{
	va_list ap;
	char *at;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);
	if (n < 0)
		return -1;
	/* fyai_buf_extend() keeps room for the NUL that vsnprintf() writes. */
	at = fyai_buf_extend(buf, n);
	if (!at)
		return -1;
	va_start(ap, fmt);
	vsnprintf(at, (size_t)n + 1, fmt, ap);
	va_end(ap);
	return 0;
}

int fyai_buf_append_utf8(struct fyai_buf *buf, unsigned int cp)
{
	char u[4];
	size_t n;

	if (cp < 0x80) {
		u[0] = (char)cp;
		n = 1;
	} else if (cp < 0x800) {
		u[0] = (char)(0xC0 | (cp >> 6));
		u[1] = (char)(0x80 | (cp & 0x3F));
		n = 2;
	} else if (cp < 0x10000) {
		u[0] = (char)(0xE0 | (cp >> 12));
		u[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
		u[2] = (char)(0x80 | (cp & 0x3F));
		n = 3;
	} else {
		u[0] = (char)(0xF0 | (cp >> 18));
		u[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
		u[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
		u[3] = (char)(0x80 | (cp & 0x3F));
		n = 4;
	}
	return fyai_buf_append_data(buf, u, n);
}

int fyai_buf_append_line(struct fyai_buf *buf, const void *data, size_t len)
{
	int rc;

	rc = fyai_buf_append_data(buf, data, len);
	if (rc)
		return rc;
	return fyai_buf_append_data(buf, "\n", 1);
}

void fyai_buf_trim(struct fyai_buf *buf)
{
	while (buf->len > buf->off && (buf->data[buf->len - 1] == '\n' ||
				       buf->data[buf->len - 1] == '\r'))
		buf->len--;
	if (buf->data)
		buf->data[buf->len] = '\0';
}

void fyai_buf_clear(struct fyai_buf *buf)
{
	buf->off = buf->len = 0;
	if (buf->data)
		buf->data[0] = '\0';
}

void fyai_buf_drop_front(struct fyai_buf *buf, size_t n)
{
	size_t have = fyai_buf_pending(buf);

	if (n >= have) {
		fyai_buf_clear(buf);
		return;
	}
	memmove(buf->data, buf->data + buf->off + n, have - n);
	buf->off = 0;
	buf->len = have - n;
	buf->data[buf->len] = '\0';
}

size_t fyai_buf_pending(const struct fyai_buf *buf)
{
	return buf->len - buf->off;
}

void fyai_buf_consume(struct fyai_buf *buf, size_t n)
{
	buf->off += n;
	if (buf->off >= buf->len)
		buf->off = buf->len = 0;
	if (buf->data)
		buf->data[buf->len] = '\0';
}

void fyai_buf_free(struct fyai_buf *buf)
{
	free(buf->data);
	memset(buf, 0, sizeof(*buf));
}

int fyai_buf_queue_append(struct fyai_buf_queue *q, const void *data, size_t len)
{
	return fyai_buf_append_data(&q->priv_buf, data, len);
}

char *fyai_buf_queue_extend(struct fyai_buf_queue *q, size_t n)
{
	return fyai_buf_extend(&q->priv_buf, n);
}

size_t fyai_buf_queue_len(const struct fyai_buf_queue *q)
{
	return fyai_buf_pending(&q->priv_buf);
}

const void *fyai_buf_queue_peek(const struct fyai_buf_queue *q, size_t *lenp)
{
	*lenp = fyai_buf_queue_len(q);
	if (!q->priv_buf.data)
		return "";
	return q->priv_buf.data + q->priv_buf.off;
}

const void *fyai_buf_queue_pullup(struct fyai_buf_queue *q, size_t len)
{
	const void *data;
	size_t have;

	data = fyai_buf_queue_peek(q, &have);
	return len <= have ? data : NULL;
}

int fyai_buf_queue_iovec(const struct fyai_buf_queue *q, struct iovec *iov,
			 int max)
{
	const void *data;
	size_t len;

	data = fyai_buf_queue_peek(q, &len);
	if (!len || max < 1)
		return 0;
	/* writev() does not write through this pointer. */
	iov[0].iov_base = (void *)data;
	iov[0].iov_len = len;
	return 1;
}

ssize_t fyai_buf_queue_find(const struct fyai_buf_queue *q, size_t from,
			    int byte)
{
	const char *data, *at;
	size_t len;

	data = fyai_buf_queue_peek(q, &len);
	if (from >= len)
		return -1;
	at = memchr(data + from, byte, len - from);
	return at ? at - data : -1;
}

void fyai_buf_queue_consume(struct fyai_buf_queue *q, size_t len)
{
	fyai_buf_consume(&q->priv_buf, len);
}

void fyai_buf_queue_clear(struct fyai_buf_queue *q)
{
	fyai_buf_clear(&q->priv_buf);
}

void fyai_buf_queue_free(struct fyai_buf_queue *q)
{
	fyai_buf_free(&q->priv_buf);
}
