/*
 * fyai_file.h - bounded reads of text files
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_FILE_H
#define FYAI_FILE_H

#include <stdbool.h>
#include <stddef.h>
#include <libfyaml/libfyaml-util.h>

bool fyut_data_is_binary(const char *data, size_t len)
	FY_EXPORT;

/* The whole file as text; a binary file gives a report of its size. */
char *fyut_read_text_file(const char *path)
	FY_EXPORT;
/* Read at most @max_bytes bytes. Set @fullp to the complete file size. */
char *fyut_read_text_file_limited(const char *path, size_t max_bytes,
				  size_t *fullp)
	FY_EXPORT;

/* Details about a windowed read. */
struct fyut_read_text_info {
	size_t full_bytes;	/* complete file size */
	long long total_lines;	/* complete line count */
	long long first_line;	/* 1-based first line returned, 0 if none */
	long long last_line;	/* 1-based last line returned, 0 if none */
	size_t first_byte;	/* zero-based first byte returned */
	size_t next_byte;	/* zero-based byte after returned data */
	bool byte_capped;	/* the byte limit stopped the read */
	bool binary;		/* the report replaces the content */
};

/* Read a byte-bounded line window. A nonnegative @offset_bytes overrides
 * @offset. Zero values for @limit and @max_bytes remove those limits. */
char *fyut_read_text_file_window(const char *path, long long offset,
				 long long offset_bytes, long long limit,
				 size_t max_bytes,
				 struct fyut_read_text_info *info)
	FY_EXPORT;

/*
 * Read up to @max bytes of @path from zero-based @offset. Return them in a
 * malloc'd buffer, with *@lenp the bytes read and *@fullp the file size, or
 * NULL with errno set.
 */
char *fyut_read_file_bytes(const char *path, size_t offset, size_t max,
			   size_t *lenp, size_t *fullp)
	FY_EXPORT;
/* Write @len bytes, which may hold NUL, to @path. Return 0 or -1 with errno. */
int fyut_write_file_bytes(const char *path, const void *data, size_t len)
	FY_EXPORT;

#endif
