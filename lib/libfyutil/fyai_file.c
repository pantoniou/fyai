/*
 * fyai_file.c - bounded reads of text files
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#include "fyai_buf.h"
#include "fyai_file.h"

/*
 * Detect binary data the way git does: a NUL byte within the inspected
 * prefix marks the buffer as non-text. This is also exactly the condition
 * under which a strlen-based length would be truncated, so callers must use
 * the real byte length rather than strlen for any reported count.
 */
bool fyut_data_is_binary(const char *data, size_t len)
{
	size_t scan;
	size_t i;

	scan = len < 8192 ? len : 8192;

	for (i = 0; i < scan; i++) {
		if (!data[i])
			return true;
	}
	return false;
}

char *fyut_read_text_file_limited(const char *path, size_t max_bytes, size_t *fullp)
{
	struct fyai_buf buf = {};
	char drain[4096];
	size_t nread, want, total;
	char *msg;
	FILE *fp;

	if (fullp)
		*fullp = 0;

	fp = fopen(path, "rb");
	if (!fp)
		goto err;

	/* Keep the bounded prefix and count all bytes from the stream. */
	total = 0;
	do {
		want = sizeof(drain);
		if (max_bytes && buf.len + want > max_bytes)
			want = max_bytes - buf.len;
		if (!want)
			break;
		if (fyai_buf_reserve(&buf, buf.len + want + 1))
			goto err_close;
		nread = fread(buf.data + buf.len, 1, want, fp);
		buf.len += nread;
		total += nread;
	} while (nread == want);

	while ((nread = fread(drain, 1, sizeof(drain), fp)) > 0)
		total += nread;

	if (ferror(fp))
		goto err_close;

	fclose(fp);

	if (fullp)
		*fullp = total;

	if (fyut_data_is_binary(buf.data, buf.len)) {
		msg = malloc(64);
		if (msg)
			snprintf(msg, 64, "binary file: %zu bytes", total);
		free(buf.data);
		return msg;
	}

	if (fyai_buf_reserve(&buf, buf.len + 1))
		goto err;
	buf.data[buf.len] = '\0';
	return buf.data;

err_close:
	fclose(fp);
err:
	free(buf.data);
	return NULL;
}

char *fyut_read_text_file_window(const char *path, long long offset,
				 long long offset_bytes, long long limit,
				 size_t max_bytes,
				 struct fyut_read_text_info *info)
{
	struct fyut_read_text_info local = {};
	struct fyai_buf buf = {};
	long long lineno, collected;
	char *line = NULL;
	size_t cap = 0;
	size_t take;
	size_t skip;
	size_t line_start;
	ssize_t len;
	char *msg;
	FILE *fp;

	if (offset < 1)
		offset = 1;
	lineno = 0;
	collected = 0;

	fp = fopen(path, "rb");
	if (!fp)
		goto err;

	/* Collect the window and count the complete input in one pass. */
	while ((len = getline(&line, &cap, fp)) > 0) {
		line_start = local.full_bytes;
		lineno++;
		local.full_bytes += (size_t)len;
		if (local.byte_capped)
			continue;
		skip = 0;
		if (offset_bytes >= 0) {
			if ((size_t)offset_bytes >= local.full_bytes)
				continue;
			if ((size_t)offset_bytes > line_start)
				skip = (size_t)offset_bytes - line_start;
		} else if (lineno < offset) {
			continue;
		}
		if (limit > 0 && collected >= limit)
			continue;

		take = (size_t)len - skip;
		if (max_bytes && buf.len + take > max_bytes) {
			take = max_bytes > buf.len ? max_bytes - buf.len : 0;
			local.byte_capped = true;
		}
		if (take) {
			if (fyai_buf_reserve(&buf, buf.len + take + 1))
				goto err_close;
			if (!buf.len)
				local.first_byte = line_start + skip;
			memcpy(buf.data + buf.len, line + skip, take);
			buf.len += take;
			local.next_byte = line_start + skip + take;
			if (!local.first_line)
				local.first_line = lineno;
			local.last_line = lineno;
		}
		if (!local.byte_capped)
			collected++;
	}

	if (ferror(fp))
		goto err_close;
	free(line);
	line = NULL;
	fclose(fp);
	local.total_lines = lineno;

	if (buf.len && fyut_data_is_binary(buf.data, buf.len)) {
		local.binary = true;
		msg = malloc(64);
		if (msg)
			snprintf(msg, 64, "binary file: %zu bytes",
				 local.full_bytes);
		free(buf.data);
		if (info)
			*info = local;
		return msg;
	}

	if (fyai_buf_reserve(&buf, buf.len + 1))
		goto err;
	buf.data[buf.len] = '\0';
	if (info)
		*info = local;
	return buf.data;

err_close:
	fclose(fp);
err:
	free(line);
	free(buf.data);
	return NULL;
}

char *fyut_read_text_file(const char *path)
{
	return fyut_read_text_file_limited(path, 0, NULL);
}

char *fyut_read_file_bytes(const char *path, size_t offset, size_t max,
			   size_t *lenp, size_t *fullp)
{
	struct stat st;
	size_t want, got = 0;
	ssize_t n;
	char *data;
	int fd, err;

	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return NULL;
	if (fstat(fd, &st)) {
		err = errno;
		close(fd);
		errno = err;
		return NULL;
	}
	if (!S_ISREG(st.st_mode)) {
		close(fd);
		errno = EINVAL;
		return NULL;
	}
	want = (size_t)st.st_size > offset ? (size_t)st.st_size - offset : 0;
	if (max && want > max)
		want = max;
	data = malloc(want + 1);
	if (!data) {
		close(fd);
		return NULL;
	}
	while (got < want) {
		n = pread(fd, data + got, want - got, (off_t)(offset + got));
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		got += (size_t)n;
	}
	close(fd);
	data[got] = '\0';
	if (lenp)
		*lenp = got;
	if (fullp)
		*fullp = (size_t)st.st_size;
	return data;
}

int fyut_write_file_bytes(const char *path, const void *data, size_t len)
{
	FILE *fp;
	int err;

	fp = fopen(path, "wb");
	if (!fp)
		return -1;
	if (len && fwrite(data, 1, len, fp) != len) {
		err = errno;
		fclose(fp);
		errno = err;
		return -1;
	}
	return fclose(fp) ? -1 : 0;
}
