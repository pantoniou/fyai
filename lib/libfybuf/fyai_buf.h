/* SPDX-License-Identifier: MIT */
/*
 * A growing byte buffer. The content is data[off..len). A zeroed buffer is
 * empty and valid. Every call that adds bytes keeps a NUL after the content,
 * so a buffer of text is a C string at data + off. A buffer that is read from
 * the front, a queue, takes the bytes out with fyai_buf_consume(); the others
 * keep @off at 0.
 */
#ifndef FYAI_BUF_H
#define FYAI_BUF_H

#include <stddef.h>
#include <sys/types.h>
#include <sys/uio.h>

struct fyai_buf {
	char *data;
	size_t len;
	size_t cap;
	size_t off;
};

/*
 * Make room for @need bytes in all, the content and its NUL included, counted
 * from @data. The call can move the content of a queue to the front, so read
 * @data, @len and @off again after it.
 */
int fyai_buf_reserve(struct fyai_buf *buf, size_t need);
int fyai_buf_append(struct fyai_buf *buf, const char *text);
int fyai_buf_append_data(struct fyai_buf *buf, const void *data, size_t len);
__attribute__((format(printf, 2, 3)))
int fyai_buf_appendf(struct fyai_buf *buf, const char *fmt, ...);
/* Append the code point @cp as UTF-8. */
int fyai_buf_append_utf8(struct fyai_buf *buf, unsigned int cp);
/* Append @len bytes and a newline. */
int fyai_buf_append_line(struct fyai_buf *buf, const void *data, size_t len);

/*
 * Count @n bytes at the end as content and return where they go, or NULL when
 * memory runs out. The pointer is valid until the next call that adds to
 * @buf.
 */
char *fyai_buf_extend(struct fyai_buf *buf, size_t n);

/* Drop the newlines and carriage returns at the end of the content. */
void fyai_buf_trim(struct fyai_buf *buf);

/* Drop the content and keep the memory. */
void fyai_buf_clear(struct fyai_buf *buf);

/*
 * Drop the first @n bytes of the content, or all when fewer are there, and
 * move the rest to the front. It is for a text of which only the end is kept;
 * bytes that are read from the front go in a struct fyai_buf_queue.
 */
void fyai_buf_drop_front(struct fyai_buf *buf, size_t n);

/* The bytes of the content. */
size_t fyai_buf_pending(const struct fyai_buf *buf);

/* Take @n bytes from the front. A buffer that is empty then starts again. */
void fyai_buf_consume(struct fyai_buf *buf, size_t n);

/* Free the memory and leave an empty buffer. */
void fyai_buf_free(struct fyai_buf *buf);

/*
 * A queue of bytes: append at the end, read from the front. A zeroed queue is
 * empty and valid. The fields are private: use the calls, so that the queue
 * can become a chain of segments with no change of a caller. A pointer that a
 * call returns is valid until the next call that changes the queue.
 */
struct fyai_buf_queue {
	struct fyai_buf priv_buf;
};

int fyai_buf_queue_append(struct fyai_buf_queue *q, const void *data, size_t len);
/*
 * Queue @n bytes and return where they go, in one piece, for the caller to
 * fill. NULL when memory runs out.
 */
char *fyai_buf_queue_extend(struct fyai_buf_queue *q, size_t n);
/* The bytes that wait. */
size_t fyai_buf_queue_len(const struct fyai_buf_queue *q);
/* The first contiguous part. @lenp gets its size, 0 for an empty queue. */
const void *fyai_buf_queue_peek(const struct fyai_buf_queue *q, size_t *lenp);
/*
 * Make the first @len bytes contiguous. NULL: not that many, or no memory.
 * When @len is all that waits, a NUL follows them.
 */
const void *fyai_buf_queue_pullup(struct fyai_buf_queue *q, size_t len);
/* Fill @iov for writev(). Returns the number of parts, at most @max. */
int fyai_buf_queue_iovec(const struct fyai_buf_queue *q, struct iovec *iov,
			 int max);
/* The offset of @byte from the front, searched from @from on, or -1. */
ssize_t fyai_buf_queue_find(const struct fyai_buf_queue *q, size_t from,
			    int byte);
/* Take @len bytes from the front, or all when fewer wait. */
void fyai_buf_queue_consume(struct fyai_buf_queue *q, size_t len);
/* Drop all that waits and keep the memory. */
void fyai_buf_queue_clear(struct fyai_buf_queue *q);
/* Free the memory and leave an empty queue. */
void fyai_buf_queue_free(struct fyai_buf_queue *q);

#endif
