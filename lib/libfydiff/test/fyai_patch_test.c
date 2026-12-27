/*
 * fyai_patch_test.c - tests for the Codex-style patch applier
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fyai_patch.h"
#include "fyai_file.h"

#include "fyai_test_registry.h"
#include "fyai_test_scratch.h"

FYAI_TEST_ENTRY(patch, apply, patch_apply)
FYAI_TEST_ENTRY(patch, unified, patch_unified)
FYAI_TEST_ENTRY(patch, to_unified, patch_to_unified)

static void expect_ok(char *result)
{
	if (!result || strncmp(result, "ok:", 3)) {
		fprintf(stderr, "expected ok, got: %s\n",
			result ? result : "(null)");
		exit(1);
	}
	free(result);
}

static void expect_error(char *result)
{
	if (!result || strncmp(result, "tool error:", 11)) {
		fprintf(stderr, "expected error, got: %s\n",
			result ? result : "(null)");
		exit(1);
	}
	free(result);
}

static void expect_file(const char *path, const char *expected)
{
	char *content;

	content = fyut_read_text_file(path);
	if (!content) {
		fprintf(stderr, "missing file: %s\n", path);
		exit(1);
	}
	if (strcmp(content, expected)) {
		fprintf(stderr, "bad content for %s:\n%s\n", path, content);
		exit(1);
	}
	free(content);
}

static void write_file_or_die(const char *path, const char *content)
{
	FILE *fp;

	fp = fopen(path, "wb");
	if (!fp || fputs(content, fp) == EOF || fclose(fp)) {
		fprintf(stderr, "failed to write %s\n", path);
		exit(1);
	}
}

int patch_apply(void)
{
	const char *dir;
	char *alias;
	char *patch;
	int rc;

	dir = fyai_test_scratch_dir("patch-test");
	if (!dir)
		return 1;
	if (chdir(dir))
		return 1;

	expect_ok(fyai_apply_patch_text(
		"*** Begin Patch\n"
		"*** Add File: a.txt\n"
		"+one\n"
		"+two\n"
		"*** End Patch\n"));
	expect_file("a.txt", "one\ntwo\n");

	expect_ok(fyai_apply_patch_text(
		"*** Begin Patch\n"
		"*** Update File: a.txt\n"
		"@@\n"
		" one\n"
		"-two\n"
		"+three\n"
		"*** End Patch\n"));
	expect_file("a.txt", "one\nthree\n");

	if (asprintf(&patch,
		     "*** Begin Patch\n"
		     "*** Update File: %s/a.txt\n"
		     "@@\n"
		     " one\n"
		     " three\n"
		     "*** End Patch\n", dir) < 0)
		return 1;
	expect_ok(fyai_apply_patch_text(patch));
	free(patch);
	expect_file("a.txt", "one\nthree\n");

	rc = asprintf(&alias, "%s-alias", dir);
	if (rc < 0)
		return 1;
	if (symlink(dir, alias))
		return 1;
	/* The alias sits beside the scratch directory, so record it too. */
	if (fyai_test_scratch_add(alias))
		return 1;
	rc = asprintf(&patch,
		      "*** Begin Patch\n"
		      "*** Update File: %s/a.txt\n"
		      "@@\n"
		      " one\n"
		      " three\n"
		      "*** End Patch\n", alias);
	if (rc < 0)
		return 1;
	expect_ok(fyai_apply_patch_text(patch));
	free(patch);
	rc = asprintf(&patch,
		      "*** Begin Patch\n"
		      "*** Add File: %s/alias.txt\n"
		      "+through alias\n"
		      "*** End Patch\n", alias);
	if (rc < 0)
		return 1;
	expect_ok(fyai_apply_patch_text(patch));
	free(patch);
	if (unlink(alias))
		return 1;
	free(alias);
	expect_file("a.txt", "one\nthree\n");
	expect_file("alias.txt", "through alias\n");

	expect_error(fyai_apply_patch_text(
		"*** Begin Patch\n"
		"*** Update File: /tmp/outside-fyai-workspace.txt\n"
		"@@\n"
		" old\n"
		"*** End Patch\n"));

	expect_error(fyai_apply_patch_text(
		"*** Begin Patch\n"
		"*** Update File: a.txt\n"
		"@@\n"
		"-missing\n"
		"+bad\n"
		"*** End Patch\n"));
	expect_file("a.txt", "one\nthree\n");

	expect_error(fyai_apply_patch_text(
		"*** Begin Patch\n"
		"*** Add File: ../escape.txt\n"
		"+bad\n"
		"*** End Patch\n"));

	expect_error(fyai_apply_patch_text(
		"*** Begin Patch\n"
		"*** Add File: b.txt\n"
		"+bad\n"));
	if (!access("b.txt", F_OK)) {
		fprintf(stderr, "unterminated add wrote file\n");
		return 1;
	}

	expect_error(fyai_apply_patch_text(
		"*** Begin Patch\n"
		"*** Update File: a.txt\n"
		"@@\n"
		"-three\n"
		"+bad\n"));
	expect_file("a.txt", "one\nthree\n");

	/* An Update File hunk with no chunks is rejected, matching codex-rs. */
	expect_error(fyai_apply_patch_text(
		"*** Begin Patch\n"
		"*** Update File: a.txt\n"
		"*** End Patch\n"));
	expect_file("a.txt", "one\nthree\n");

	write_file_or_die("eof.txt", "one\ntwo\n");
	expect_ok(fyai_apply_patch_text(
		"*** Begin Patch\n"
		"*** Update File: eof.txt\n"
		"@@\n"
		" one\n"
		"-two\n"
		"+three\n"
		"*** End of File\n"
		"*** End Patch\n"));
	expect_file("eof.txt", "one\nthree\n");

	write_file_or_die("tricky.txt",
		"alpha\n"
		"\n"
		"section A:\n"
		"  key: value\n"
		"  repeated: same\n"
		"  target: old-a\n"
		"\n"
		"section B:\n"
		"  key: value\n"
		"  repeated: same\n"
		"  target: old-b\n"
		"\n"
		"section C:\n"
		"  key: value\n"
		"  repeated: same\n"
		"  target: old-c\n"
		"omega\n");
	expect_ok(fyai_apply_patch_text(
		"*** Begin Patch\n"
		"*** Update File: tricky.txt\n"
		"@@\n"
		" section A:\n"
		"   key: value\n"
		"   repeated: same\n"
		"-  target: old-a\n"
		"+  target: new-a\n"
		"@@\n"
		" section B:\n"
		"   key: value\n"
		"   repeated: same\n"
		"-  target: old-b\n"
		"+  target: new-b\n"
		"+  inserted: yes\n"
		"@@\n"
		" section C:\n"
		"   key: value\n"
		"   repeated: same\n"
		"-  target: old-c\n"
		"+  target: new-c\n"
		" omega\n"
		"*** Add File: nested/dir/added.txt\n"
		"+nested add worked\n"
		"+with multiple lines\n"
		"*** End Patch\n"));
	expect_file("tricky.txt",
		"alpha\n"
		"\n"
		"section A:\n"
		"  key: value\n"
		"  repeated: same\n"
		"  target: new-a\n"
		"\n"
		"section B:\n"
		"  key: value\n"
		"  repeated: same\n"
		"  target: new-b\n"
		"  inserted: yes\n"
		"\n"
		"section C:\n"
		"  key: value\n"
		"  repeated: same\n"
		"  target: new-c\n"
		"omega\n");
	expect_file("nested/dir/added.txt",
		    "nested add worked\nwith multiple lines\n");

	write_file_or_die("partial.txt", "old\n");
	expect_error(fyai_apply_patch_text(
		"*** Begin Patch\n"
		"*** Update File: partial.txt\n"
		"@@\n"
		"-old\n"
		"+new\n"
		"*** Update File: missing.txt\n"
		"@@\n"
		"-old\n"
		"+new\n"
		"*** End Patch\n"));
	expect_file("partial.txt", "old\n");

	/* Add File overwrites an existing destination, matching codex-rs. */
	write_file_or_die("exists.txt", "exists\n");
	expect_ok(fyai_apply_patch_text(
		"*** Begin Patch\n"
		"*** Add File: exists.txt\n"
		"+overwritten\n"
		"*** End Patch\n"));
	expect_file("exists.txt", "overwritten\n");

	write_file_or_die("move.txt", "hello\n");
	expect_ok(fyai_apply_patch_text(
		"*** Begin Patch\n"
		"*** Update File: move.txt\n"
		"*** Move to: moved/renamed.txt\n"
		"@@\n"
		"-hello\n"
		"+hello moved\n"
		"*** End Patch\n"));
	if (!access("move.txt", F_OK)) {
		fprintf(stderr, "move source still exists\n");
		return 1;
	}
	expect_file("moved/renamed.txt", "hello moved\n");

	expect_ok(fyai_apply_patch_text(
		"*** Begin Patch\n"
		"*** Update File: moved/renamed.txt\n"
		"*** Move to: moved/pure.txt\n"
		"@@\n"
		" hello moved\n"
		"*** End Patch\n"));
	if (!access("moved/renamed.txt", F_OK)) {
		fprintf(stderr, "pure move source still exists\n");
		return 1;
	}
	expect_file("moved/pure.txt", "hello moved\n");

	/* Move to overwrites an existing destination, matching codex-rs. */
	write_file_or_die("move_exists.txt", "exists\n");
	expect_ok(fyai_apply_patch_text(
		"*** Begin Patch\n"
		"*** Update File: moved/pure.txt\n"
		"*** Move to: move_exists.txt\n"
		"@@\n"
		"-hello moved\n"
		"+overwritten\n"
		"*** End Patch\n"));
	if (!access("moved/pure.txt", F_OK)) {
		fprintf(stderr, "move-overwrite source still exists\n");
		return 1;
	}
	expect_file("move_exists.txt", "overwritten\n");

	expect_ok(fyai_apply_patch_text(
		"*** Begin Patch\n"
		"*** Delete File: a.txt\n"
		"*** End Patch\n"));
	if (!access("a.txt", F_OK)) {
		fprintf(stderr, "delete failed\n");
		return 1;
	}

	return 0;
}

/* The unified-diff form of the same tool input. */
int patch_unified(void)
{
	const char *dir;

	dir = fyai_test_scratch_dir("patch-unified");
	if (!dir)
		return 1;
	if (chdir(dir))
		return 1;

	/* /dev/null on the old side adds a file. */
	expect_ok(fyai_apply_patch_text(
		"--- /dev/null\n"
		"+++ b/a.txt\n"
		"@@ -0,0 +1,3 @@\n"
		"+one\n"
		"+two\n"
		"+three\n"));
	expect_file("a.txt", "one\ntwo\nthree\n");

	/* A hunk is matched by its context, so drifted line numbers apply. */
	expect_ok(fyai_apply_patch_text(
		"--- a/a.txt\n"
		"+++ b/a.txt\n"
		"@@ -40,3 +40,3 @@ section heading\n"
		" one\n"
		"-two\n"
		"+TWO\n"
		" three\n"));
	expect_file("a.txt", "one\nTWO\nthree\n");

	/* A git-style preamble and extended headers are skipped. */
	expect_ok(fyai_apply_patch_text(
		"commit 0123456789abcdef\n"
		"Author: Someone <someone@example.com>\n"
		"\n"
		"    a commit message\n"
		"\n"
		"diff --git a/a.txt b/a.txt\n"
		"index 1234567..89abcde 100644\n"
		"--- a/a.txt\n"
		"+++ b/a.txt\n"
		"@@ -1,3 +1,4 @@\n"
		" one\n"
		" TWO\n"
		"+two and a half\n"
		" three\n"));
	expect_file("a.txt", "one\nTWO\ntwo and a half\nthree\n");

	/* Two files in one patch, and an empty context row. */
	write_file_or_die("b.txt", "keep\n\ndrop\n");
	expect_ok(fyai_apply_patch_text(
		"--- a/a.txt\n"
		"+++ b/a.txt\n"
		"@@ -1,1 +1,1 @@\n"
		"-one\n"
		"+ONE\n"
		"--- a/b.txt\n"
		"+++ b/b.txt\n"
		"@@ -1,3 +1,2 @@\n"
		" keep\n"
		"\n"
		"-drop\n"));
	expect_file("a.txt", "ONE\nTWO\ntwo and a half\nthree\n");
	expect_file("b.txt", "keep\n");

	/* Different paths on the two sides rename the file. */
	expect_ok(fyai_apply_patch_text(
		"--- a/b.txt\n"
		"+++ b/c.txt\n"
		"@@ -1,1 +1,1 @@\n"
		"-keep\n"
		"+kept\n"));
	if (!access("b.txt", F_OK)) {
		fprintf(stderr, "renamed source still exists\n");
		return 1;
	}
	expect_file("c.txt", "kept\n");

	/* /dev/null on the new side deletes. */
	expect_ok(fyai_apply_patch_text(
		"--- a/c.txt\n"
		"+++ /dev/null\n"
		"@@ -1,1 +0,0 @@\n"
		"-kept\n"));
	if (!access("c.txt", F_OK)) {
		fprintf(stderr, "unified delete failed\n");
		return 1;
	}

	/* Context that is not in the file is an error, not a silent no-op. */
	expect_error(fyai_apply_patch_text(
		"--- a/a.txt\n"
		"+++ b/a.txt\n"
		"@@ -1,1 +1,1 @@\n"
		"-nowhere to be found\n"
		"+replacement\n"));

	return 0;
}

static void expect_unified(const char *patch, const char *expected)
{
	char *got;

	got = fyai_patch_to_unified(patch);
	if (!got || strcmp(got, expected)) {
		fprintf(stderr, "bad conversion:\n%s\n", got ? got : "(null)");
		free(got);
		exit(1);
	}
	free(got);
}

/*
 * A Codex-style envelope resolved to a unified diff, which is what gives the
 * rendered hunk its line numbers.
 */
int patch_to_unified(void)
{
	const char *dir;
	char *got;

	dir = fyai_test_scratch_dir("patch-conv");
	if (!dir)
		return 1;
	if (chdir(dir))
		return 1;

	write_file_or_die("hello.c",
		"int main(void)\n"
		"{\n"
		"\tputs(\"old\");\n"
		"\treturn 0;\n"
		"}\n");

	/*
	 * The chunk replaces the whole block; the rows both sides share become
	 * context, so the hunk shows the one changed line at its position.
	 */
	expect_unified(
		"*** Begin Patch\n"
		"*** Update File: hello.c\n"
		"@@\n"
		" int main(void)\n"
		" {\n"
		"-\tputs(\"old\");\n"
		"+\tputs(\"new\");\n"
		" \treturn 0;\n"
		" }\n"
		"*** End Patch\n",
		"--- hello.c\n"
		"+++ hello.c\n"
		"@@ -1,5 +1,5 @@\n"
		" int main(void)\n"
		" {\n"
		"-\tputs(\"old\");\n"
		"+\tputs(\"new\");\n"
		" \treturn 0;\n"
		" }\n");

	/* An added file is a whole-file hunk against /dev/null. */
	expect_unified(
		"*** Begin Patch\n"
		"*** Add File: new.txt\n"
		"+one\n"
		"+two\n"
		"*** End Patch\n",
		"--- /dev/null\n"
		"+++ new.txt\n"
		"@@ -0,0 +1,2 @@\n"
		"+one\n"
		"+two\n");

	/* A unified diff needs no conversion, and neither does a stale one. */
	got = fyai_patch_to_unified(
		"--- a/hello.c\n"
		"+++ b/hello.c\n"
		"@@ -1,1 +1,1 @@\n"
		" int main(void)\n");
	if (got) {
		fprintf(stderr, "converted a unified diff: %s\n", got);
		free(got);
		return 1;
	}
	got = fyai_patch_to_unified(
		"*** Begin Patch\n"
		"*** Update File: hello.c\n"
		"@@\n"
		"-not in the file\n"
		"+replacement\n"
		"*** End Patch\n");
	if (got) {
		fprintf(stderr, "resolved an unmatched hunk: %s\n", got);
		free(got);
		return 1;
	}

	return 0;
}
