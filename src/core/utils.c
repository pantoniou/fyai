/*
 * utils.c - common fyai generic helpers
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_UNKNOWN

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <ctype.h>
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/syscall.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>

#include <libfymd4c.h>

#include <libfyaml/libfyaml-align.h>

#include "fyai.h"
#include "fyai_auth_util.h"
#include "fyai_diag.h"
#include "fyai_event.h"
#include "fyai_host.h"
#include "fyai_sink.h"
#include "fyai_sandbox.h"
#include "fyai_fsview.h"
#include "fyai_terminal.h"
#include "fyai_terminal_view.h"
#include "fyai_tools.h"
#include "fyai_ui.h"
#include "fyai_uimodel.h"

size_t write_response(void *ptr, size_t size, size_t nmemb, void *userdata)
{
	struct fyai_buf *buf = userdata;
	size_t bytes;

	bytes = size * nmemb;

	if (!bytes)
		return 0;

	if (fyai_buf_reserve(buf, buf->len + bytes + 1))
		return 0;

	memcpy(buf->data + buf->len, ptr, bytes);
	buf->len += bytes;
	buf->data[buf->len] = '\0';

	return bytes;
}

/*
 * Detect binary data the way git does: a NUL byte within the inspected
 * prefix marks the buffer as non-text. This is also exactly the condition
 * under which a strlen-based length would be truncated, so callers must use
 * the real byte length rather than strlen for any reported count.
 */
bool data_is_binary(const char *data, size_t len)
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

size_t fyai_utf8_length(const char *s)
{
	size_t len = 0;

	/* Each byte that is not a continuation byte starts a code point. */
	for (; *s; s++) {
		if (((unsigned char)*s & 0xc0) != 0x80)
			len++;
	}
	return len;
}

size_t fyai_utf8_prefix(const char *s, size_t max)
{
	const char *p;
	size_t len = 0;

	for (p = s; *p; p++)
		if (((unsigned char)*p & 0xc0) != 0x80 && len++ == max)
			break;
	return (size_t)(p - s);
}

long long fyai_rfc3339_time(const char *s)
{
	static const int days[] = {
		31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31,
	};
	int y, mo, d, h, mi, sec, n = 0, zh = 0, zm = 0, last;
	struct tm tm = { 0 };
	char sign;

	if (!s || sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d%n", &y, &mo, &d, &h, &mi,
			 &sec, &n) != 6 || !n)
		return -1;
	s += n;
	if (*s == '.')
		for (s++; isdigit((unsigned char)*s); s++)
			;
	if (*s == 'Z' && !s[1]) {
		sign = '+';
	} else if ((*s == '+' || *s == '-') &&
		   sscanf(s + 1, "%2d:%2d", &zh, &zm) == 2 && strlen(s) == 6) {
		sign = *s;
	} else {
		return -1;
	}
	if (mo < 1 || mo > 12)
		return -1;
	last = days[mo - 1] + (mo == 2 && !(y % 4) && (y % 100 || !(y % 400)));
	if (d < 1 || d > last || h > 23 || mi > 59 || sec > 60)
		return -1;
	tm.tm_year = y - 1900;
	tm.tm_mon = mo - 1;
	tm.tm_mday = d;
	tm.tm_hour = h;
	tm.tm_min = mi;
	tm.tm_sec = sec;
	return (long long)timegm(&tm) -
	       (sign == '+' ? 1 : -1) * (zh * 3600 + zm * 60);
}

ssize_t fyai_utf8_scan(const unsigned char *p, size_t n)
{
	unsigned char lo = 0x80, hi = 0xbf;
	size_t len, i;

	if (p[0] < 0x80)
		return 1;
	if (p[0] >= 0xc2 && p[0] <= 0xdf)
		len = 2;
	else if (p[0] >= 0xe0 && p[0] <= 0xef)
		len = 3;
	else if (p[0] >= 0xf0 && p[0] <= 0xf4)
		len = 4;
	else
		return 0;
	/* The second byte excludes overlong forms, surrogates and > U+10FFFF. */
	if (p[0] == 0xe0)
		lo = 0xa0;
	else if (p[0] == 0xed)
		hi = 0x9f;
	else if (p[0] == 0xf0)
		lo = 0x90;
	else if (p[0] == 0xf4)
		hi = 0x8f;
	for (i = 1; i < len && i < n; i++) {
		if (p[i] < lo || p[i] > hi)
			return 0;
		lo = 0x80;
		hi = 0xbf;
	}
	return n < len ? -1 : (ssize_t)len;
}

bool fyai_utf8_is_c1(const unsigned char *s)
{
	return s[0] == 0xc2 && s[1] >= 0x80 && s[1] <= 0x9f;
}

size_t fyai_utf8_text_len(const unsigned char *s, size_t left)
{
	ssize_t n = fyai_utf8_scan(s, left);

	if (n <= 0)
		return 0;
	if (n == 2 && fyai_utf8_is_c1(s))
		return 0;
	return (size_t)n;
}

bool fyai_char_is_blank(unsigned char c)
{
	return c < 0x20 || c == 0x7f || c == ' ';
}

char *fyai_path_home_link(const char *path, const char *home)
{
	struct dirent *de;
	char *link, *target, *cand, *out = NULL;
	size_t n, best = 0;
	int rc;
	DIR *d;

	if (!path || !home || *home != '/' || !(d = opendir(home)))
		return NULL;
	while ((de = readdir(d))) {
		if (de->d_name[0] == '.' ||
		    asprintf(&link, "%s/%s", home, de->d_name) < 0)
			continue;
		target = de->d_type == DT_LNK || de->d_type == DT_UNKNOWN ?
			 realpath(link, NULL) : NULL;
		free(link);
		if (!target)
			continue;
		n = strlen(target);
		while (n > 1 && target[n - 1] == '/')
			n--;
		if (n > best && !strncmp(path, target, n) &&
		    (!path[n] || path[n] == '/')) {
			rc = asprintf(&cand, "~/%s%s", de->d_name, path + n);
			if (rc >= 0) {
				free(out);
				out = cand;
				best = n;
			}
		}
		free(target);
	}
	closedir(d);
	return out;
}

/* The rest of @path below @dir, "" for @dir itself, or NULL. "/" holds nothing. */
static const char *path_below(const char *path, const char *dir)
{
	size_t n;

	if (!dir || *dir != '/')
		return NULL;
	n = strlen(dir);
	while (n > 1 && dir[n - 1] == '/')
		n--;
	if (n <= 1 || strncmp(path, dir, n) || (path[n] && path[n] != '/'))
		return NULL;
	for (path += n; *path == '/'; path++)
		;
	return path;
}

char *fyai_path_display(const char *path, const char *root, const char *home)
{
	const char *rest;
	char *real, *out = NULL;

	if (!path || *path != '/')
		return NULL;
	rest = path_below(path, root);
	if (!rest && root) {
		real = realpath(root, NULL);
		rest = path_below(path, real);
		free(real);
	}
	if (rest)
		return strdup(*rest ? rest : ".");
	rest = path_below(path, home);
	if (!rest && home) {
		real = realpath(home, NULL);
		rest = path_below(path, real);
		free(real);
	}
	if (!rest)
		return fyai_path_home_link(path, home);
	if (asprintf(&out, "~%s%s", *rest ? "/" : "", rest) < 0)
		return NULL;
	return out;
}

char *fyai_path_next_free(const char *tmpl)
{
	size_t len = strlen(tmpl), end = len, start, width, i;
	unsigned long long n, limit = 1;
	struct stat st;
	char *path, digits[32];

	/* The last run of X is the number; a name with none is used as it is. */
	while (end && tmpl[end - 1] != 'X')
		end--;
	if (!end)
		return strdup(tmpl);
	for (start = end; start && tmpl[start - 1] == 'X'; start--)
		;
	width = end - start;
	if (width > 9)
		width = 9;
	/* A run longer than 9 keeps its leading X: they stay in the name. */
	start = end - width;
	for (i = 0; i < width; i++)
		limit *= 10;
	path = malloc(len + 1);
	if (!path)
		return NULL;
	for (n = 1; n < limit; n++) {
		memcpy(path, tmpl, start);
		/* n < 10^width: the padded number is exactly width digits. */
		snprintf(digits, sizeof(digits), "%0*llu", (int)width, n);
		memcpy(path + start, digits, width);
		memcpy(path + end, tmpl + end, len - end + 1);
		if (lstat(path, &st) && errno == ENOENT)
			return path;
	}
	free(path);
	return NULL;
}

double fyai_monotonic_sec(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

bool data_is_wire_text(const char *data, size_t len)
{
	const unsigned char *p = (const unsigned char *)data;
	ssize_t n;
	size_t i;

	for (i = 0; i < len; i += (size_t)n) {
		n = fyai_utf8_scan(p + i, len - i);
		if (n <= 0)
			return false;
		if (n == 1 && p[i] < 0x20 && p[i] != '\t' && p[i] != '\n' &&
		    p[i] != '\r')
			return false;
		if (n == 1 && p[i] == 0x7f)
			return false;
	}
	return true;
}

fy_generic fyai_bytes_to_generic(struct fy_generic_builder *gb,
				 const char *data, size_t len)
{
	fy_generic value;
	char *copy;

	if (!gb || !data)
		return fy_invalid;

	if (data_is_wire_text(data, len)) {
		copy = malloc(len + 1);
		if (!copy)
			return fy_invalid;
		memcpy(copy, data, len);
		copy[len] = '\0';
		value = fy_mapping(gb, "text", fy_gb_intern_string(gb, copy));
		free(copy);
		return value;
	}

	copy = fyai_base64url_encode((const unsigned char *)data, len);
	if (!copy)
		return fy_invalid;
	value = fy_mapping(gb, "data", fy_gb_intern_string(gb, copy));
	free(copy);
	return value;
}

char *fyai_bytes_from_generic(fy_generic value, size_t *lenp)
{
	fy_generic held;
	const char *text;
	char *out;
	size_t len;

	*lenp = 0;
	held = fy_get(value, "text", fy_invalid);
	if (fy_is_string(held)) {
		text = fy_castp(&held, "");
		len = strlen(text);
		out = malloc(len + 1);
		if (!out)
			return NULL;
		memcpy(out, text, len + 1);
		*lenp = len;
		return out;
	}

	held = fy_get(value, "data", fy_invalid);
	if (!fy_is_string(held))
		return NULL;
	out = (char *)fyai_base64url_decode(fy_castp(&held, ""), lenp);
	return out;
}

int append_header(struct curl_slist **headers, const char *header)
{
	struct curl_slist *next;

	next = curl_slist_append(*headers, header);
	if (!next)
		return -1;

	*headers = next;
	return 0;
}

char *make_header(const char *prefix, const char *value)
{
	size_t len;
	char *header;

	if (!value)
		return NULL;

	len = strlen(prefix) + strlen(value) + 1;
	header = malloc(len);
	if (!header)
		return NULL;

	snprintf(header, len, "%s%s", prefix, value);
	return header;
}

char *join_args(int argc, char **argv)
{
	size_t arg_len;
	size_t len;
	char *out;
	char *p;
	int i;

	len = 0;
	for (i = 0; i < argc; i++)
		len += strlen(argv[i]) + 1;

	out = malloc(len + 1);
	if (!out)
		return NULL;

	p = out;
	for (i = 0; i < argc; i++) {
		arg_len = strlen(argv[i]);
		if (i)
			*p++ = ' ';
		memcpy(p, argv[i], arg_len);
		p += arg_len;
	}
	*p = '\0';

	return out;
}

char *read_text_file_limited(const char *path, size_t max_bytes, size_t *fullp)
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

	if (data_is_binary(buf.data, buf.len)) {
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

void fyai_size_label(char *buf, size_t sz, long long bytes)
{
	if (bytes < 1024)
		snprintf(buf, sz, "%lld B", bytes);
	else if (bytes < 1024 * 1024)
		snprintf(buf, sz, "%lld KiB", (bytes + 512) / 1024);
	else
		snprintf(buf, sz, "%.1f MiB", (double)bytes / (1024.0 * 1024.0));
}

const char *text_next_line(const char *p)
{
	const char *nl = strchr(p, '\n');

	return nl ? nl + 1 : p + strlen(p);
}

long long text_lines(const char *text)
{
	long long n = 0;
	const char *p;

	for (p = text; *p; p++)
		if (*p == '\n')
			n++;
	return n + (p > text && p[-1] != '\n');
}

char *read_text_file_window(const char *path, long long offset,
			    long long offset_bytes, long long limit,
			    size_t max_bytes,
			    struct read_text_info *info)
{
	struct read_text_info local = {};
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

	if (buf.len && data_is_binary(buf.data, buf.len)) {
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

char *read_file_bytes(const char *path, size_t offset, size_t max,
		      size_t *lenp, size_t *fullp)
{
	struct stat st;
	size_t want, got = 0;
	ssize_t n;
	char *data;
	int fd;

	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return NULL;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode)) {
		if (!errno)
			errno = EINVAL;
		close(fd);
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

unsigned char *fyai_hex_decode(const char *text, size_t *lenp)
{
	unsigned char *out;
	size_t n = 0;
	int hi = -1, v;

	if (!text || !lenp)
		return NULL;
	out = malloc(strlen(text) / 2 + 1);
	if (!out)
		return NULL;
	for (; *text; text++) {
		if (*text == ' ' || *text == '\t' || *text == '\r' ||
		    *text == '\n')
			continue;
		if (*text >= '0' && *text <= '9')
			v = *text - '0';
		else if (*text >= 'a' && *text <= 'f')
			v = *text - 'a' + 10;
		else if (*text >= 'A' && *text <= 'F')
			v = *text - 'A' + 10;
		else
			goto err;
		if (hi < 0) {
			hi = v;
			continue;
		}
		out[n++] = (unsigned char)(hi << 4 | v);
		hi = -1;
	}
	if (hi >= 0 || !n)
		goto err;
	out[n] = 0;
	*lenp = n;
	return out;
err:
	free(out);
	return NULL;
}

char *fyai_hexdump(const void *data, size_t len, size_t base)
{
	static const char hex[] = "0123456789abcdef";
	const unsigned char *p = data;
	size_t rows = (len + 15) / 16, r, i, n;
	char *out, *o;

	out = malloc(rows * 80 + 1);
	if (!out)
		return NULL;
	o = out;
	for (r = 0; r < rows; r++) {
		n = len - r * 16 < 16 ? len - r * 16 : 16;
		o += snprintf(o, rows * 80 + 1 - (size_t)(o - out), "%08zx ",
			      base + r * 16);
		for (i = 0; i < 16; i++) {
			if (i == 8)
				*o++ = ' ';
			if (i < n) {
				*o++ = ' ';
				*o++ = hex[p[r * 16 + i] >> 4];
				*o++ = hex[p[r * 16 + i] & 15];
			} else {
				*o++ = ' ';
				*o++ = ' ';
				*o++ = ' ';
			}
		}
		*o++ = ' ';
		*o++ = ' ';
		*o++ = '|';
		for (i = 0; i < n; i++)
			*o++ = p[r * 16 + i] >= 32 && p[r * 16 + i] < 127 ?
			       (char)p[r * 16 + i] : '.';
		*o++ = '|';
		*o++ = '\n';
	}
	*o = '\0';
	return out;
}

char *read_text_file(const char *path)
{
	return read_text_file_limited(path, 0, NULL);
}

int write_text_file(const char *path, const char *content)
{
	FILE *fp = NULL;
	int rc = -1;

	fp = fopen(path, "wb");
	if (!fp)
		goto err_out;

	if (fputs(content, fp) == EOF)
		goto err_out;

	if (fclose(fp))
		goto err_out;

	fp = NULL;

	rc = 0;

out:
	if (fp)
		fclose(fp);
	return rc;
err_out:
	rc = -1;
	goto out;
}

int write_file_bytes(const char *path, const void *data, size_t len)
{
	FILE *fp;

	fp = fopen(path, "wb");
	if (!fp)
		return -1;
	if ((len && fwrite(data, 1, len, fp) != len) || fclose(fp))
		return -1;
	return 0;
}

/* Close the descriptors from @from to @to, both included. */
void fyai_close_fds_range(unsigned int from, unsigned int to)
{
	int saved = errno;
	long max_fd;
	unsigned int fd;

	if (!fyai_host_close_range(from, to)) {
		errno = saved;
		return;
	}
	max_fd = sysconf(_SC_OPEN_MAX);
	if (max_fd < 0)
		max_fd = 1024;
	for (fd = from; fd <= to && fd < (unsigned int)max_fd; fd++)
		close((int)fd);
	errno = saved;
}

void fyai_close_fds_from(int lowfd)
{
	fyai_close_fds_range((unsigned int)lowfd, ~0U);
}

void fyai_close_fds_except(int lowfd, int keepfd)
{
	if (keepfd < lowfd) {
		fyai_close_fds_from(lowfd);
		return;
	}
	if (keepfd > lowfd)
		fyai_close_fds_range((unsigned int)lowfd, (unsigned int)keepfd - 1);
	fyai_close_fds_range((unsigned int)keepfd + 1, ~0U);
}


void emit_generic_to_sink(struct fyai_ctx *ctx, const char *label,
			    fy_generic value, bool pretty)
{
	emit_generic_to_sink_anchored(ctx, label, value, pretty, false);
}

/* Send emitted machine data through the sink without rendering it. */
void emit_generic_to_sink_anchored(struct fyai_ctx *ctx, const char *label,
				     fy_generic value,
				     bool pretty, bool auto_anchor)
{
	enum fy_op_emit_flags flags;
	fy_generic emitted;
	const char *text;
	int rc;

	if (pretty) {
		flags = FYOPEF_DISABLE_DIRECTORY |
			FYOPEF_MODE_YAML_1_2 |
			FYOPEF_STYLE_PRETTY |
			FYOPEF_WIDTH_INF |
			FYOPEF_OUTPUT_COMMENTS |
			FYOPEF_BINARY_BASE64;
	} else {
		flags = FYOPEF_DISABLE_DIRECTORY |
			FYOPEF_MODE_JSON |
			FYOPEF_STYLE_COMPACT |
			FYOPEF_WIDTH_INF;
	}
	if (auto_anchor)
		flags |= FYOPEF_AUTO_ANCHOR;

	if (label) {
		text = fy_sprintfa("\n# %s:\n", label);
		if (text) {
			rc = fyai_sink_write(ctx->out->sink, FYAI_SINK_MACHINE,
					     text, strlen(text));
			fyai_error_check(ctx, !rc, err,
					 "could not write the %s label", label);
		}
	}
	emitted = fy_emit(fyai_ctx_transient_gb(ctx), value, flags, NULL);
	fyai_error_check(ctx, fy_is_string(emitted), err,
			 "could not emit the %s as machine data",
			 label ? label : "value");
	text = fy_castp(&emitted, "");
	rc = fyai_sink_write(ctx->out->sink, FYAI_SINK_MACHINE, text, strlen(text));
	fyai_error_check(ctx, !rc, err, "could not write the %s",
			 label ? label : "value");
err:
	return;
}
const char *emit_request_body(struct fy_generic_builder *gb, fy_generic request)
{
	fy_generic emitted;
	const char *body;

	emitted = fy_emit(gb, request,
		FYOPEF_DISABLE_DIRECTORY |
		FYOPEF_MODE_JSON |
		FYOPEF_STYLE_COMPACT |
		FYOPEF_WIDTH_INF |
		FYOPEF_NO_ENDING_NEWLINE,
		NULL);

	if (fy_is_invalid(emitted))
		return NULL;

	body = fy_castp(&emitted, "");
	if (!*body)
		return NULL;

	return fy_gb_intern_string(gb, body);
}

/* Preserve parser diagnostics on the returned value. */
fy_generic parse_response(struct fy_generic_builder *gb, const char *response)
{
	return parse_json_string(gb, response);
}

/* Format the first collected parser diagnostic without its input address. */
static bool parse_diag_text(fy_generic v, char *buf, size_t size)
{
	fy_generic diag, rec, gmsg, gcontent;
	const char *msg, *content, *excerpt;
	long long line, column;
	size_t len;

	diag = fy_generic_get_diag(v);
	if (!fy_is_valid(diag) || fy_is_null(diag) || !fy_len(diag))
		return false;
	/* The first record is the cause; the rest follow from it. */
	rec = fy_is_sequence(diag) ? fy_get_at(diag, 0) : diag;
	gmsg = fy_get(rec, "message");
	msg = fy_is_string(gmsg) ? fy_castp(&gmsg, "") : "malformed JSON";
	line = fy_get(rec, "line", 0LL);
	column = fy_get(rec, "column", 0LL);
	gcontent = fy_get(rec, "content");
	content = fy_is_string(gcontent) ? fy_castp(&gcontent, "") : "";
	len = strlen(content);
	excerpt = len > 76 ? content + len - 76 : content;
	snprintf(buf, size, "%s at line %lld column %lld%s%s%s", msg, line,
		 column, *excerpt ? ": " : "", len > 76 ? "..." : "",
		 excerpt);
	return true;
}

void parse_diag_report(struct fyai_ctx *ctx, fy_generic v,
		       const char *fallback, const char *what)
{
	char why[512];
	bool have_why;

	have_why = parse_diag_text(v, why, sizeof(why));
	fyai_error(ctx, "%s: %s", what, have_why ? why : fallback);
}

fy_generic fyai_join_strings(struct fy_generic_builder *gb, fy_generic chunks)
{
	struct fy_generic_op_args args = {};

	args.common.items = fy_generic_sequence_get_items(chunks,
							 &args.common.count);
	return fy_generic_op_args(gb, FYGBOPF_JOIN | FYGBOPF_MAP_ITEM_COUNT,
				  fy_value(fy_szstr_empty), &args);
}

/* find out if I'm being traced */
bool self_is_traced(void)
{
	char line[256];
	bool result = false;
	int pid;
	FILE *fp;

	fp = fopen("/proc/self/status", "r");
	if (fp) {
		while (fgets(line, sizeof(line), fp)) {
			if (strncmp(line, "TracerPid:", 10) == 0) {
			    sscanf(line + 10, "%d", &pid);
			    result = pid != 0;
			    break;
			}
		}
		fclose(fp);
	}
	return result;
}

bool self_is_valgrinded(void)
{
	FILE *fp;
	char buf[1024];
	bool result = false;

	fp = fopen("/proc/self/maps", "r");
	if (fp) {
		while (fgets(buf, sizeof(buf), fp)) {
			if (strstr(buf, "vgpreload")) {
				result = true;
				break;
			}
		}
		fclose(fp);
	}
	return result;
}

bool fyai_exec_self_available(void)
{
	return fyai_host_exec_self_available();
}

int fyai_exec_self(const char *const argv[])
{
	return fyai_host_exec_self(argv);
}

/* 0 limit satisfied, 1 not satisfied after reexec, or hard limit, -1 error */
int raise_stack(size_t bytes, char **argv)
{
	size_t aligned_size;
	struct rlimit rl;
	int rc;

	/* if traced or under valgrind, bail; ulimit must be set manually then */
	if (self_is_traced() || self_is_valgrinded())
		return 0;

	/* align to page size */
	aligned_size = fy_size_t_align(bytes, (size_t)sysconf(_SC_PAGESIZE));

	rc = getrlimit(RLIMIT_STACK, &rl);
	if (rc)
		return -1;

	/*
	fprintf(stderr, "stack_req = 0x%zx\n", aligned_size);
	fprintf(stderr, "stack_cur = 0x%zx\n", (size_t)rl.rlim_cur);
	fprintf(stderr, "stack_max = 0x%zx\n", (size_t)rl.rlim_max);
	*/

	/* current limit OK? good to go? */
	if (rl.rlim_cur >= aligned_size)
		return 0;

	/* if we have already raised the limit and it doesn't work bail */
	if (getenv("FYAI_STACK_LIMIT_RAISED"))
		return 1;

	/* we can never satisfy the limit */
	if (rl.rlim_max < aligned_size && rl.rlim_max != RLIM_INFINITY)
		return 1;

	/* change it */
	rl.rlim_cur = aligned_size;
	rc = setrlimit(RLIMIT_STACK, &rl);
	if (rc)
		return -1;

	/* mark that we tried */
	setenv("STACK_LIMIT_RAISED", "1", 1);

	/* and reexec ourselves */
	fyai_exec_self((const char *const *)argv);

	/* should never ever happen */
	perror("execv");
	exit(127);
}

/* Slurp all of stdin into a NUL-terminated malloc'd buffer (for "-" prompts,
 * where stdin may be a non-seekable pipe). Returns NULL on error. */
char *read_all_stdin(void)
{
	return read_stdin_bytes(NULL);
}

char *read_stdin_bytes(size_t *lenp)
{
	size_t cap = 4096, len = 0;
	char *buf = malloc(cap);
	char *grown;
	ssize_t r;

	if (!buf)
		return NULL;
	for (;;) {
		if (len + 1 >= cap) {
			grown = realloc(buf, cap *= 2);

			if (!grown) {
				free(buf);
				return NULL;
			}
			buf = grown;
		}
		r = read(STDIN_FILENO, buf + len, cap - len - 1);
		if (r < 0) {
			free(buf);
			return NULL;
		}
		if (r == 0)
			break;
		len += (size_t)r;
	}
	buf[len] = '\0';
	if (lenp)
		*lenp = len;
	return buf;
}

int str_in_set(const char *v, const char *const *opts)
{
	int i;

	for (i = 0; *opts; opts++, i++)
		if (!strcmp(v, *opts))
			return i;
	return -1;
}

bool is_mode_file(const char *path, int mode)
{
	struct stat st;

	return stat(path, &st) == 0 && S_ISREG(st.st_mode) &&
	       access(path, mode) == 0;
}

bool is_mode_directory(const char *path, int mode)
{
	struct stat st;

	return stat(path, &st) == 0 && S_ISDIR(st.st_mode) &&
	       access(path, mode) == 0;
}

bool is_readable_file(const char *path)
{
	return is_mode_file(path, R_OK);
}

bool is_writable_directory(const char *path)
{
	return is_mode_directory(path, W_OK);
}

/* Collect parser diagnostics on the failed value instead of standard error. */
fy_generic parse_json_string(struct fy_generic_builder *gb, const char *str)
{
	return fy_parse(gb, str,
		FYOPPF_DISABLE_DIRECTORY |
		FYOPPF_INPUT_TYPE_STRING |
		FYOPPF_MODE_JSON |
		FYOPPF_COLLECT_DIAG,
		NULL);
}

fy_generic parse_json_string_size(struct fy_generic_builder *gb,
				  const char *str, size_t len)
{
	const fy_generic_sized_string szstr = {
		.data = str,
		.size = len,
	};

	return fy_parse(gb, szstr,
		FYOPPF_DISABLE_DIRECTORY |
		FYOPPF_INPUT_TYPE_STRING |
		FYOPPF_MODE_JSON |
		FYOPPF_COLLECT_DIAG,
		NULL);
}

const char *emit_json_string(struct fy_generic_builder *gb, fy_generic v)
{
	fy_generic emitted;
	const char *body;

	emitted = fy_emit(gb, v,
		FYOPEF_DISABLE_DIRECTORY |
		FYOPEF_MODE_JSON |
		FYOPEF_STYLE_COMPACT |
		FYOPEF_WIDTH_INF |
		FYOPEF_NO_ENDING_NEWLINE,
		NULL);

	if (fy_is_invalid(emitted))
		return NULL;

	/* intern while `emitted` is still in scope: a short result lives
	 * inline in the generic word itself (see CLAUDE.md on fy_cast) */
	body = fy_castp(&emitted, "");
	return fy_gb_intern_string(gb, body);
}

/*
 * Stack-lifetime verification for out-of-place generics (Linux only).
 *
 * A builder-less scratch generic lives in the stack frame that created it;
 * returning one up the call chain leaves its backing pointer in an exited
 * frame. On a downward-growing stack an exited frame lies strictly below
 * every live local of the surviving callers, so: dead iff the backing
 * pointer is inside the thread stack region and below @live_floor - the
 * caller's stack pointer, captured at the call site by
 * generic_in_dead_stack_frame().
 *
 * Stack bounds come from the [stack] line of /proc/self/maps, cached after
 * the first read and refreshed only when a candidate falls below the cached
 * low bound (the region grows downward). fyai is a single-threaded,
 * one-invocation process, so the main-thread region is the only one that
 * matters.
 */
static uintptr_t fyai_stack_lo, fyai_stack_hi;

static bool fyai_stack_bounds_read(void)
{
	return fyai_host_stack_bounds(&fyai_stack_lo, &fyai_stack_hi);
}

bool generic_ptr_in_dead_stack(fy_generic v, const void *live_floor)
{
	uintptr_t ptr;

	if (fy_is_invalid(v) || fy_generic_is_in_place(v))
		return false;

	if (fy_is_collection(v))
		ptr = (uintptr_t)fy_generic_resolve_collection_ptr(v);
	else
		ptr = (uintptr_t)fy_generic_resolve_ptr(v);
	if (!ptr)
		return false;

	if (!fyai_stack_hi && !fyai_stack_bounds_read())
		return false;

	/*
	 * The stack region grows downward after the bounds were cached; a
	 * candidate below the cached low bound may sit in newly mapped
	 * stack. Re-read the bounds only then - a genuine heap/arena/mmap
	 * pointer stays outside [stack] no matter how often we look.
	 */
	if (ptr < fyai_stack_lo && ptr < fyai_stack_hi)
		(void)fyai_stack_bounds_read();

	return ptr >= fyai_stack_lo && ptr < fyai_stack_hi &&
	       ptr < (uintptr_t)live_floor;
}

int mkdir_private(const char *path)
{
	struct stat st;

	if (!mkdir(path, 0700))
		return 0;
	if (errno != EEXIST || lstat(path, &st) || !S_ISDIR(st.st_mode))
		return -1;
	if ((st.st_mode & 077) && chmod(path, 0700))
		return -1;
	return 0;
}

int hex_nibble(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	return -1;
}

int hex_decode(const char *text, unsigned char *bytes, size_t *count)
{
	size_t length = strlen(text), i;
	int high, low;

	if (length & 1) {
		errno = EINVAL;
		return -1;
	}
	for (i = 0; i < length / 2; i++) {
		high = hex_nibble(text[i * 2]);
		low = hex_nibble(text[i * 2 + 1]);
		if (high < 0 || low < 0) {
			errno = EINVAL;
			return -1;
		}
		bytes[i] = (unsigned char)(high << 4 | low);
	}
	*count = length / 2;
	return 0;
}

int fyai_shell_quote(struct fyai_buf *out, const char *s)
{
	int rc = fyai_buf_append(out, "'");

	for (; !rc && *s; s++)
		rc = *s == '\'' ? fyai_buf_append(out, "'\\''") :
				  fyai_buf_append_data(out, s, 1);
	return rc ? rc : fyai_buf_append(out, "'");
}

/* Parse a positive byte count with an optional binary unit. */
int fyai_parse_byte_size(const char *s, unsigned long long max, unsigned long long *size)
{
	unsigned long long n = 0, digit;
	unsigned int shift = 0;

	if (!s || *s < '1' || *s > '9')
		return -1;
	for (; *s >= '0' && *s <= '9'; s++) {
		digit = (unsigned int)(*s - '0');
		if (digit > max || n > (max - digit) / 10)
			return -1;
		n = n * 10 + digit;
	}
	if (*s) {
		if (s[1])
			return -1;
		switch (*s) {
		case 'k': shift = 10; break;
		case 'M': shift = 20; break;
		case 'G': shift = 30; break;
		case 'T': shift = 40; break;
		default: return -1;
		}
	}
	if (n > (max >> shift))
		return -1;
	*size = n << shift;
	return 0;
}

bool fyai_path_beneath(const char *path, const char *root)
{
	size_t length = strlen(root);

	while (length > 1 && root[length - 1] == '/')
		length--;
	if (length == 1 && root[0] == '/')
		return path[0] == '/';
	return !strncmp(path, root, length) &&
	       (path[length] == '/' || path[length] == '\0');
}

int fyai_kill_group(pid_t pid, int sig)
{
	static const char msg[] = "fyai: refused to signal the process group of pid <= 1\n";
	ssize_t n;

	if (pid <= 1) {
		n = write(STDERR_FILENO, msg, sizeof(msg) - 1);
		(void)n;
		errno = EINVAL;
		return -1;
	}
	return kill(-pid, sig);
}

/* ---- text of a terminal ---- */

/* Return the columns of the longest row of @text. A tab counts as eight. */
size_t fyai_text_width(const char *text)
{
	size_t best = 0, cur = 0, n;
	unsigned int cp;

	while (*text) {
		if (*text == '\n') {
			cur = 0;
			text++;
			continue;
		}
		if (*text == '\t') {
			cur += 8;
			text++;
		} else {
			n = fymd_utf8_decode(text, strlen(text), &cp);
			cur += (size_t)fymd_cp_width(cp);
			text += n ? n : 1;
		}
		if (cur > best)
			best = cur;
	}
	return best;
}

/* Return the columns of the longest row of the strings of @v, at any depth. */
size_t fyai_generic_text_width(fy_generic v)
{
	fy_generic key, item;
	size_t w, best = 0;
	const char *text;

	if (fy_is_string(v)) {
		text = fy_castp(&v, "");
		return fyai_text_width(text);
	}
	if (fy_is_mapping(v)) {
		fy_foreach_key_value(key, item, v) {
			w = fyai_generic_text_width(item);
			if (w > best)
				best = w;
		}
	} else if (fy_is_sequence(v)) {
		fy_foreach(item, v) {
			w = fyai_generic_text_width(item);
			if (w > best)
				best = w;
		}
	}
	return best;
}

/* Return the end of the escape sequence at @s: a CSI, an OSC or two bytes. */
const char *fyai_ansi_end(const char *s)
{
	const char *p = s + 1;

	if (*p == '[') {
		for (p++; *p && !(*p >= 0x40 && *p <= 0x7e); p++)
			;
		return *p ? p + 1 : p;
	}
	if (*p == ']') {
		for (p++; *p; p++) {
			if (*p == '\a')
				return p + 1;
			if (*p == '\033' && p[1] == '\\')
				return p + 2;
		}
		return p;
	}
	return *p ? p + 1 : p;
}

size_t fyai_ansi_text_width(const char *row)
{
	size_t x = 0, end = 0, n, w;
	unsigned int cp;

	while (*row) {
		if (*row == '\033') {
			row = fyai_ansi_end(row);
			continue;
		}
		n = fymd_utf8_decode(row, strlen(row), &cp);
		/* A tab fills to the next stop of eight columns. */
		w = cp == '\t' ? 8 - x % 8 : (size_t)fymd_cp_width(cp);
		x += w;
		if (cp != ' ' && cp != '\t')
			end = x;
		row += n ? n : 1;
	}
	return end;
}

/* Append the columns [@x0, @x0 + @cols) of @row. Keep every escape sequence,
 * so colours that start left of the window still apply in it. */
void fyai_ansi_slice(struct fyai_buf *out, const char *row, size_t x0,
		     size_t cols)
{
	size_t x = 0, n, w, i;
	unsigned int cp;
	const char *end;

	while (*row) {
		if (*row == '\033') {
			end = fyai_ansi_end(row);
			(void)fyai_buf_append_data(out, row, (size_t)(end - row));
			row = end;
			continue;
		}
		n = fymd_utf8_decode(row, strlen(row), &cp);
		if (!n)
			n = 1;
		if (cp == '\t') {
			/* A terminal tab skips cells and leaves their old
			 * content: write the blanks of the stop instead. */
			w = 8 - x % 8;
			for (i = x > x0 ? x : x0; i < x + w && i < x0 + cols; i++)
				(void)fyai_buf_append(out, " ");
			x += w;
			row += n;
			continue;
		}
		w = (size_t)fymd_cp_width(cp);
		if (!w && cp < 0x20) {
			/* Drop a control: the terminal would act on it. */
			row += n;
			continue;
		}
		if (x >= x0 && x + w <= x0 + cols)
			(void)fyai_buf_append_data(out, row, n);
		else if (w && x + w > x0 && x < x0 + cols)
			/* A wide glyph that straddles the edge is a blank. */
			(void)fyai_buf_append(out, " ");
		x += w;
		row += n;
	}
}

void fyai_ansi_strip(struct fyai_buf *out, const char *row)
{
	const char *end;
	size_t start = out->len;

	while (*row) {
		if (*row == '\033') {
			row = fyai_ansi_end(row);
			continue;
		}
		end = row + 1;
		while (*end && *end != '\033')
			end++;
		(void)fyai_buf_append_data(out, row, (size_t)(end - row));
		row = end;
	}
	while (out->len > start && out->data[out->len - 1] == ' ')
		out->len--;
}

/* Return the size of the terminal on standard output: 24 by 80 without one. */
void fyai_term_size(int *rowsp, int *colsp)
{
	struct winsize ws;

	*rowsp = 24;
	*colsp = 80;
	if (!ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) && ws.ws_row && ws.ws_col) {
		*rowsp = ws.ws_row;
		*colsp = ws.ws_col;
	}
}

/*
 * Split @text in place into rows: replace each newline, and a carriage return
 * before it, with a NUL. *@rowsp is a malloc'd array of the row starts and
 * *@nrowsp is its length. Return 0, or -1 when out of memory.
 */
int fyai_text_rows(char *text, char ***rowsp, size_t *nrowsp)
{
	char *c, *nl, **grown, **row = NULL;
	size_t n = 0, cap = 0;

	for (c = text; *c; ) {
		if (n == cap) {
			cap = cap ? cap * 2 : 64;
			grown = realloc(row, cap * sizeof(*grown));
			if (!grown) {
				free(row);
				return -1;
			}
			row = grown;
		}
		row[n++] = c;
		nl = strchr(c, '\n');
		if (!nl)
			break;
		*nl = '\0';
		if (nl > c && nl[-1] == '\r')
			nl[-1] = '\0';
		c = nl + 1;
	}
	*rowsp = row;
	*nrowsp = n;
	return 0;
}
