/*
 * utils.h - fyai utilities
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef UTILS_H
#define UTILS_H

#include <stdbool.h>

#include <curl/curl.h>
#include <libfyaml.h>
#include <libfyaml/libfyaml-util.h>

#include "fyai_buf.h"
#include <libfyaml/libfyaml-generic.h>

#define assert_valid_generic(_v, _msg) \
	({ \
		fy_generic __v = (_v); \
		const char *__msg = (_msg); \
		\
		if (!fy_is_valid(__v)) { \
			if (!__msg) \
				__msg = "internal error or out of memory"; \
			fprintf(stderr, "invalid generic: %s\n", __msg); \
			assert(0); \
			abort(); \
		} \
		assert(!generic_in_dead_stack_frame(__v)); \
		__v; \
	})

/*
 * Detect the classic out-of-place-generic lifetime bug: a builder-less
 * scratch generic (fy_mapping()/fy_sequence()/fy_value() without a gb) lives
 * in the stack frame of the function that created it. If such a generic is
 * *returned*, its backing storage sits in an exited frame - below the
 * caller's frame on a downward-growing stack - and dangles. Release builds
 * often "work" until the stack is reused; ASAN/Debug usually hide it.
 *
 * generic_in_dead_stack_frame(v) evaluates the check at the call site: true
 * when v's backing pointer lands in the thread stack strictly below the
 * caller's stack pointer - i.e. in frames that have already returned. The
 * floor must be the SP, not a named local: scratch generics are
 * alloca-backed, and the calling frame's own live allocas sit below its
 * locals but above its SP. Linux only (stack bounds from /proc/self/maps,
 * main thread); elsewhere always false.
 */
bool generic_ptr_in_dead_stack(fy_generic v, const void *live_floor);

#if defined(__has_builtin)
#if __has_builtin(__builtin_stack_address)
#define generic_in_dead_stack_frame(_v) \
	generic_ptr_in_dead_stack((_v), __builtin_stack_address())
#elif __has_builtin(__builtin_alloca)
/* No __builtin_stack_address (gcc < 14): a fresh one-byte alloca lands
 * within a few words of the caller's SP - below every live local and
 * alloca of this frame, above (to within call-frame overhead) anything
 * in an exited callee frame. Precise enough for a debugging aid. */
#define generic_in_dead_stack_frame(_v) \
	generic_ptr_in_dead_stack((_v), \
		({ char *__fyai_sp = __builtin_alloca(1); \
		   *__fyai_sp = 0; __fyai_sp; }))
#endif
#endif
#ifndef generic_in_dead_stack_frame
#define generic_in_dead_stack_frame(_v) \
	(((void)(_v)), false)
#endif

struct fyai_ctx;

/* utility methods */

bool data_is_binary(const char *data, size_t len);

/* True when JSON can carry @data unchanged as UTF-8 text. */
bool data_is_wire_text(const char *data, size_t len);

/*
 * Scan the UTF-8 character at @p, which has @n >= 1 bytes. Return its length,
 * 0 when the bytes are not a valid character, or -1 when the @n bytes are
 * the start of a valid character that needs more bytes.
 */
ssize_t fyai_utf8_scan(const unsigned char *p, size_t n);

/* Whether the two-byte sequence at @s is a C1 control, U+0080..U+009F. */
bool fyai_utf8_is_c1(const unsigned char *s);

/*
 * Length of the character at @s of @left bytes, or 0 when it is not valid
 * UTF-8 or is a C1 control.
 */
size_t fyai_utf8_text_len(const unsigned char *s, size_t left);

/* Whether the one-byte character @c is a control or a blank. */
bool fyai_char_is_blank(unsigned char c);

/*
 * @path as "~/link/..." when a symbolic link directly in @home leads to a
 * directory that holds it (the longest such link wins), else NULL. A project
 * kept on another disk and linked from the home directory reads that way.
 * The caller owns the result.
 */
char *fyai_path_home_link(const char *path, const char *home);

/*
 * The name that the display gives the absolute @path: relative to @root when
 * it is under it, under "~/" when it is under @home or a link in @home leads
 * to it, else NULL. For display only; the caller owns the result.
 */
char *fyai_path_display(const char *path, const char *root, const char *home);

/*
 * The file for a new numbered name from the template @tmpl: the last run of X
 * becomes the first number, zero padded to its width, that names no file, so
 * "fyai-record-XXX.cast" gives "fyai-record-001.cast". A template with no X
 * is the name. Return NULL when no number is free. The caller frees it.
 */
char *fyai_path_next_free(const char *tmpl);

/* Seconds of the monotonic clock. */
double fyai_monotonic_sec(void);

/* The number of code points of the valid UTF-8 string @s. */
size_t fyai_utf8_length(const char *s);

/* The bytes that the first @max code points of the valid UTF-8 @s take. */
size_t fyai_utf8_prefix(const char *s, size_t max);

/*
 * The epoch seconds of the RFC 3339 time @s, or -1 when @s is not one. A
 * fraction of a second is dropped.
 */
long long fyai_rfc3339_time(const char *s);

struct fy_generic_builder;
/* Carry bytes as plain `text`, or base64 `data` when required. */
fy_generic fyai_bytes_to_generic(struct fy_generic_builder *gb,
				 const char *data, size_t len);
/* Take the bytes back out. The caller frees the result. */
char *fyai_bytes_from_generic(fy_generic value, size_t *lenp);
size_t write_response(void *ptr, size_t size, size_t nmemb, void *userdata);
int append_header(struct curl_slist **headers, const char *header);
char *make_header(const char *prefix, const char *value);
char *join_args(int argc, char **argv);
char *read_text_file(const char *path);
/* The longest size label: "-9223372036854775808 B" and its NUL. */
#define FYAI_SIZE_LABEL_MAX	24
/* "29 B", "96 KiB", "4.0 MiB": a size a person reads, in @buf. */
void fyai_size_label(char *buf, size_t sz, long long bytes);
/* Return the start of the line after @p, or the terminating NUL. */
const char *text_next_line(const char *p);
/* Count lines in @text, including a final line without a trailing newline. */
long long text_lines(const char *text);
/* Read at most @max_bytes bytes. Set @fullp to the complete file size. */
char *read_text_file_limited(const char *path, size_t max_bytes,
			     size_t *fullp);

/* Details about a windowed read. */
struct read_text_info {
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
char *read_text_file_window(const char *path, long long offset,
			    long long offset_bytes, long long limit,
			    size_t max_bytes,
			    struct read_text_info *info);
/*
 * Read up to @max bytes of @path from zero-based @offset. Return them in a
 * malloc'd buffer, with *@lenp the bytes read and *@fullp the file size, or
 * NULL with errno set.
 */
char *read_file_bytes(const char *path, size_t offset, size_t max,
		      size_t *lenp, size_t *fullp);
/*
 * Decode the hex digits of @text, blanks ignored, into a malloc'd buffer of
 * *@lenp bytes. Return NULL for an odd count, another character, or no byte.
 */
unsigned char *fyai_hex_decode(const char *text, size_t *lenp);
/*
 * A hexdump of @len bytes at @data, 16 to a row, as "OFFSET  HEX  |TEXT|".
 * @base is the file offset of @data. Return a malloc'd string or NULL.
 */
char *fyai_hexdump(const void *data, size_t len, size_t base);
int write_text_file(const char *path, const char *content);
/* Write @len bytes, which may hold NUL, to @path. Return 0 or -1 with errno. */
int write_file_bytes(const char *path, const void *data, size_t len);
/* Close the descriptors from @from to @to, both included. */
void fyai_close_fds_range(unsigned int from, unsigned int to);
/* Close every descriptor from @lowfd upward. */
void fyai_close_fds_from(int lowfd);
/* Close descriptors from lowfd, except keepfd. A negative keepfd keeps none. */
void fyai_close_fds_except(int lowfd, int keepfd);

void emit_generic_to_sink(struct fyai_ctx *ctx, const char *label,
			    fy_generic value, bool pretty);
void emit_generic_to_sink_anchored(struct fyai_ctx *ctx, const char *label,
				     fy_generic value,
				     bool pretty, bool auto_anchor);
const char *emit_request_body(struct fy_generic_builder *gb,
			      fy_generic request);
fy_generic parse_response(struct fy_generic_builder *gb, const char *response);
void parse_diag_report(struct fyai_ctx *ctx, fy_generic v,
		       const char *fallback, const char *what);
fy_generic fyai_join_strings(struct fy_generic_builder *gb, fy_generic chunks);

bool self_is_traced(void);
bool self_is_valgrinded(void);
bool fyai_exec_self_available(void);
int fyai_exec_self(const char *const argv[]);
int raise_stack(size_t bytes, char **argv);

char *read_all_stdin(void);
/* The same, and *@lenp is the length: the bytes may hold NUL. */
char *read_stdin_bytes(size_t *lenp);

/* >= 0 index in set, -1 not found */
int str_in_set(const char *v, const char *const *opts);

bool is_mode_file(const char *path, int mode);
bool is_mode_directory(const char *path, int mode);

bool is_readable_file(const char *path);
bool is_writable_file(const char *path);
bool is_writable_directory(const char *path);

fy_generic parse_json_string(struct fy_generic_builder *gb, const char *str);
fy_generic parse_json_string_size(struct fy_generic_builder *gb,
				  const char *str, size_t len);

const char *emit_json_string(struct fy_generic_builder *gb, fy_generic v);

int mkdir_private(const char *path);

/* The value of a lowercase hex digit, or -1. */
int hex_nibble(char c);

/*
 * Decode lowercase hex text into bytes and store the count, which is half the
 * length of the text. Return 0, or -1 with errno set to EINVAL for an odd
 * length or a character that is not a lowercase hex digit.
 */
int hex_decode(const char *text, unsigned char *bytes, size_t *count);

/* Append @s to @out in single quotes, so that a shell reads it as one word. */
int fyai_shell_quote(struct fyai_buf *out, const char *s);
/* Parse a positive byte count with an optional k/M/G/T binary suffix. */
int fyai_parse_byte_size(const char *s, unsigned long long max, unsigned long long *size);

/* True when @path is @root or a path under it. A '/' at the end of @root is ignored. */
bool fyai_path_beneath(const char *path, const char *root);

/*
 * Send @sig to the process group of @pid, as kill(-@pid, @sig) does. Refuse a
 * @pid of 1 or less with EINVAL and a line on standard error: kill(-1)
 * signals every process of the user, and a pid of 1 is what a process in a PID
 * namespace of its own may name itself. Safe after fork().
 */
int fyai_kill_group(pid_t pid, int sig);

/* Return the columns of the longest row of @text. A tab counts as eight. */
size_t fyai_text_width(const char *text);
/* Return the columns of the longest row of the strings of @v, at any depth. */
size_t fyai_generic_text_width(fy_generic v);
/* Return the end of the escape sequence (CSI, OSC or two bytes) at @s. */
const char *fyai_ansi_end(const char *s);
/* Return the columns of @row up to its last glyph that is not a blank. The
 * fill that pads a row to the render width does not count. */
size_t fyai_ansi_text_width(const char *row);
/* Append @row without its escape sequences and without its trailing blanks. */
void fyai_ansi_strip(struct fyai_buf *out, const char *row);
/* Append the columns [@x0, @x0 + @cols) of @row and keep every escape sequence. */
void fyai_ansi_slice(struct fyai_buf *out, const char *row, size_t x0,
		     size_t cols);
/* Return the size of the terminal on standard output: 24 by 80 without one. */
void fyai_term_size(int *rowsp, int *colsp);
/* Split @text in place into rows. *@rowsp is malloc'd. Return 0, or -1 when out of memory. */
int fyai_text_rows(char *text, char ***rowsp, size_t *nrowsp);

#endif
