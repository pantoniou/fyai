/*
 * fyai_text.c - small text helpers
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdlib.h>
#include <string.h>

#include "fyai_text.h"

int fyai_shell_quote(struct fyai_buf *out, const char *s)
{
	int rc = fyai_buf_append(out, "'");

	for (; !rc && *s; s++)
		rc = *s == '\'' ? fyai_buf_append(out, "'\\''") :
				  fyai_buf_append_data(out, s, 1);
	return rc ? rc : fyai_buf_append(out, "'");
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
