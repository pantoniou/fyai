/*
 * fyai_util_api_test.c - every helper of libfyutil and its edges
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

#include "fyai_base64.h"
#include "fyai_file.h"
#include "fyai_hex.h"
#include "fyai_json.h"
#include "fyai_mem.h"
#include "fyai_memfd.h"
#include "fyai_path.h"
#include "fyai_random.h"
#include "fyai_stat.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"
#include "fyai_test_scratch.h"
#include "fyai_text.h"
#include "fyai_transient.h"
#include "fyai_utf8.h"

FYAI_TEST_ENTRY(base64, encode_vectors, util_base64_encode)
FYAI_TEST_ENTRY(base64, round_trip_of_all_bytes, util_base64_round_trip)
FYAI_TEST_ENTRY(base64, decode_rejects, util_base64_rejects)
FYAI_TEST_ENTRY(hex, strict_decode, util_hex_strict)
FYAI_TEST_ENTRY(hex, identifier, util_hex_identifier)
FYAI_TEST_ENTRY(hex, lenient_decode, util_hex_lenient)
FYAI_TEST_ENTRY(hex, dump_layout, util_hex_dump)
FYAI_TEST_ENTRY(json, parse, util_json_parse)
FYAI_TEST_ENTRY(json, emit, util_json_emit)
FYAI_TEST_ENTRY(json, word, util_json_word)
FYAI_TEST_ENTRY(json, pointer, util_json_pointer)
FYAI_TEST_ENTRY(mem, secret_clear, util_mem_clear)
FYAI_TEST_ENTRY(mem, memfd, util_memfd)
FYAI_TEST_ENTRY(path, mkdir_p, util_mkdir_p)
FYAI_TEST_ENTRY(path, beneath_edges, util_beneath)
FYAI_TEST_ENTRY(random, fills_the_buffer, util_random)
FYAI_TEST_ENTRY(text, rows_edges, util_text_rows)
FYAI_TEST_ENTRY(text, quote_is_one_shell_word, util_text_quote)
FYAI_TEST_ENTRY(utf8, scan, util_utf8_scan)
FYAI_TEST_ENTRY(utf8, controls_and_wire_text, util_utf8_text)
FYAI_TEST_ENTRY(file, binary_detection, util_file_binary)
FYAI_TEST_ENTRY(file, text_errors, util_file_text_errors)
FYAI_TEST_ENTRY(file, window_edges, util_file_window)
FYAI_TEST_ENTRY(file, bytes_and_write, util_file_bytes)
FYAI_TEST_ENTRY(stat, times, util_stat_times)
FYAI_TEST_ENTRY(transient, get_and_adopt, util_transient_adopt)

static struct fy_generic_builder *util_builder(void)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fy_generic_builder *gb = fy_generic_builder_create(&cfg);

	FYAI_TCHECK(gb);
	return gb;
}

int util_base64_encode(void)
{
	/* The vectors of RFC 4648, section 10. */
	const struct {
		const char *in, *std, *url;
	} v[] = {
		{ "", "", "" },
		{ "f", "Zg==", "Zg" },
		{ "fo", "Zm8=", "Zm8" },
		{ "foo", "Zm9v", "Zm9v" },
		{ "foobar", "Zm9vYmFy", "Zm9vYmFy" },
		{ "\xfb\xff\xbf", "+/+/", "-_-_" },
	};
	char *s;
	size_t i;

	for (i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		s = fyai_base64_encode((const unsigned char *)v[i].in,
				       strlen(v[i].in));
		FYAI_TCHECK(s && !strcmp(s, v[i].std));
		free(s);
		s = fyai_base64url_encode((const unsigned char *)v[i].in,
					  strlen(v[i].in));
		FYAI_TCHECK(s && !strcmp(s, v[i].url));
		free(s);
	}
	return 0;
}

int util_base64_round_trip(void)
{
	unsigned char in[256], *out;
	size_t i, n, len;
	char *s;

	for (i = 0; i < sizeof(in); i++)
		in[i] = (unsigned char)i;
	for (n = 1; n <= sizeof(in); n++) {
		s = fyai_base64url_encode(in, n);
		FYAI_TCHECK(s);
		out = fyai_base64url_decode(s, &len);
		FYAI_TCHECK(out && len == n && !memcmp(out, in, n) && !out[n]);
		free(out);
		out = fyai_base64_decode(s, &len);
		FYAI_TCHECK(out && len == n && !memcmp(out, in, n) && !out[n]);
		free(out);
		free(s);
		s = fyai_base64_encode(in, n);
		FYAI_TCHECK(s);
		out = fyai_base64_decode(s, &len);
		FYAI_TCHECK(out && len == n && !memcmp(out, in, n));
		free(out);
		free(s);
	}
	/* Empty text is an empty value in the URL form. */
	out = fyai_base64url_decode("", &len);
	FYAI_TCHECK(out && !len && !*out);
	free(out);
	out = fyai_base64_decode(" Zm\t9v\r\n", &len);
	FYAI_TCHECK(out && len == 3 && !strcmp((char *)out, "foo"));
	free(out);
	return 0;
}

int util_base64_rejects(void)
{
	size_t len = 99, big = 1024 * 1024 + 4;
	char *text;

	FYAI_TCHECK(!fyai_base64url_decode(NULL, &len));
	FYAI_TCHECK(!fyai_base64url_decode("Zg", NULL));
	FYAI_TCHECK(!fyai_base64_decode(NULL, &len));
	FYAI_TCHECK(!fyai_base64_decode("Zg", NULL));
	/* The URL form takes no padding and no white space. */
	FYAI_TCHECK(!fyai_base64url_decode("Zg==", &len));
	FYAI_TCHECK(!fyai_base64url_decode("Zm 9", &len));
	FYAI_TCHECK(!fyai_base64url_decode("+/+/", &len));
	FYAI_TCHECK(!fyai_base64_decode("=", &len));
	FYAI_TCHECK(!fyai_base64_decode("A", &len));
	FYAI_TCHECK(!fyai_base64_decode("Zm9v.", &len));
	FYAI_TCHECK(!fyai_base64_decode("Zg==x", &len));
	FYAI_TCHECK(!fyai_base64_decode("Zg=Zg", &len));
	FYAI_TCHECK(len == 99);

	/* Input past the bound of the URL decoder is refused. */
	text = malloc(big + 1);
	FYAI_TCHECK(text);
	memset(text, 'A', big);
	text[big] = '\0';
	FYAI_TCHECK(!fyai_base64url_decode(text, &len));
	free(text);
	return 0;
}

int util_hex_strict(void)
{
	unsigned char b[8];
	size_t n = 99;

	FYAI_TCHECK(fyut_hex_nibble('0') == 0 && fyut_hex_nibble('9') == 9);
	FYAI_TCHECK(fyut_hex_nibble('a') == 10 && fyut_hex_nibble('f') == 15);
	FYAI_TCHECK(fyut_hex_nibble('A') == -1 && fyut_hex_nibble('g') == -1);
	FYAI_TCHECK(fyut_hex_nibble('/') == -1 && fyut_hex_nibble(':') == -1);
	FYAI_TCHECK(fyut_hex_nibble('\0') == -1);

	FYAI_TCHECK(!fyut_hex_decode("00ff10", b, &n));
	FYAI_TCHECK(n == 3 && b[0] == 0 && b[1] == 0xff && b[2] == 0x10);
	FYAI_TCHECK(!fyut_hex_decode("", b, &n) && !n);
	errno = 0;
	FYAI_TCHECK(fyut_hex_decode("abc", b, &n) == -1 && errno == EINVAL);
	errno = 0;
	FYAI_TCHECK(fyut_hex_decode("AB", b, &n) == -1 && errno == EINVAL);
	errno = 0;
	FYAI_TCHECK(fyut_hex_decode("a ", b, &n) == -1 && errno == EINVAL);
	return 0;
}

int util_hex_identifier(void)
{
	FYAI_TCHECK(fyai_hex_id_valid("0a9f", 4));
	FYAI_TCHECK(fyai_hex_id_valid("", 0));
	FYAI_TCHECK(!fyai_hex_id_valid(NULL, 0));
	FYAI_TCHECK(!fyai_hex_id_valid("0a9", 4));
	FYAI_TCHECK(!fyai_hex_id_valid("0a9f0", 4));
	FYAI_TCHECK(!fyai_hex_id_valid("0A9F", 4));
	FYAI_TCHECK(!fyai_hex_id_valid("0a-f", 4));
	return 0;
}

int util_hex_lenient(void)
{
	unsigned char *b;
	size_t n = 0;

	b = fyai_hex_decode("\tAb \r\n c D ", &n);
	FYAI_TCHECK(b && n == 2 && b[0] == 0xab && b[1] == 0xcd && !b[2]);
	free(b);
	FYAI_TCHECK(!fyai_hex_decode(NULL, &n));
	FYAI_TCHECK(!fyai_hex_decode("00", NULL));
	FYAI_TCHECK(!fyai_hex_decode("", &n));
	FYAI_TCHECK(!fyai_hex_decode("0G", &n));
	FYAI_TCHECK(!fyai_hex_decode("0x00", &n));
	return 0;
}

int util_hex_dump(void)
{
	char *d;

	d = fyai_hexdump("", 0, 0);
	FYAI_TCHECK(d && !*d);
	free(d);
	/* A full row, then a padded one: the text column stays aligned. */
	d = fyai_hexdump("ABCDEFGHIJKLMNOP\x1f\x7f ~\x80", 21, 0xab0);
	FYAI_TCHECK(d && !strcmp(d,
		"00000ab0  41 42 43 44 45 46 47 48  49 4a 4b 4c 4d 4e 4f 50  |ABCDEFGHIJKLMNOP|\n"
		"00000ac0  1f 7f 20 7e 80                                    |.. ~.|\n"));
	free(d);
	return 0;
}

int util_json_parse(void)
{
	struct fy_generic_builder *gb = util_builder();
	fy_generic v, s;

	v = fyut_parse_json_string(gb, "{\"a\":[1,true,null,\"x\"]}");
	FYAI_TCHECK(fy_is_mapping(v));
	s = fy_get(v, "a");
	FYAI_TCHECK(fy_is_sequence(s) && fy_len(s) == 4);
	FYAI_TCHECK(fy_get_at(s, 0, 0LL) == 1);
	FYAI_TCHECK(fy_is_null(fy_get_at(s, 2)));
	/* JSON mode: what only YAML accepts fails. */
	FYAI_TCHECK(fy_is_invalid(fyut_parse_json_string(gb, "a: 1")));
	FYAI_TCHECK(fy_is_invalid(fyut_parse_json_string(gb, "{\"a\":")));

	/* The sized form stops at the given length. */
	v = fyut_parse_json_string_size(gb, "[1,2]trailing", 5);
	FYAI_TCHECK(fy_is_sequence(v) && fy_len(v) == 2);
	FYAI_TCHECK(fy_is_invalid(fyut_parse_json_string_size(gb, "[1,2]", 4)));
	fy_generic_builder_destroy(gb);
	return 0;
}

int util_json_emit(void)
{
	struct fy_generic_builder *gb = util_builder();
	static const char want[] =
		"{\"a\": [1, false, null], \"b\": \"l1\\nl2\"}";
	const char *out, *body;
	fy_generic v, back;

	v = fyut_parse_json_string(gb, want);
	FYAI_TCHECK(fy_is_mapping(v));
	out = fyut_emit_json_string(gb, v);
	FYAI_TCHECK(out && !strchr(out, '\n'));
	back = fyut_parse_json_string(gb, out);
	FYAI_TCHECK(fy_equal(back, v));
	body = fyut_emit_request_body(gb, v);
	FYAI_TCHECK(body && !strcmp(body, out));

	/* A short scalar lives inline in its generic. */
	out = fyut_emit_json_string(gb, fy_value(gb, "ab"));
	FYAI_TCHECK(out && !strcmp(out, "\"ab\""));
	out = fyut_emit_request_body(gb, fy_value(gb, 7));
	FYAI_TCHECK(out && !strcmp(out, "7"));

	FYAI_TCHECK(!fyut_emit_json_string(gb, fy_invalid));
	FYAI_TCHECK(!fyut_emit_request_body(gb, fy_invalid));
	fy_generic_builder_destroy(gb);
	return 0;
}

int util_json_word(void)
{
	FYAI_TCHECK(fyai_word_valid("Ab9", 3, ""));
	FYAI_TCHECK(fyai_word_valid("a-b_c", 16, "-_"));
	FYAI_TCHECK(!fyai_word_valid("a-b", 16, ""));
	FYAI_TCHECK(!fyai_word_valid("abcd", 3, ""));
	FYAI_TCHECK(!fyai_word_valid("", 3, ""));
	FYAI_TCHECK(!fyai_word_valid(NULL, 3, ""));
	FYAI_TCHECK(!fyai_word_valid("a b", 8, "-"));
	FYAI_TCHECK(!fyai_word_valid("\xc3\xa9", 8, "-"));
	return 0;
}

int util_json_pointer(void)
{
	struct fy_generic_builder *gb = util_builder();
	const char *const absent[] = {
		"a", "/missing", "/s/2", "/s/x", "/s/1x", "/s/-1", "/s/",
		"/s/0/k", "/n/x", "/o/k/deeper",
	};
	char ptr[300];
	fy_generic doc, v;
	size_t i;

	doc = fyut_parse_json_string(gb,
		"{\"s\":[\"z\",\"y\"],\"o\":{\"k\":3},\"a/b\":1,\"m~n\":2,"
		"\"\":4,\"t~2\":5,\"n\":null}");
	FYAI_TCHECK(fy_is_mapping(doc));

	/* The examples of the forms of RFC 6901. */
	FYAI_TCHECK(fy_equal(fyai_json_pointer(doc, ""), doc));
	v = fyai_json_pointer(doc, "/s/1");
	FYAI_TCHECK(fy_equal(v, "y"));
	FYAI_TCHECK(fy_cast(fyai_json_pointer(doc, "/o/k"), 0LL) == 3);
	FYAI_TCHECK(fy_cast(fyai_json_pointer(doc, "/a~1b"), 0LL) == 1);
	FYAI_TCHECK(fy_cast(fyai_json_pointer(doc, "/m~0n"), 0LL) == 2);
	FYAI_TCHECK(fy_cast(fyai_json_pointer(doc, "/"), 0LL) == 4);
	/* A '~' that starts no escape stays as it is. */
	FYAI_TCHECK(fy_cast(fyai_json_pointer(doc, "/t~2"), 0LL) == 5);
	FYAI_TCHECK(fy_is_null(fyai_json_pointer(doc, "/n")));

	for (i = 0; i < sizeof(absent) / sizeof(absent[0]); i++)
		FYAI_TCHECK(fy_is_invalid(fyai_json_pointer(doc, absent[i])));

	/* An index is digits only, with no leading zero. */
	FYAI_TCHECK(fy_is_invalid(fyai_json_pointer(doc, "/s/+1")));
	FYAI_TCHECK(fy_is_invalid(fyai_json_pointer(doc, "/s/01")));
	FYAI_TCHECK(fy_is_invalid(fyai_json_pointer(doc, "/s/ 1")));

	/* A token that does not fit is absent, not truncated. */
	memset(ptr, 'x', sizeof(ptr));
	ptr[0] = '/';
	ptr[sizeof(ptr) - 1] = '\0';
	FYAI_TCHECK(fy_is_invalid(fyai_json_pointer(doc, ptr)));
	fy_generic_builder_destroy(gb);
	return 0;
}

int util_mem_clear(void)
{
	unsigned char buf[8];
	char *secret;
	size_t len, i;

	memset(buf, 0xaa, sizeof(buf));
	fyai_secret_clear(buf, 0);
	FYAI_TCHECK(buf[0] == 0xaa);
	fyai_secret_clear(buf, 6);
	for (i = 0; i < 6; i++)
		FYAI_TCHECK(!buf[i]);
	FYAI_TCHECK(buf[6] == 0xaa && buf[7] == 0xaa);

	secret = strdup("token");
	len = 5;
	FYAI_TCHECK(secret);
	fyai_secret_clear_and_free(&secret, &len);
	FYAI_TCHECK(!secret && !len);
	len = 3;
	fyai_secret_clear_and_free(&secret, &len);
	FYAI_TCHECK(!secret && !len);
	len = 3;
	fyai_secret_clear_and_free(NULL, &len);
	FYAI_TCHECK(!len);
	fyai_secret_clear_and_free(NULL, NULL);
	return 0;
}

int util_memfd(void)
{
	char name[300], got[4] = "";
	int fd, flags;

	if (!fyai_memfd_available()) {
		errno = 0;
		FYAI_TCHECK(fyai_memfd("x", true) == -1 && errno == ENOSYS);
		return 0;
	}
	fd = fyai_memfd("util-test", true);
	FYAI_TCHECK(fd >= 0);
	flags = fcntl(fd, F_GETFD);
	FYAI_TCHECK(flags >= 0 && (flags & FD_CLOEXEC));
	FYAI_TCHECK(write(fd, "abc", 3) == 3);
	FYAI_TCHECK(pread(fd, got, 3, 0) == 3 && !strcmp(got, "abc"));
	close(fd);

	fd = fyai_memfd("util-test", false);
	FYAI_TCHECK(fd >= 0);
	flags = fcntl(fd, F_GETFD);
	FYAI_TCHECK(flags >= 0 && !(flags & FD_CLOEXEC));
	close(fd);

	/* The system bounds the name. */
	memset(name, 'n', sizeof(name) - 1);
	name[sizeof(name) - 1] = '\0';
	errno = 0;
	FYAI_TCHECK(fyai_memfd(name, true) == -1 && errno == EINVAL);
	return 0;
}

int util_mkdir_p(void)
{
	const char *dir;
	char path[PATH_MAX], longpath[PATH_MAX + 8];
	struct stat st;

	dir = fyai_test_scratch_dir("mkdir-p");
	FYAI_TCHECK(dir && !chdir(dir));

	FYAI_TCHECK(!fyai_mkdir_p("a/b/c"));
	FYAI_TCHECK(!stat("a/b/c", &st) && S_ISDIR(st.st_mode));
	FYAI_TCHECK((st.st_mode & 0077) == 0);
	FYAI_TCHECK(!fyai_mkdir_p("a/b/c"));
	FYAI_TCHECK(!fyai_mkdir_p("a/d/"));
	FYAI_TCHECK(!stat("a/d", &st) && S_ISDIR(st.st_mode));
	fyai_test_path(path, sizeof(path), "%s/abs/e", dir);
	FYAI_TCHECK(!fyai_mkdir_p(path));
	FYAI_TCHECK(!stat("abs/e", &st) && S_ISDIR(st.st_mode));

	FYAI_TCHECK(fyai_mkdir_p("") == -1);
	memset(longpath, 'x', sizeof(longpath) - 1);
	longpath[sizeof(longpath) - 1] = '\0';
	FYAI_TCHECK(fyai_mkdir_p(longpath) == -1);
	/* A file in the middle of the path, and one that cannot be made. */
	FYAI_TCHECK(!fyut_write_file_bytes("file", "x", 1));
	errno = 0;
	FYAI_TCHECK(fyai_mkdir_p("file") == -1 && errno == ENOTDIR);
	FYAI_TCHECK(fyai_mkdir_p("file/sub") == -1);
	FYAI_TCHECK(fyai_mkdir_p("file/sub/more") == -1);
	FYAI_TCHECK(fyai_mkdir_p("/proc/fyai-no-such/dir") == -1);

	FYAI_TCHECK(!rmdir("abs/e") && !rmdir("abs") && !rmdir("a/d"));
	FYAI_TCHECK(!rmdir("a/b/c") && !rmdir("a/b") && !rmdir("a"));
	/* A read of what is not a file says so, whatever errno held. */
	errno = EPERM;
	FYAI_TCHECK(!fyut_read_file_bytes(".", 0, 0, NULL, NULL) &&
		    errno == EINVAL);
	FYAI_TCHECK(!unlink("file"));
	return 0;
}

int util_beneath(void)
{
	FYAI_TCHECK(fyai_path_beneath("/a", "/a///"));
	FYAI_TCHECK(fyai_path_beneath("/", "/"));
	FYAI_TCHECK(fyai_path_beneath("/x", "//"));
	FYAI_TCHECK(!fyai_path_beneath("a", "/"));
	FYAI_TCHECK(fyai_path_beneath("a/b", "a"));
	FYAI_TCHECK(!fyai_path_beneath("/a", "/a/b"));
	return 0;
}

int util_random(void)
{
	unsigned char a[1000], b[1000], guard[4];
	size_t i, zero;

	memset(a, 0, sizeof(a));
	memset(b, 0, sizeof(b));
	fyai_random(a, sizeof(a));
	fyai_random(b, sizeof(b));
	FYAI_TCHECK(memcmp(a, b, sizeof(a)));
	/* More than one getentropy() call: the last block is filled too. */
	for (i = 768, zero = 0; i < sizeof(a); i++)
		zero += !a[i];
	FYAI_TCHECK(zero < 32);
	memset(guard, 0x5a, sizeof(guard));
	fyai_random(guard, 0);
	FYAI_TCHECK(guard[0] == 0x5a);
	return 0;
}

int util_text_rows(void)
{
	char empty[] = "", ends[] = "a\r\nb\n", cr[] = "a\rb\r", many[401];
	char **row = (char **)1;
	size_t n = 9, i;

	FYAI_TCHECK(!fyai_text_rows(empty, &row, &n) && !n && !row);
	FYAI_TCHECK(!fyai_text_rows(ends, &row, &n) && n == 2);
	FYAI_TCHECK(!strcmp(row[0], "a") && !strcmp(row[1], "b"));
	free(row);
	/* A carriage return that ends no line stays. */
	FYAI_TCHECK(!fyai_text_rows(cr, &row, &n) && n == 1);
	FYAI_TCHECK(!strcmp(row[0], "a\rb\r"));
	free(row);
	/* The row array grows past its first size. */
	for (i = 0; i < 200; i++) {
		many[2 * i] = 'x';
		many[2 * i + 1] = '\n';
	}
	many[400] = '\0';
	FYAI_TCHECK(!fyai_text_rows(many, &row, &n) && n == 200);
	FYAI_TCHECK(row[199] == many + 398 && !strcmp(row[199], "x"));
	free(row);
	return 0;
}

int util_text_quote(void)
{
	const char *const word[] = {
		"", "'", "''a''", "a b\nc", "$(exit 3) `x` \\ \"q\" * ; &",
	};
	struct fyai_buf cmd = { 0 };
	char got[128];
	size_t i, n;
	FILE *fp;

	FYAI_TCHECK(!fyai_shell_quote(&cmd, ""));
	FYAI_TCHECK(!strcmp(cmd.data, "''"));
	for (i = 0; i < sizeof(word) / sizeof(word[0]); i++) {
		fyai_buf_clear(&cmd);
		FYAI_TCHECK(!fyai_buf_append(&cmd, "printf '[%s]' "));
		FYAI_TCHECK(!fyai_shell_quote(&cmd, word[i]));
		fp = popen(cmd.data, "r");
		FYAI_TCHECK(fp);
		n = fread(got, 1, sizeof(got) - 1, fp);
		got[n] = '\0';
		FYAI_TCHECK(!pclose(fp));
		FYAI_TCHECK(n == strlen(word[i]) + 2 && got[0] == '[' &&
			    !strncmp(got + 1, word[i], n - 2) &&
			    got[n - 1] == ']');
	}
	fyai_buf_free(&cmd);
	return 0;
}

int util_utf8_scan(void)
{
	const struct {
		const char *s;
		size_t n;
		ssize_t want;
	} v[] = {
		{ "a", 1, 1 }, { "\0", 1, 1 },
		{ "\xc2\x80", 2, 2 }, { "\xdf\xbf", 2, 2 },
		{ "\xe0\xa0\x80", 3, 3 }, { "\xed\x9f\xbf", 3, 3 },
		{ "\xee\x80\x80", 3, 3 }, { "\xf0\x90\x80\x80", 4, 4 },
		{ "\xf4\x8f\xbf\xbf", 4, 4 },
		/* A valid start that needs more bytes. */
		{ "\xc3", 1, -1 }, { "\xe2\x82", 2, -1 },
		{ "\xf0\x9f\x98", 3, -1 },
		/* Never valid. */
		{ "\x80", 1, 0 }, { "\xc1\x80", 2, 0 }, { "\xf5", 1, 0 },
		{ "\xff", 1, 0 }, { "\xc3\x28", 2, 0 },
		{ "\xc3\xc0", 2, 0 }, { "\xe0\x9f\x80", 3, 0 },
		{ "\xed\xa0\x80", 3, 0 }, { "\xf0\x8f\x80\x80", 4, 0 },
		{ "\xf4\x90\x80\x80", 4, 0 }, { "\xe2\x82\x28", 3, 0 },
		{ "\xe0\x80", 2, 0 },
	};
	size_t i;

	for (i = 0; i < sizeof(v) / sizeof(v[0]); i++)
		FYAI_TCHECK(fyai_utf8_scan((const unsigned char *)v[i].s,
					   v[i].n) == v[i].want);
	return 0;
}

int util_utf8_text(void)
{
	const unsigned char *u;

	u = (const unsigned char *)"\xc2\x80";
	FYAI_TCHECK(fyai_utf8_is_c1(u) && !fyai_utf8_text_len(u, 2));
	u = (const unsigned char *)"\xc2\x9f";
	FYAI_TCHECK(fyai_utf8_is_c1(u) && !fyai_utf8_text_len(u, 2));
	u = (const unsigned char *)"\xc2\xa0";
	FYAI_TCHECK(!fyai_utf8_is_c1(u) && fyai_utf8_text_len(u, 2) == 2);
	u = (const unsigned char *)"\xc3\x80";
	FYAI_TCHECK(!fyai_utf8_is_c1(u));
	FYAI_TCHECK(fyai_utf8_text_len((const unsigned char *)"a", 1) == 1);
	FYAI_TCHECK(fyai_utf8_text_len((const unsigned char *)"\xe2\x86\x92",
				       3) == 3);
	FYAI_TCHECK(!fyai_utf8_text_len((const unsigned char *)"\xe2\x86", 2));
	FYAI_TCHECK(!fyai_utf8_text_len((const unsigned char *)"\x80", 1));

	FYAI_TCHECK(fyut_data_is_wire_text("", 0));
	FYAI_TCHECK(fyut_data_is_wire_text("a\tb\r\n", 5));
	FYAI_TCHECK(!fyut_data_is_wire_text("a\0b", 3));
	FYAI_TCHECK(!fyut_data_is_wire_text("\x7f", 1));
	FYAI_TCHECK(!fyut_data_is_wire_text("\x01", 1));
	FYAI_TCHECK(!fyut_data_is_wire_text("ok\xe2\x86", 4));
	return 0;
}

int util_file_binary(void)
{
	char *data = malloc(9000);

	FYAI_TCHECK(data);
	memset(data, 'x', 9000);
	FYAI_TCHECK(!fyut_data_is_binary(data, 9000));
	FYAI_TCHECK(!fyut_data_is_binary(NULL, 0));
	data[8192] = '\0';
	FYAI_TCHECK(!fyut_data_is_binary(data, 9000));
	data[8191] = '\0';
	FYAI_TCHECK(fyut_data_is_binary(data, 9000));
	FYAI_TCHECK(!fyut_data_is_binary(data, 8191));
	free(data);
	return 0;
}

int util_file_text_errors(void)
{
	const char *dir, *empty;
	size_t full = 9;
	char *text;

	dir = fyai_test_scratch_dir("read-errors");
	FYAI_TCHECK(dir);
	empty = fyai_test_scratch_file("read-empty", NULL);
	FYAI_TCHECK(empty);

	errno = 0;
	FYAI_TCHECK(!fyut_read_text_file_limited("/nonexistent/x", 0, &full));
	FYAI_TCHECK(errno == ENOENT && !full);
	FYAI_TCHECK(!fyut_read_text_file("/nonexistent/x"));
	/* A directory opens but does not read. */
	FYAI_TCHECK(!fyut_read_text_file(dir));
	FYAI_TCHECK(!fyut_read_text_file_window(dir, 1, -1, 0, 0, NULL));
	FYAI_TCHECK(!fyut_read_text_file_window("/nonexistent/x", 1, -1, 0, 0,
						NULL));

	text = fyut_read_text_file_limited(empty, 10, &full);
	FYAI_TCHECK(text && !*text && !full);
	free(text);
	text = fyut_read_text_file_limited(empty, 0, NULL);
	FYAI_TCHECK(text && !*text);
	free(text);
	return 0;
}

int util_file_window(void)
{
	struct fyut_read_text_info info;
	const char *path, *bin;
	char *text;

	path = fyai_test_scratch_file("window", NULL);
	FYAI_TCHECK(path);
	FYAI_TCHECK(!fyut_write_file_bytes(path, "aa\r\nbb\ncc", 9));

	/* An offset below one is the first line; no info is needed. */
	text = fyut_read_text_file_window(path, -4, -1, 0, 0, NULL);
	FYAI_TCHECK(text && !strcmp(text, "aa\r\nbb\ncc"));
	free(text);
	/* A last line with no newline is a line. */
	text = fyut_read_text_file_window(path, 3, -1, 0, 0, &info);
	FYAI_TCHECK(text && !strcmp(text, "cc") && info.total_lines == 3);
	FYAI_TCHECK(info.first_line == 3 && info.last_line == 3);
	FYAI_TCHECK(info.first_byte == 7 && info.next_byte == 9);
	FYAI_TCHECK(info.full_bytes == 9 && !info.byte_capped && !info.binary);
	free(text);
	/* The byte offset wins over the line, and takes the line limit. */
	text = fyut_read_text_file_window(path, 3, 1, 1, 0, &info);
	FYAI_TCHECK(text && !strcmp(text, "a\r\n"));
	FYAI_TCHECK(info.first_line == 1 && info.last_line == 1);
	free(text);
	text = fyut_read_text_file_window(path, 1, 4, 0, 0, &info);
	FYAI_TCHECK(text && !strcmp(text, "bb\ncc") && info.first_line == 2);
	free(text);
	text = fyut_read_text_file_window(path, 1, 100, 0, 0, &info);
	FYAI_TCHECK(text && !*text && !info.first_line);
	free(text);
	/* A bound that falls at the end of a line stops before the next. */
	text = fyut_read_text_file_window(path, 1, -1, 0, 4, &info);
	FYAI_TCHECK(text && !strcmp(text, "aa\r\n") && info.byte_capped);
	FYAI_TCHECK(info.last_line == 1 && info.next_byte == 4);
	FYAI_TCHECK(info.total_lines == 3 && info.full_bytes == 9);
	free(text);
	/* A bound equal to the file does not cap it. */
	text = fyut_read_text_file_window(path, 1, -1, 0, 9, &info);
	FYAI_TCHECK(text && strlen(text) == 9 && !info.byte_capped);
	free(text);

	bin = fyai_test_scratch_file("window-bin", NULL);
	FYAI_TCHECK(bin && !fyut_write_file_bytes(bin, "a\0b\n", 4));
	text = fyut_read_text_file_window(bin, 1, -1, 0, 0, &info);
	FYAI_TCHECK(text && !strcmp(text, "binary file: 4 bytes"));
	FYAI_TCHECK(info.binary && info.full_bytes == 4 &&
		    info.total_lines == 1);
	free(text);
	text = fyut_read_text_file_window(bin, 1, -1, 0, 0, NULL);
	FYAI_TCHECK(text && !strcmp(text, "binary file: 4 bytes"));
	free(text);
	return 0;
}

int util_file_bytes(void)
{
	const char *path, *dir;
	size_t len = 9, full = 9;
	char *data;

	path = fyai_test_scratch_file("bytes", NULL);
	dir = fyai_test_scratch_dir("bytes-dir");
	FYAI_TCHECK(path && dir);

	FYAI_TCHECK(!fyut_write_file_bytes(path, "012\0" "456", 7));
	data = fyut_read_file_bytes(path, 0, 0, &len, &full);
	FYAI_TCHECK(data && len == 7 && full == 7 &&
		    !memcmp(data, "012\0" "456", 8));
	free(data);
	data = fyut_read_file_bytes(path, 5, 100, NULL, NULL);
	FYAI_TCHECK(data && !strcmp(data, "56"));
	free(data);
	/* A write replaces; no byte makes an empty file. */
	FYAI_TCHECK(!fyut_write_file_bytes(path, NULL, 0));
	data = fyut_read_file_bytes(path, 0, 0, &len, &full);
	FYAI_TCHECK(data && !len && !full);
	free(data);

	errno = 0;
	FYAI_TCHECK(!fyut_read_file_bytes("/nonexistent/x", 0, 0, &len, &full));
	FYAI_TCHECK(errno == ENOENT);
	errno = 0;
	FYAI_TCHECK(!fyut_read_file_bytes(dir, 0, 0, &len, &full));
	FYAI_TCHECK(errno == EINVAL);
	errno = 0;
	FYAI_TCHECK(fyut_write_file_bytes("/nonexistent/x", "a", 1) == -1);
	FYAI_TCHECK(errno == ENOENT);
	if (!access("/dev/full", W_OK)) {
		errno = 0;
		FYAI_TCHECK(fyut_write_file_bytes("/dev/full", "a", 1) == -1);
		FYAI_TCHECK(errno == ENOSPC);
	}
	return 0;
}

int util_stat_times(void)
{
	const struct timespec set[2] = { { 1000, 5 }, { 2000, 7 } };
	const char *path;
	struct stat st;

	path = fyai_test_scratch_file("stat", NULL);
	FYAI_TCHECK(path);
	FYAI_TCHECK(!utimensat(AT_FDCWD, path, set, 0));
	FYAI_TCHECK(!stat(path, &st));
	FYAI_TCHECK(fyai_st_mtime(&st).tv_sec == 2000);
	/* The change time is the time of the utimensat(), not a set one. */
	FYAI_TCHECK(fyai_st_ctime(&st).tv_sec > 2000);
	return 0;
}

int util_transient_adopt(void)
{
	struct fy_generic_builder *gb;
	struct fyai_transient t;
	fy_generic v;

	memset(&t, 0xa5, sizeof(t));
	fyai_transient_init(&t);
	FYAI_TCHECK(!t.gb && !t.allocator && !t.parent_gb && !t.on_release &&
		    !t.autorelease);
	/* With no parent slot the builder stands alone. */
	gb = fyai_transient_get(&t);
	FYAI_TCHECK(gb && t.gb == gb && t.autorelease);
	v = fy_value(gb, "a value that does not fit in the word");
	FYAI_TCHECK(fy_equal(v, "a value that does not fit in the word"));
	FYAI_TCHECK(fyai_transient_get(&t) == gb && t.autorelease);
	/* An owner adopts it, so the idle loop must not release it. */
	FYAI_TCHECK(!fyai_transient_setup(&t));
	FYAI_TCHECK(t.gb == gb && !t.autorelease);
	fyai_transient_cleanup(&t);
	fyai_transient_cleanup(&t);
	FYAI_TCHECK(!t.gb && !t.allocator);
	return 0;
}
