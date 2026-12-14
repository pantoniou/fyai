/*
 * fyai_paste_test.c - unit tests for bracketed paste path parsing
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <stdlib.h>
#include <string.h>

#include "fyai_paste.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(paste, escaped_spaces, paste_escaped_spaces)
FYAI_TEST_ENTRY(paste, quotes, paste_quotes)
FYAI_TEST_ENTRY(paste, several, paste_several)
FYAI_TEST_ENTRY(paste, file_uri, paste_file_uri)
FYAI_TEST_ENTRY(paste, not_paths, paste_not_paths)
FYAI_TEST_ENTRY(paste, malformed, paste_malformed)

/* Parse @s into @v and return the path count, or 0 on rejection. */
static size_t paths_of(const char *s, char ***v)
{
	size_t n;

	if (fyai_paste_paths(s, strlen(s), v, &n))
		return 0;
	return n;
}

/* Backslash-escaped spaces (such as rex upload paths) and trailing newline. */
int paste_escaped_spaces(void)
{
	char **v;
	size_t n = paths_of("/home/p/.local/state/rex/uploads/4779/Screenshot\\ "
			    "from\\ 2026-12-14\\ 11-31-39.png", &v);

	FYAI_TCHECK(n == 1);
	FYAI_TCHECK(!strcmp(v[0], "/home/p/.local/state/rex/uploads/4779/"
			    "Screenshot from 2026-12-14 11-31-39.png"));
	fyai_paste_paths_free(v, n);
	/* Ignore trailing whitespace/newline appended by file drops. */
	n = paths_of("/a/b\\ c.png \n", &v);
	FYAI_TCHECK(n == 1 && !strcmp(v[0], "/a/b c.png"));
	fyai_paste_paths_free(v, n);
	return 0;
}

int paste_quotes(void)
{
	char **v;
	size_t n = paths_of("'/a/it'\"'\"'s here.png'", &v);

	FYAI_TCHECK(n == 1 && !strcmp(v[0], "/a/it's here.png"));
	fyai_paste_paths_free(v, n);
	n = paths_of("\"/a/b \\\"c\\\" \\n.png\"", &v);
	FYAI_TCHECK(n == 1 && !strcmp(v[0], "/a/b \"c\" \\n.png"));
	fyai_paste_paths_free(v, n);
	return 0;
}

int paste_several(void)
{
	char **v;
	size_t n = paths_of("/a.png '/b c.png' ~/d.png ./e.png ../f.png", &v);

	FYAI_TCHECK(n == 5);
	FYAI_TCHECK(!strcmp(v[0], "/a.png") && !strcmp(v[1], "/b c.png"));
	FYAI_TCHECK(!strcmp(v[2], "~/d.png") && !strcmp(v[3], "./e.png"));
	FYAI_TCHECK(!strcmp(v[4], "../f.png"));
	fyai_paste_paths_free(v, n);
	return 0;
}

int paste_file_uri(void)
{
	char **v;
	size_t n = paths_of("file:///home/p/a%20b.png", &v);

	FYAI_TCHECK(n == 1 && !strcmp(v[0], "/home/p/a b.png"));
	fyai_paste_paths_free(v, n);
	n = paths_of("file://localhost/tmp/x.png", &v);
	FYAI_TCHECK(n == 1 && !strcmp(v[0], "/tmp/x.png"));
	fyai_paste_paths_free(v, n);
	FYAI_TCHECK(paths_of("file:///a%2.png", &v) == 0);
	FYAI_TCHECK(paths_of("file://host/a.png", &v) == 0);
	return 0;
}

/* Reject pastes containing any non-path word so plain text stays untouched. */
int paste_not_paths(void)
{
	char **v;

	FYAI_TCHECK(paths_of("hello", &v) == 0);
	FYAI_TCHECK(paths_of("see /a.png", &v) == 0);
	FYAI_TCHECK(paths_of("/a.png and more", &v) == 0);
	FYAI_TCHECK(paths_of("a/b.png", &v) == 0);
	FYAI_TCHECK(paths_of("https://x.org/a.png", &v) == 0);
	FYAI_TCHECK(paths_of("", &v) == 0);
	FYAI_TCHECK(paths_of("  \n ", &v) == 0);
	return 0;
}

int paste_malformed(void)
{
	char **v;
	char many[512] = "";
	int i;

	FYAI_TCHECK(paths_of("'/a/b.png", &v) == 0);
	FYAI_TCHECK(paths_of("\"/a/b.png", &v) == 0);
	FYAI_TCHECK(paths_of("/a/b.png\\", &v) == 0);
	FYAI_TCHECK(paths_of("/a/\x01.png", &v) == 0);
	for (i = 0; i <= FYAI_PASTE_PATHS_MAX; i++)
		strcat(many, "/a.png ");
	FYAI_TCHECK(paths_of(many, &v) == 0);
	many[(FYAI_PASTE_PATHS_MAX) * 7] = '\0';
	FYAI_TCHECK(paths_of(many, &v) == FYAI_PASTE_PATHS_MAX);
	fyai_paste_paths_free(v, FYAI_PASTE_PATHS_MAX);
	return 0;
}
