/*
 * fyai_patch_api_test.c - each form of a patch and each of its errors
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "fyai_patch.h"
#include "fyai_file.h"
#include "libfydiag.h"

#include "fyai_test.h"
#include "fyai_test_registry.h"
#include "fyai_test_scratch.h"

FYAI_TEST_ENTRY(patch, envelope_errors, patch_envelope_errors)
FYAI_TEST_ENTRY(patch, envelope_forms, patch_envelope_forms)
FYAI_TEST_ENTRY(patch, fuzzy_matching, patch_fuzzy)
FYAI_TEST_ENTRY(patch, unified_errors, patch_unified_errors)
FYAI_TEST_ENTRY(patch, unified_forms, patch_unified_forms)
FYAI_TEST_ENTRY(patch, write_failures, patch_write_failures)
FYAI_TEST_ENTRY(patch, detect_unified, patch_detect)
FYAI_TEST_ENTRY(patch, convert_forms, patch_convert_forms)
FYAI_TEST_ENTRY(patch, convert_refusals, patch_convert_refusals)
FYAI_TEST_ENTRY(patch, raises_its_cause, patch_cause)
FYAI_TEST_ENTRY(patch, parent_directories, patch_parents)
FYAI_TEST_ENTRY(patch, dashes_in_a_hunk, patch_dash_rows)
FYAI_TEST_ENTRY(patch, file_named_twice, patch_named_twice)

#define BEGIN	"*** Begin Patch\n"
#define END	"*** End Patch\n"

/* Work in a new scratch directory. */
static void enter_scratch(const char *tag)
{
	const char *dir = fyai_test_scratch_dir(tag);

	FYAI_TCHECK(dir && !chdir(dir));
}

static void put(const char *path, const char *content)
{
	FYAI_TCHECK(!fyut_write_file_bytes(path, content, strlen(content)));
}

static void expect_file(const char *path, const char *want)
{
	char *got = fyut_read_text_file(path);

	FYAI_TCHECK(got);
	if (strcmp(got, want))
		fprintf(stderr, "%s:\n--- want\n%s--- got\n%s", path, want,
			got);
	FYAI_TCHECK(!strcmp(got, want));
	free(got);
}

/* Apply @patch; its result must start with @want. */
static void apply(const char *patch, const char *want)
{
	char *got = fyai_apply_patch_text(patch);

	FYAI_TCHECK(got);
	if (strncmp(got, want, strlen(want)))
		fprintf(stderr, "patch:\n%s=> %s\nwant %s\n", patch, got, want);
	FYAI_TCHECK(!strncmp(got, want, strlen(want)));
	free(got);
}

static void absent(const char *path)
{
	FYAI_TCHECK(access(path, F_OK));
}

int patch_envelope_errors(void)
{
	const struct {
		const char *patch, *want;
	} v[] = {
		{ "", "tool error: patch must start with *** Begin Patch" },
		{ "hello\n", "tool error: patch must start with *** Begin Patch" },
		{ BEGIN, "tool error: patch missing *** End Patch" },
		{ BEGIN "nonsense\n" END, "tool error: expected file operation" },
		{ BEGIN "*** Add File: ../x\n+a\n" END,
		  "tool error: invalid patch path" },
		{ BEGIN "*** Add File: a//b\n+a\n" END,
		  "tool error: invalid patch path" },
		{ BEGIN "*** Add File: a/..\n+a\n" END,
		  "tool error: invalid patch path" },
		{ BEGIN "*** Add File: /nonexistent-dir/x\n+a\n" END,
		  "tool error: invalid patch path" },
		{ BEGIN "*** Add File: /\n+a\n" END,
		  "tool error: invalid patch path" },
		{ BEGIN "*** Delete File: ../x\n" END,
		  "tool error: invalid patch path" },
		{ BEGIN "*** Update File: ../x\n@@\n a\n" END,
		  "tool error: invalid patch path" },
		{ BEGIN "*** Update File: f\n*** Move to: ../g\n@@\n a\n" END,
		  "tool error: invalid patch path" },
		{ BEGIN "*** Add File: n\nno plus\n" END,
		  "tool error: malformed add file" },
		{ BEGIN "*** Add File: n\n+a\n\n" END,
		  "tool error: malformed add file" },
		{ BEGIN "*** Delete File: missing\n" END,
		  "tool error: delete missing: No such file or directory" },
		{ BEGIN "*** Update File: missing\n@@\n a\n" END,
		  "tool error: read missing: No such file or directory" },
		{ BEGIN "*** Update File: f\n@@\nbad row\n" END,
		  "tool error: malformed update hunk" },
		{ BEGIN "*** Update File: f\n@@\n\n" END,
		  "tool error: malformed update hunk" },
		{ BEGIN "*** Update File: f\n@@\n one\n",
		  "tool error: malformed update hunk" },
		{ BEGIN "*** Update File: f\n" END,
		  "tool error: empty update hunk" },
		{ BEGIN "*** Update File: f\n@@ nowhere\n+a\n" END,
		  "tool error: context 'nowhere' not found" },
		{ BEGIN "*** Update File: f\n@@\n-zzz\n" END,
		  "tool error: hunk context not found" },
		/* More old lines than the file holds. */
		{ BEGIN "*** Update File: f\n@@\n one\n two\n three\n" END,
		  "tool error: hunk context not found" },
	};
	size_t i;

	enter_scratch("patch-env-err");
	put("f", "one\ntwo\n");
	for (i = 0; i < sizeof(v) / sizeof(v[0]); i++)
		apply(v[i].patch, v[i].want);
	expect_file("f", "one\ntwo\n");
	absent("n");

	/* A later failure leaves the earlier operations unapplied. */
	apply(BEGIN "*** Add File: n\n+a\n*** Delete File: missing\n" END,
	      "tool error: delete missing");
	absent("n");
	return 0;
}

int patch_envelope_forms(void)
{
	enter_scratch("patch-env-forms");

	/* White space around each marker, CRLF rows, a singular count. */
	apply("  *** Begin Patch  \r\n\t*** Add File: c  \r\n+a\r\n"
	      "*** End Patch \r\n", "ok: 1 file changed");
	expect_file("c", "a\n");
	/* An added file can be empty. */
	apply(BEGIN "*** Add File: empty\n" END, "ok: 1 file changed");
	expect_file("empty", "");
	apply(BEGIN END, "ok: 0 files changed");
	/* A marker with padding ends an added file. */
	apply(BEGIN "*** Add File: p1\n+a\n  *** Add File: p2\n+b\n\t*** End Patch\n",
	      "ok: 2 files changed");
	expect_file("p1", "a\n");
	expect_file("p2", "b\n");

	/* A context line narrows where the chunk is looked for. */
	put("f", "def a\n  x\ndef b\n  x\n");
	apply(BEGIN "*** Update File: f\n@@ def b\n-  x\n+  y\n" END, "ok:");
	expect_file("f", "def a\n  x\ndef b\n  y\n");
	/* The first chunk needs no "@@". */
	apply(BEGIN "*** Update File: f\n-def a\n+def A\n" END, "ok:");
	expect_file("f", "def A\n  x\ndef b\n  y\n");
	/* A chunk of added rows only goes to the end of the file. */
	apply(BEGIN "*** Update File: f\n@@\n+tail\n" END, "ok:");
	expect_file("f", "def A\n  x\ndef b\n  y\ntail\n");
	/* Two chunks, and the second is after the first. */
	put("f", "k\nv\nk\nv\n");
	apply(BEGIN "*** Update File: f\n@@\n-v\n+1\n@@\n-v\n+2\n" END, "ok:");
	expect_file("f", "k\n1\nk\n2\n");
	/* "End of File" takes the last match, not the first. */
	put("f", "v\nk\nv\n");
	apply(BEGIN "*** Update File: f\n@@\n-v\n+last\n*** End of File\n" END,
	      "ok:");
	expect_file("f", "v\nk\nlast\n");
	/* A blank last row of the old side that the file lacks is dropped. */
	put("f", "a\nb\n");
	apply(BEGIN "*** Update File: f\n@@\n-b\n-\n+B\n+\n" END, "ok:");
	expect_file("f", "a\nB\n");
	/* Removing every line leaves an empty file. */
	apply(BEGIN "*** Update File: f\n@@\n-a\n-B\n" END, "ok:");
	expect_file("f", "");
	/* A move onto its own name keeps the file. */
	put("f", "a\n");
	apply(BEGIN "*** Update File: f\n*** Move to: f\n@@\n-a\n+b\n" END,
	      "ok:");
	expect_file("f", "b\n");
	/* The last of two "Move to" rows wins. */
	apply(BEGIN "*** Update File: f\n*** Move to: g\n*** Move to: h\n"
	      "@@\n b\n" END, "ok:");
	expect_file("h", "b\n");
	absent("g");
	absent("f");
	/* Growth past the first sizes of the lists. */
	apply(BEGIN "*** Add File: big\n+1\n+2\n+3\n+4\n+5\n+6\n+7\n+8\n+9\n" END,
	      "ok:");
	apply(BEGIN "*** Update File: big\n@@\n-1\n+a\n@@\n-3\n+c\n@@\n-5\n+e\n"
	      "@@\n-7\n+g\n@@\n-9\n+i\n+j\n+k\n+l\n+m\n+n\n+o\n+p\n+q\n+r\n"
	      END, "ok:");
	expect_file("big",
		    "a\n2\nc\n4\ne\n6\ng\n8\ni\nj\nk\nl\nm\nn\no\np\nq\nr\n");
	return 0;
}

int patch_fuzzy(void)
{
	enter_scratch("patch-fuzzy");

	/* Trailing white space, then all white space, is forgiven. */
	put("f", "alpha  \t\nbeta\n");
	apply(BEGIN "*** Update File: f\n@@\n-alpha\n+A\n" END, "ok:");
	expect_file("f", "A\nbeta\n");
	put("f", "    indented\nbeta\n");
	apply(BEGIN "*** Update File: f\n@@\n-indented\n+I\n" END, "ok:");
	expect_file("f", "I\nbeta\n");
	/* Typographic dashes, quotes and spaces match their ASCII forms. */
	put("f", "a \xe2\x80\x94 \xe2\x80\x9cq\xe2\x80\x9d\xc2\xa0"
		 "\xe2\x80\x98s\xe2\x80\x99\xe3\x80\x80" "e \xe2\x88\x92" "1\n");
	apply(BEGIN "*** Update File: f\n@@\n-a - \"q\" 's' e -1\n+done\n" END,
	      "ok:");
	expect_file("f", "done\n");
	/* And in the other direction. */
	put("f", "x - y\n");
	apply(BEGIN "*** Update File: f\n@@\n-x \xe2\x80\x93 y\n+z\n" END,
	      "ok:");
	expect_file("f", "z\n");
	/* An exact line wins over an earlier loose one. */
	put("f", " v\nv\n");
	apply(BEGIN "*** Update File: f\n@@\n-v\n+w\n" END, "ok:");
	expect_file("f", " v\nw\n");
	/* A fold is not a match for other text. */
	apply(BEGIN "*** Update File: f\n@@\n-v - w\n" END,
	      "tool error: hunk context not found");
	return 0;
}

int patch_unified_errors(void)
{
	const struct {
		const char *patch, *want;
	} v[] = {
		{ "--- a/../x\n+++ b/f\n", "tool error: invalid patch path" },
		{ "--- a/f\n+++ b/../x\n", "tool error: invalid patch path" },
		{ "--- /nonexistent-dir/x\n+++ b/f\n",
		  "tool error: invalid patch path" },
		{ "--- /dev/null\n+++ /dev/null\n",
		  "tool error: invalid patch path" },
		{ "--- a/f\n+++ b/f\n", "tool error: empty update hunk" },
		{ "--- a/f\n+++ b/g\n", "tool error: empty update hunk" },
		{ "--- a/missing\n+++ b/missing\n@@ -1 +1 @@\n-a\n+b\n",
		  "tool error: read missing: No such file or directory" },
		{ "--- a/f\n+++ b/f\n@@ -1 +1 @@\n-zzz\n+b\n",
		  "tool error: hunk context not found" },
		{ "--- a/missing\n+++ /dev/null\n",
		  "tool error: delete missing: No such file or directory" },
		{ "@@ -1 +1 @@\n-one\n+1\n",
		  "tool error: patch has no file operation" },
		{ "--- a/f\n@@ -1 +1 @@\n-one\n+1\n",
		  "tool error: patch has no file operation" },
		/* The first section fails before the second is read. */
		{ "--- a/f\n+++ b/f\n--- a/f\n+++ b/f\n@@\n-one\n+1\n",
		  "tool error: empty update hunk" },
		/* And one that ends at a row that is not a hunk row. */
		{ "--- a/f\n+++ b/f\n@@\n-zzz\ngarbage\n",
		  "tool error: hunk context not found" },
	};
	size_t i;

	enter_scratch("patch-uni-err");
	put("f", "one\ntwo\n");
	for (i = 0; i < sizeof(v) / sizeof(v[0]); i++)
		apply(v[i].patch, v[i].want);
	expect_file("f", "one\ntwo\n");
	/* A failure in a later file writes nothing. */
	apply("--- /dev/null\n+++ b/n\n@@ -0,0 +1 @@\n+a\n"
	      "--- a/missing\n+++ /dev/null\n", "tool error: delete missing");
	absent("n");
	return 0;
}

int patch_unified_forms(void)
{
	char patch[PATH_MAX * 2 + 64], cwd[PATH_MAX];

	enter_scratch("patch-uni-forms");
	FYAI_TCHECK(getcwd(cwd, sizeof(cwd)));

	/* No a/ or b/ prefix, a time stamp after a tab, a missing count. */
	put("f", "one\ntwo\n");
	apply("--- f\t2026-01-01 00:00\n+++ f\t2026-01-02 00:00\n"
	      "@@ -1 +1 @@\n-one\n+1\n", "ok: 1 file changed");
	expect_file("f", "1\ntwo\n");
	/* An absolute name below the working directory. */
	fyai_test_path(patch, sizeof(patch),
		       "--- %s/f\n+++ %s/f\n@@\n-1\n+one\n", cwd, cwd);
	apply(patch, "ok:");
	expect_file("f", "one\ntwo\n");
	/* The marker of a missing line feed is skipped. */
	apply("--- f\n+++ f\n@@\n-two\n\\ No newline at end of file\n+2\n"
	      "\\ No newline at end of file\n", "ok:");
	expect_file("f", "one\n2\n");
	/* A new file with no hunk, or with two. */
	apply("--- /dev/null\n+++ b/empty\n", "ok:");
	expect_file("empty", "");
	apply("--- /dev/null\n+++ b/d/n\n@@ -0,0 +1 @@\n+a\n@@ -0,0 +2 @@\n+b\n",
	      "ok:");
	expect_file("d/n", "a\nb\n");
	/* A new side that is absent deletes; no hunk is needed. */
	apply("--- a/empty\n+++ /dev/null\n", "ok:");
	absent("empty");
	/* A row that no hunk can hold ends the section: a mail signature. */
	apply("--- f\n+++ f\n@@\n-one\n+1\nsignature\n@@\n-2\n+never\n",
	      "ok: 1 file changed");
	expect_file("f", "1\n2\n");
	/* Inside the envelope of the other form, with CRLF rows. */
	apply(BEGIN "--- f\r\n+++ f\r\n@@\r\n-1\r\n+one\r\n" END, "ok:");
	expect_file("f", "one\n2\n");
	/* A "diff --git" row alone starts a unified diff too. */
	apply("diff --git a/f b/f\n--- a/f\n+++ b/f\n@@ -2 +2 @@\n-2\n+two\n",
	      "ok:");
	expect_file("f", "one\ntwo\n");
	/* A rename into a new directory. */
	apply("--- a/f\n+++ b/sub/dir/g\n@@\n one\n", "ok:");
	absent("f");
	expect_file("sub/dir/g", "one\ntwo\n");
	return 0;
}

int patch_write_failures(void)
{
	enter_scratch("patch-write");
	put("file", "x\n");
	FYAI_TCHECK(!mkdir("dir", 0700));

	/* A parent that is a file. */
	apply(BEGIN "*** Add File: file/sub/n\n+a\n" END,
	      "tool error: write file/sub/n: ");
	/* A directory cannot be replaced, nor removed as a file. */
	apply(BEGIN "*** Add File: dir\n+a\n" END, "tool error: write dir: ");
	apply(BEGIN "*** Delete File: dir\n" END, "tool error: delete dir: ");
	apply(BEGIN "*** Update File: file\n*** Move to: dir\n@@\n x\n" END,
	      "tool error: write dir: ");
	apply(BEGIN "*** Update File: file\n*** Move to: file/n\n@@\n x\n" END,
	      "tool error: write file/n: ");
	apply("--- /dev/null\n+++ b/dir\n@@\n+a\n",
	      "tool error: write dir: ");
	expect_file("file", "x\n");
	/* A directory that takes no write: the update and the move fail. */
	if (geteuid()) {
		FYAI_TCHECK(!mkdir("ro", 0700));
		put("ro/f", "x\n");
		FYAI_TCHECK(!chmod("ro", 0500));
		apply(BEGIN "*** Update File: ro/f\n@@\n-x\n+y\n" END,
		      "tool error: write ro/f: ");
		apply(BEGIN "*** Update File: ro/f\n*** Move to: moved\n@@\n x\n"
		      END, "tool error: delete ro/f: ");
		expect_file("ro/f", "x\n");
		expect_file("moved", "x\n");
		FYAI_TCHECK(!chmod("ro", 0700));
		FYAI_TCHECK(!unlink("ro/f") && !rmdir("ro") &&
			    !unlink("moved"));
	}
	/* No temporary file stays behind. */
	FYAI_TCHECK(!rmdir("dir"));
	FYAI_TCHECK(!unlink("file"));
	FYAI_TCHECK(!chdir(".."));
	return 0;
}

int patch_detect(void)
{
	FYAI_TCHECK(fyai_patch_is_unified("--- a\n+++ b\n"));
	FYAI_TCHECK(fyai_patch_is_unified("@@ -1 +1 @@\n"));
	FYAI_TCHECK(fyai_patch_is_unified("diff --git a/a b/a\n"));
	FYAI_TCHECK(fyai_patch_is_unified("preamble\n\n--- a\n"));
	FYAI_TCHECK(fyai_patch_is_unified(BEGIN "\n--- a\n"));
	FYAI_TCHECK(fyai_patch_is_unified(BEGIN "@@ -1 +1 @@\n"));
	FYAI_TCHECK(!fyai_patch_is_unified(""));
	FYAI_TCHECK(!fyai_patch_is_unified("text\n"));
	FYAI_TCHECK(!fyai_patch_is_unified(BEGIN));
	FYAI_TCHECK(!fyai_patch_is_unified(BEGIN "*** Add File: a\n--- x\n" END));
	FYAI_TCHECK(!fyai_patch_is_unified(BEGIN "@@\n" END));
	/* A unified row before the envelope is not an envelope of one. */
	FYAI_TCHECK(!fyai_patch_is_unified("--- a\n" BEGIN "--- b\n"));
	return 0;
}

static void convert(const char *patch, const char *want)
{
	char *got = fyai_patch_to_unified(patch);

	FYAI_TCHECK(got);
	if (strcmp(got, want))
		fprintf(stderr, "--- want\n%s--- got\n%s", want, got);
	FYAI_TCHECK(!strcmp(got, want));
	free(got);
}

int patch_convert_forms(void)
{
	char *got;

	enter_scratch("patch-conv-forms");
	put("f", "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\n");

	/* Three rows of context; the second hunk moves by the first. */
	convert(BEGIN "*** Update File: f\n@@\n-2\n+two\n+deux\n@@\n-10\n+ten\n"
		END,
		"--- f\n+++ f\n"
		"@@ -1,5 +1,6 @@\n 1\n-2\n+two\n+deux\n 3\n 4\n 5\n"
		"@@ -7,6 +8,6 @@\n 7\n 8\n 9\n-10\n+ten\n 11\n 12\n");
	/* A move names both sides. */
	convert(BEGIN "*** Update File: f\n*** Move to: g\n@@\n-12\n+x\n" END,
		"--- f\n+++ g\n@@ -9,4 +9,4 @@\n 9\n 10\n 11\n-12\n+x\n");
	/* A chunk that changes nothing has no hunk. */
	convert(BEGIN "*** Update File: f\n@@\n 5\n 6\n" END, "--- f\n+++ f\n");
	/* Added rows only, at the end. */
	convert(BEGIN "*** Update File: f\n@@\n+13\n" END,
		"--- f\n+++ f\n@@ -10,3 +10,4 @@\n 10\n 11\n 12\n+13\n");
	/* The conversion wrote nothing. */
	expect_file("f", "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\n");

	/* A deleted file shows each of its rows as removed. */
	put("d", "a\nb\n");
	got = fyai_patch_to_unified(BEGIN "*** Delete File: d\n" END);
	FYAI_TCHECK(got && !strncmp(got, "--- d\n+++ /dev/null\n@@ -", 24));
	FYAI_TCHECK(strstr(got, " +0,0 @@\n-a\n-b\n"));
	FYAI_TCHECK(strstr(got, "@@ -1,2 +0,0 @@"));
	free(got);
	expect_file("d", "a\nb\n");

	/* Each operation of a patch, one after another. */
	put("h", "x\n");
	convert(BEGIN "*** Add File: n\n+new\n*** Update File: h\n@@\n-x\n+y\n"
		END,
		"--- /dev/null\n+++ n\n@@ -0,0 +1 @@\n+new\n"
		"--- h\n+++ h\n@@ -1,1 +1,1 @@\n-x\n+y\n");
	/* The header of an added file counts its rows. */
	convert(BEGIN "*** Add File: m\n+a\n+b\n" END,
		"--- /dev/null\n+++ m\n@@ -0,0 +1,2 @@\n+a\n+b\n");
	return 0;
}

int patch_convert_refusals(void)
{
	const char *const v[] = {
		"", "text\n", "@@ -1 +1 @@\n", BEGIN, BEGIN END,
		BEGIN "nonsense\n" END,
		BEGIN "*** Add File: ../x\n+a\n" END,
		BEGIN "*** Add File: n\nbad\n" END,
		BEGIN "*** Delete File: ../x\n" END,
		BEGIN "*** Delete File: missing\n" END,
		BEGIN "*** Update File: ../x\n@@\n a\n" END,
		BEGIN "*** Update File: missing\n@@\n a\n" END,
		BEGIN "*** Update File: f\n" END,
		BEGIN "*** Update File: f\n*** Move to: ../g\n@@\n one\n" END,
		BEGIN "*** Add File: n\n+a\n",
	};
	char *got;
	size_t i;

	enter_scratch("patch-conv-no");
	put("f", "one\n");
	FYAI_TCHECK(!fyai_patch_to_unified(NULL));
	for (i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		got = fyai_patch_to_unified(v[i]);
		FYAI_TCHECK(!got);
	}
	return 0;
}

/* The calls with a sink leave the cause of a failure in it. */
int patch_cause(void)
{
	struct fyai_diag *diag = fyai_diag_create();
	char *got, *cause;

	FYAI_TCHECK(diag);
	enter_scratch("patch-cause");
	put("f", "one\n");

	got = fyai_apply_patch_text_diag(diag,
			"--- f\n+++ f\n@@\n-zzz\n+b\n");
	FYAI_TCHECK(got &&
		    !strcmp(got, "tool error: hunk context not found"));
	free(got);
	cause = fyai_diag_string(diag);
	FYAI_TCHECK(cause && !strcmp(cause,
		    "tools: tool error: hunk context not found\n"));
	free(cause);
	fyai_diag_reset(diag);

	got = fyai_apply_patch_text_diag(diag,
			BEGIN "*** Update File: f\n@@\nbad\n" END);
	FYAI_TCHECK(got && !strcmp(got, "tool error: malformed update hunk"));
	free(got);
	cause = fyai_diag_string(diag);
	FYAI_TCHECK(cause && strstr(cause, "malformed update hunk"));
	free(cause);
	fyai_diag_reset(diag);

	got = fyai_patch_to_unified_diag(diag,
			BEGIN "*** Update File: missing\n@@\n a\n" END);
	FYAI_TCHECK(!got);
	cause = fyai_diag_string(diag);
	FYAI_TCHECK(cause && !strcmp(cause,
		    "tools: could not read missing\n"));
	free(cause);
	fyai_diag_reset(diag);

	got = fyai_patch_to_unified_diag(diag,
			BEGIN "*** Delete File: gone\n" END);
	FYAI_TCHECK(!got);
	cause = fyai_diag_string(diag);
	FYAI_TCHECK(cause && strstr(cause, "could not read gone"));
	free(cause);
	fyai_diag_reset(diag);

	/* A patch that applies raises nothing. */
	got = fyai_apply_patch_text_diag(diag,
			BEGIN "*** Update File: f\n@@\n-one\n+1\n" END);
	FYAI_TCHECK(got && !strncmp(got, "ok:", 3));
	free(got);
	FYAI_TCHECK(!fyai_diag_pending(diag));
	fyai_diag_destroy(diag);
	return 0;
}

int patch_parents(void)
{
	char longpath[PATH_MAX + 8];
	struct stat st;

	enter_scratch("patch-parents");
	FYAI_TCHECK(!fyai_patch_ensure_parent_dir("plain"));
	FYAI_TCHECK(!fyai_patch_ensure_parent_dir("a/b/c"));
	FYAI_TCHECK(!stat("a/b", &st) && S_ISDIR(st.st_mode));
	absent("a/b/c");
	FYAI_TCHECK(!fyai_patch_ensure_parent_dir("a/b/c"));
	put("file", "x");
	FYAI_TCHECK(fyai_patch_ensure_parent_dir("file/a/b") == -1);
	memset(longpath, 'x', sizeof(longpath) - 1);
	longpath[sizeof(longpath) - 1] = '\0';
	FYAI_TCHECK(fyai_patch_ensure_parent_dir(longpath) == -1);
	/* A component that no directory can take. */
	longpath[400] = '/';
	longpath[402] = '\0';
	FYAI_TCHECK(fyai_patch_ensure_parent_dir(longpath) == -1);
	FYAI_TCHECK(!rmdir("a/b") && !rmdir("a"));
	return 0;
}

/* A changed line can look like a file header of a unified diff. */
int patch_dash_rows(void)
{
	enter_scratch("patch-dashes");
	put("f", "-- c\nkeep\n");
	apply("--- a/f\n+++ b/f\n@@ -1,2 +1 @@\n--- c\n keep\n",
	      "ok: 1 file changed");
	expect_file("f", "keep\n");

	put("f", "-- old\nkeep\n");
	put("g", "one\n");
	apply("--- a/f\n+++ b/f\n@@ -1,2 +1,2 @@\n--- old\n+++ new\n keep\n"
	      "--- a/g\n+++ b/g\n@@ -1 +1 @@\n-one\n+two\n",
	      "ok: 2 files changed");
	expect_file("f", "++ new\nkeep\n");
	expect_file("g", "two\n");
	return 0;
}

/* A later part of a patch starts from what the earlier parts leave. */
int patch_named_twice(void)
{
	enter_scratch("patch-twice");
	put("f", "a\nb\nc\n");
	apply(BEGIN "*** Update File: f\n@@\n-a\n+A\n"
	      "*** Update File: f\n@@\n-c\n+C\n" END, "ok: ");
	expect_file("f", "A\nb\nC\n");

	put("f", "a\nb\nc\n");
	apply("--- a/f\n+++ b/f\n@@\n-a\n+A\n b\n"
	      "--- a/f\n+++ b/f\n@@\n b\n-c\n+C\n", "ok: ");
	expect_file("f", "A\nb\nC\n");

	apply(BEGIN "*** Add File: n\n+x\n*** Update File: n\n@@\n-x\n+y\n" END,
	      "ok: ");
	expect_file("n", "y\n");

	put("f", "a\n");
	apply(BEGIN "*** Delete File: f\n*** Update File: f\n@@\n-a\n+b\n" END,
	      "tool error: ");
	expect_file("f", "a\n");
	apply(BEGIN "*** Update File: f\n*** Move to: m\n@@\n-a\n+b\n"
	      "*** Update File: f\n@@\n-a\n+c\n" END, "tool error: ");
	expect_file("f", "a\n");
	absent("m");
	return 0;
}
