/*
 * fyai_diff_api_test.c - the forms of the unified diff and of its counts
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

#include "fyai_diff.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(diff, context_widths, diff_context_widths)
FYAI_TEST_ENTRY(diff, line_feeds, diff_line_feeds)
FYAI_TEST_ENTRY(diff, minimal_script, diff_minimal)
FYAI_TEST_ENTRY(diff, stat_git_names, diff_stat_git_names)
FYAI_TEST_ENTRY(diff, stat_hunk_rows, diff_stat_hunk_rows)
FYAI_TEST_ENTRY(diff, stat_headers, diff_stat_headers)

static void expect_diff(const char *a, size_t alen, const char *b, size_t blen,
			unsigned int context, const char *want)
{
	char *out = NULL;

	FYAI_TCHECK(!fyai_diff_unified(a, alen, b, blen, "old", "new",
				       context, &out));
	if (strcmp(out, want))
		fprintf(stderr, "--- want\n%s--- got\n%s", want, out);
	FYAI_TCHECK(!strcmp(out, want));
	free(out);
}

#define EXPECT(_a, _b, _context, _want) \
	expect_diff((_a), strlen(_a), (_b), strlen(_b), (_context), (_want))

/* The expected texts are what GNU diff -U writes for the same input. */
int diff_context_widths(void)
{
	static const char a[] = "1\n2\n3\n4\n5\n6\n7\n8\n9\n";
	static const char b[] = "1\n2\nX\n4\n5\n6\nY\n8\n9\n";

	EXPECT(a, b, 0,
	       "--- old\n+++ new\n@@ -3 +3 @@\n-3\n+X\n@@ -7 +7 @@\n-7\n+Y\n");
	/* A gap of three rows joins at two rows of context, not at one. */
	EXPECT(a, b, 1,
	       "--- old\n+++ new\n@@ -2,3 +2,3 @@\n 2\n-3\n+X\n 4\n"
	       "@@ -6,3 +6,3 @@\n 6\n-7\n+Y\n 8\n");
	EXPECT(a, b, 2,
	       "--- old\n+++ new\n@@ -1,9 +1,9 @@\n 1\n 2\n-3\n+X\n 4\n 5\n"
	       " 6\n-7\n+Y\n 8\n 9\n");
	EXPECT(a, b, 100,
	       "--- old\n+++ new\n@@ -1,9 +1,9 @@\n 1\n 2\n-3\n+X\n 4\n 5\n"
	       " 6\n-7\n+Y\n 8\n 9\n");
	/* A side with no line names the line before it. */
	EXPECT("1\n2\n", "1\nnew\n2\n", 0,
	       "--- old\n+++ new\n@@ -1,0 +2 @@\n+new\n");
	EXPECT("1\n2\n3\n", "1\n3\n", 0,
	       "--- old\n+++ new\n@@ -2 +1,0 @@\n-2\n");
	EXPECT("a\nb\n", "", 3,
	       "--- old\n+++ new\n@@ -1,2 +0,0 @@\n-a\n-b\n");
	return 0;
}

int diff_line_feeds(void)
{
	EXPECT("a\n", "a", 3,
	       "--- old\n+++ new\n@@ -1 +1 @@\n-a\n+a\n"
	       "\\ No newline at end of file\n");
	EXPECT("a\nx", "b\nx", 3,
	       "--- old\n+++ new\n@@ -1,2 +1,2 @@\n-a\n+b\n x\n"
	       "\\ No newline at end of file\n");
	EXPECT("\n\n", "\n", 0, "--- old\n+++ new\n@@ -2 +1,0 @@\n-\n");
	/* Lengths, not NULs, end the texts. */
	expect_diff("a\0b\nc\n", 6, "a\0b\nc\n", 6, 3, "");
	expect_diff("xyz", 1, "x", 1, 3, "");
	return 0;
}

int diff_minimal(void)
{
	/* The example of the paper of Myers: five edits. */
	static const char a[] = "a\nb\nc\na\nb\nb\na\n";
	static const char b[] = "c\nb\na\nb\na\nc\n";
	size_t minus = 0, plus = 0;
	char *out, *p;

	FYAI_TCHECK(!fyai_diff_unified(a, strlen(a), b, strlen(b), "a", "b",
				       3, &out));
	p = strstr(out, "@@");
	FYAI_TCHECK(p);
	for (; (p = strchr(p, '\n')) && p[1]; p++) {
		minus += p[1] == '-';
		plus += p[1] == '+';
	}
	FYAI_TCHECK(minus == 3 && plus == 2);
	free(out);
	return 0;
}

static struct fy_generic_builder *stat_builder(void)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fy_generic_builder *gb = fy_generic_builder_create(&cfg);

	FYAI_TCHECK(gb);
	return gb;
}

static void expect_row(fy_generic rows, size_t i, const char *path,
		       long long added, long long removed, bool binary)
{
	fy_generic row = fy_get_at(rows, i);
	fy_generic gpath = fy_get(row, "path", fy_invalid);
	const char *got = fy_castp(&gpath, "");

	if (strcmp(got, path))
		fprintf(stderr, "row %zu: path '%s', want '%s'\n", i, got,
			path);
	FYAI_TCHECK(!strcmp(got, path));
	FYAI_TCHECK(fy_get(row, "added", -1LL) == added);
	FYAI_TCHECK(fy_get(row, "removed", -1LL) == removed);
	/* The default is the other value, to tell a missing field. */
	FYAI_TCHECK(fy_get(row, "binary", (bool)!binary) == binary);
}

static fy_generic stat_of(struct fy_generic_builder *gb, const char *diff)
{
	fy_generic rows;

	FYAI_TCHECK(!fyai_diff_stat(gb, diff, strlen(diff), &rows));
	FYAI_TCHECK(fy_is_sequence(rows));
	return rows;
}

int diff_stat_git_names(void)
{
	struct fy_generic_builder *gb = stat_builder();
	fy_generic rows;

	/* A name that holds " b/" is split in the middle. */
	rows = stat_of(gb, "diff --git a/x b/y b/x b/y\n");
	FYAI_TCHECK(fy_len(rows) == 1);
	expect_row(rows, 0, "x b/y", 0, 0, false);
	/* A rename with an edit takes the new name. */
	rows = stat_of(gb,
		"diff --git a/old.c b/newer.c\n"
		"similarity index 90%\n"
		"rename from old.c\nrename to newer.c\n"
		"--- a/old.c\n+++ b/newer.c\n@@ -1 +1 @@\n-a\n+b\n");
	FYAI_TCHECK(fy_len(rows) == 1);
	expect_row(rows, 0, "newer.c", 1, 1, false);
	/* A rename or a copy with no edit has no header rows. */
	rows = stat_of(gb,
		"diff --git a/old.c b/newer.c\n"
		"rename from old.c\nrename to newer.c\n"
		"diff --git a/s.c b/t.c\n"
		"copy from s.c\ncopy to t.c\n");
	FYAI_TCHECK(fy_len(rows) == 2);
	expect_row(rows, 0, "newer.c", 0, 0, false);
	expect_row(rows, 1, "t.c", 0, 0, false);
	/* A binary file without a git row does not mark the file before it. */
	rows = stat_of(gb,
		"--- f\n+++ f\n@@ -1 +1 @@\n-a\n+b\n"
		"Binary files a.bin and b.bin differ\n"
		"Binary files c.bin and /dev/null differ\n");
	FYAI_TCHECK(fy_len(rows) == 3);
	expect_row(rows, 0, "f", 1, 1, false);
	expect_row(rows, 1, "b.bin", 0, 0, true);
	expect_row(rows, 2, "c.bin", 0, 0, true);
	/* A git row with no a/ keeps the rest as the name. */
	rows = stat_of(gb, "diff --git left right\n"
			   "diff --git a/only\n");
	FYAI_TCHECK(fy_len(rows) == 2);
	expect_row(rows, 0, "left right", 0, 0, false);
	expect_row(rows, 1, "only", 0, 0, false);
	/* A binary patch of git. */
	rows = stat_of(gb,
		"diff --git a/i.bin b/i.bin\nindex 1..2 100644\n"
		"GIT binary patch\nliteral 3\nKc$^FH\n\n");
	FYAI_TCHECK(fy_len(rows) == 1);
	expect_row(rows, 0, "i.bin", 0, 0, true);
	fy_generic_builder_destroy(gb);
	return 0;
}

int diff_stat_hunk_rows(void)
{
	struct fy_generic_builder *gb = stat_builder();
	fy_generic rows;

	/*
	 * The lengths of the header end the hunk: rows that look like headers
	 * are counted inside it, and rows after it are not counted.
	 */
	rows = stat_of(gb,
		"--- f\n+++ f\n@@ -1,2 +1,2 @@\n--- x\n+++ y\n\n"
		"+not counted\n-not counted\n");
	FYAI_TCHECK(fy_len(rows) == 1);
	expect_row(rows, 0, "f", 1, 1, false);
	/* No space after the old range, or no new range: no hunk rows. */
	rows = stat_of(gb, "--- f\n+++ f\n@@ -1,2 @@\n+a\n@@ \n-b\n");
	FYAI_TCHECK(fy_len(rows) == 1);
	expect_row(rows, 0, "f", 0, 0, false);
	/* A patch with a bare hunk has one row with no name. */
	rows = stat_of(gb, "@@ -1 +1 @@\n-a\n+b");
	FYAI_TCHECK(fy_len(rows) == 1);
	expect_row(rows, 0, "", 1, 1, false);
	/* A hunk that the text cuts short keeps what it had. */
	rows = stat_of(gb, "--- f\n+++ f\n@@ -1,9 +1,9 @@\n+a\n");
	expect_row(rows, 0, "f", 1, 0, false);
	fy_generic_builder_destroy(gb);
	return 0;
}

int diff_stat_headers(void)
{
	struct fy_generic_builder *gb = stat_builder();
	char many[1200];
	size_t i, at = 0;
	fy_generic rows;

	/* A new side with no old row. */
	rows = stat_of(gb, "+++ alone\n@@ -0,0 +1 @@\n+a\n");
	FYAI_TCHECK(fy_len(rows) == 1);
	expect_row(rows, 0, "alone", 1, 0, false);
	/* A plain diff keeps a "b/" prefix, and drops what follows a tab. */
	rows = stat_of(gb, "--- a/p\t1970\n+++ b/p\t1970\n");
	expect_row(rows, 0, "b/p", 0, 0, false);
	/* A deleted file keeps its old name. */
	rows = stat_of(gb, "--- gone\n+++ /dev/null\n@@ -1 +0,0 @@\n-a\n");
	expect_row(rows, 0, "gone", 0, 1, false);
	/* Text that is no diff has no row. */
	rows = stat_of(gb, "hello\nworld\n");
	FYAI_TCHECK(!fy_len(rows));
	/* More files than the first size of the row array. */
	for (i = 0; i < 40; i++)
		at += (size_t)snprintf(many + at, sizeof(many) - at,
				       "diff --git a/f%zu b/f%zu\n", i, i);
	rows = stat_of(gb, many);
	FYAI_TCHECK(fy_len(rows) == 40);
	expect_row(rows, 39, "f39", 0, 0, false);
	fy_generic_builder_destroy(gb);
	return 0;
}
