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

FYAI_TEST_ENTRY(utils, close_fds_except, utils_close_fds_except)
FYAI_TEST_ENTRY(utils, ansi_text, utils_ansi_text)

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

