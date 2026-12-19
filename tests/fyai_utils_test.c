/* SPDX-License-Identifier: MIT */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "fyai_buf.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"
#include "utils.h"

FYAI_TEST_ENTRY(utils, wire_text_utf8, utils_wire_text_utf8)
FYAI_TEST_ENTRY(utils, close_fds_except, utils_close_fds_except)
FYAI_TEST_ENTRY(utils, utf8_length, utils_utf8_length)
FYAI_TEST_ENTRY(utils, shell_quote, utils_shell_quote)
FYAI_TEST_ENTRY(utils, path_beneath, utils_path_beneath)
FYAI_TEST_ENTRY(utils, hexdump_rows, utils_hexdump_rows)
FYAI_TEST_ENTRY(utils, hex_decode, utils_hex_decode)
FYAI_TEST_ENTRY(utils, file_bytes, utils_file_bytes)
FYAI_TEST_ENTRY(utils, kill_group_guard, utils_kill_group_guard)
FYAI_TEST_ENTRY(utils, ansi_text, utils_ansi_text)
FYAI_TEST_ENTRY(utils, text_rows, utils_text_rows)

int utils_wire_text_utf8(void)
{
	static const char valid[] = "plain\n\xe6\x97\xa5 e\xcc\x81";
	static const unsigned char invalid[][4] = {
		{ 0xc0, 0x80 },		/* overlong NUL */
		{ 0xe0, 0x80, 0x80 },	/* overlong three-byte value */
		{ 0xed, 0xa0, 0x80 },	/* UTF-16 surrogate */
		{ 0xf4, 0x90, 0x80, 0x80 }, /* above U+10FFFF */
		{ 0xf5, 0x80, 0x80, 0x80 }, /* invalid lead byte */
	};
	static const size_t lengths[] = { 2, 3, 3, 4, 4 };
	size_t i;

	FYAI_TCHECK(data_is_wire_text(valid, strlen(valid)));
	FYAI_TCHECK(!data_is_wire_text("\033[2J", 4));
	for (i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++)
		FYAI_TCHECK(!data_is_wire_text((const char *)invalid[i],
					       lengths[i]));
	return 0;
}

int utils_close_fds_except(void)
{
	pid_t child;
	int status;

	child = fork();
	FYAI_TCHECK(child >= 0);
	if (!child) {
		int first, keep, last;

		first = open("/dev/null", O_RDONLY);
		if (first < 0)
			_exit(1);
		keep = fcntl(first, F_DUPFD_CLOEXEC, first + 16);
		last = keep >= 0 ? fcntl(first, F_DUPFD_CLOEXEC, keep + 1) : -1;
		if (last < 0)
			_exit(1);
		fyai_close_fds_except(first, keep);
		if (fcntl(first, F_GETFD) >= 0 || fcntl(last, F_GETFD) >= 0 ||
		    fcntl(keep, F_GETFD) < 0 || fcntl(STDERR_FILENO, F_GETFD) < 0)
			_exit(1);
		fyai_close_fds_except(first, -1);
		_exit(fcntl(keep, F_GETFD) < 0 ? 0 : 1);
	}
	while (waitpid(child, &status, 0) < 0) {
		FYAI_TCHECK(errno == EINTR);
	}
	FYAI_TCHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	return 0;
}

int utils_utf8_length(void)
{
	FYAI_TCHECK(fyai_utf8_length("") == 0);
	FYAI_TCHECK(fyai_utf8_length("abc") == 3);
	/* Two, three and four byte sequences count once. */
	FYAI_TCHECK(fyai_utf8_length("\xc3\xa9") == 1);
	FYAI_TCHECK(fyai_utf8_length("a\xe2\x86\x92" "b") == 3);
	FYAI_TCHECK(fyai_utf8_length("\xf0\x9f\x98\x80") == 1);
	return 0;
}

int utils_shell_quote(void)
{
	struct fyai_buf out = { 0 };

	FYAI_TCHECK(!fyai_shell_quote(&out, "it's a $x"));
	FYAI_TCHECK(!strcmp(out.data, "'it'\\''s a $x'"));
	free(out.data);
	return 0;
}

int utils_path_beneath(void)
{
	FYAI_TCHECK(fyai_path_beneath("/a/b", "/a"));
	FYAI_TCHECK(fyai_path_beneath("/a", "/a"));
	FYAI_TCHECK(fyai_path_beneath("/a/b", "/a/"));
	FYAI_TCHECK(fyai_path_beneath("/a/b", "/"));
	FYAI_TCHECK(!fyai_path_beneath("/ab", "/a"));
	FYAI_TCHECK(!fyai_path_beneath("/", "/a"));
	return 0;
}

int utils_hexdump_rows(void)
{
	char *dump;

	dump = fyai_hexdump("AB\x00\xff", 4, 16);
	FYAI_TCHECK(dump);
	FYAI_TCHECK(strstr(dump, "00000010  41 42 00 ff") == dump);
	FYAI_TCHECK(strstr(dump, "|AB..|\n"));
	free(dump);
	/* A second row starts at the next 16 bytes. */
	dump = fyai_hexdump("0123456789abcdefg", 17, 0);
	FYAI_TCHECK(dump && strstr(dump, "\n00000010  67 "));
	free(dump);
	return 0;
}

int utils_hex_decode(void)
{
	unsigned char *b;
	size_t n = 0;

	b = fyai_hex_decode("00 Ff\n41", &n);
	FYAI_TCHECK(b && n == 3 && b[0] == 0 && b[1] == 0xff && b[2] == 0x41);
	free(b);
	FYAI_TCHECK(!fyai_hex_decode("abc", &n));	/* odd count */
	FYAI_TCHECK(!fyai_hex_decode("zz", &n));	/* not hex */
	FYAI_TCHECK(!fyai_hex_decode("  ", &n));	/* no byte */
	return 0;
}

int utils_file_bytes(void)
{
	static const char bytes[] = "a\0b\xff";
	char path[] = "/tmp/fyai-utils-XXXXXX";
	size_t len = 0, full = 0;
	char *data;
	int fd;

	fd = mkstemp(path);
	FYAI_TCHECK(fd >= 0);
	close(fd);
	FYAI_TCHECK(!write_file_bytes(path, bytes, 4));
	data = read_file_bytes(path, 1, 2, &len, &full);
	FYAI_TCHECK(data && len == 2 && full == 4);
	FYAI_TCHECK(data[0] == 0 && data[1] == 'b');
	free(data);
	/* A read past the end returns no byte. */
	data = read_file_bytes(path, 9, 0, &len, &full);
	FYAI_TCHECK(data && !len && full == 4);
	free(data);
	unlink(path);
	return 0;
}

/*
 * A group kill of pid 1 or less is kill(-1): every process of the user. The
 * refused calls send signal 0, so a guard that let one through still harms
 * nothing. A real group gets the signal.
 */
int utils_kill_group_guard(void)
{
	static const pid_t bad[] = { 1, 0, -1, -1234 };
	pid_t child;
	size_t i;
	int status;

	for (i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
		errno = 0;
		FYAI_TCHECK(fyai_kill_group(bad[i], 0) == -1 && errno == EINVAL);
	}
	child = fork();
	FYAI_TCHECK(child >= 0);
	if (!child) {
		(void)setpgid(0, 0);
		pause();
		_exit(0);
	}
	(void)setpgid(child, child);
	FYAI_TCHECK(!fyai_kill_group(child, SIGKILL));
	FYAI_TCHECK(waitpid(child, &status, 0) == child);
	FYAI_TCHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
	printf("ok - fyai_kill_group() refuses a pid of 1 or less\n");
	return 0;
}

/*
 * Widths ignore escape sequences and the blank fill at the end of a row. A
 * slice keeps every escape sequence and cuts only glyphs. A wide glyph that
 * straddles the left edge becomes a blank.
 */
int utils_ansi_text(void)
{
	static const char row[] = "\033[1mab\033[0m\xe6\x97\xa5" "cd  ";
	struct fyai_buf out = { 0 };

	FYAI_TCHECK(fyai_text_width("ab\ncdef\n") == 4);
	FYAI_TCHECK(fyai_text_width("\tx") == 9);
	FYAI_TCHECK(fyai_ansi_text_width(row) == 6);
	FYAI_TCHECK(!strcmp(fyai_ansi_end("\033[1;31mx"), "x"));
	FYAI_TCHECK(!strcmp(fyai_ansi_end("\033]7733;a\007x"), "x"));
	fyai_ansi_slice(&out, row, 1, 3);
	FYAI_TCHECK(strstr(out.data, "\033[1m") && strstr(out.data, "\033[0m"));
	FYAI_TCHECK(strstr(out.data, "b") && !strstr(out.data, "a") &&
		    !strstr(out.data, "d"));
	free(out.data);
	out = (struct fyai_buf){ 0 };
	/* The glyph spans columns 2 and 3: a window that starts at 3 blanks it. */
	fyai_ansi_slice(&out, row, 3, 2);
	FYAI_TCHECK(out.data && strstr(out.data, " c") &&
		    !strstr(out.data, "\xe6"));
	free(out.data);
	/* A tab becomes blanks up to its stop, so a repaint leaves no old cells. */
	out = (struct fyai_buf){ 0 };
	fyai_ansi_slice(&out, "a\tb", 0, 20);
	FYAI_TCHECK(out.data && !strchr(out.data, '\t') &&
		    !strcmp(out.data, "a       b"));
	free(out.data);
	out = (struct fyai_buf){ 0 };
	fyai_ansi_slice(&out, "a\tb", 3, 6);
	FYAI_TCHECK(out.data && !strcmp(out.data, "     b"));
	free(out.data);
	FYAI_TCHECK(fyai_ansi_text_width("a\tb") == 9);
	printf("ok - the ansi text helpers measure and slice a row\n");
	return 0;
}

/* Rows split in place at a newline, and a carriage return before it goes. */
int utils_text_rows(void)
{
	char text[] = "one\r\ntwo\n\nfour";
	char **row = NULL;
	size_t n = 0;

	FYAI_TCHECK(!fyai_text_rows(text, &row, &n));
	FYAI_TCHECK(n == 4);
	FYAI_TCHECK(!strcmp(row[0], "one") && !strcmp(row[1], "two") &&
		    !*row[2] && !strcmp(row[3], "four"));
	free(row);
	printf("ok - fyai_text_rows() splits in place\n");
	return 0;
}
