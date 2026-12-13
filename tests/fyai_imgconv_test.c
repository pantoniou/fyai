/*
 * fyai_imgconv_test.c - unit tests for the image converters
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_DISPLAY

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fyai.h"
#include "fyai_config.h"
#include "fyai_imgconv.h"

#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(imgconv, table_is_well_formed, imgconv_table)
FYAI_TEST_ENTRY(imgconv, config_replaces_the_table, imgconv_config_table)
FYAI_TEST_ENTRY(imgconv, reads_whole_type_names, imgconv_reads)
FYAI_TEST_ENTRY(imgconv, command_fills_the_size, imgconv_command)
FYAI_TEST_ENTRY(imgconv, probe_follows_path, imgconv_probe)
FYAI_TEST_ENTRY(imgconv, installed_converters_make_a_png, imgconv_run_real)

static int failures;
static struct fy_generic_builder *gb;
static struct fyai_cfg cfg;

static void expect_int(const char *what, long long got, long long want)
{
	if (got == want)
		return;
	fprintf(stderr, "FAIL %s\n  got:  %lld\n  want: %lld\n", what, got,
		want);
	failures++;
}

static void expect_str(const char *what, const char *got, const char *want)
{
	if (got && !strcmp(got, want))
		return;
	fprintf(stderr, "FAIL %s\n  got:  \"%s\"\n  want: \"%s\"\n", what,
		got ? got : "(null)", want);
	failures++;
}

/* A configuration with a builder, and the built-in table in force. */
static int setup(void)
{
	struct fy_generic_builder_cfg gb_cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};

	failures = 0;
	memset(&cfg, 0, sizeof(cfg));
	gb = fy_generic_builder_create(&gb_cfg);
	if (!gb)
		return -1;
	cfg.gb = gb;
	cfg.media_converters = fy_invalid;
	cfg.canned_converters = fy_invalid;
	return 0;
}

static int teardown(void)
{
	fy_generic_builder_destroy(gb);
	return failures ? 1 : 0;
}

int imgconv_table(void)
{
	struct fyai_imgconv c, found;
	fy_generic table, entry;
	size_t n = 0;

	if (setup())
		return 1;
	table = fyai_imgconv_table(&cfg);
	expect_int("has converters", fy_len(table) > 0, 1);
	fy_foreach(entry, table) {
		expect_int("loads", fyai_imgconv_load(entry, &c), 1);
		expect_int("reads something", fy_len(c.types) > 0, 1);
		expect_int("stdin, not a file", strstr(c.command, "{in}") ==
			   NULL, 1);
		expect_int("find", fyai_imgconv_find(table, c.name, &found) &&
			   !strcmp(found.command, c.command), 1);
		n++;
	}
	expect_int("count", n, (long long)fy_len(table));
	expect_int("unknown", fyai_imgconv_find(table, "nope", &c), 0);
	expect_int("null name", fyai_imgconv_find(table, NULL, &c), 0);
	expect_int("not a mapping", fyai_imgconv_load(fy_true, &c), 0);
	return teardown();
}

/* media/converters in the configuration takes the place of the built-in. */
int imgconv_config_table(void)
{
	struct fyai_imgconv c;
	fy_generic table, entry;

	if (setup())
		return 1;
	cfg.media_converters = fy_sequence(gb, fy_mapping(gb, "name", "rsvg",
				"program", "rsvg-convert", "types",
				fy_sequence(gb, "image/svg+xml"), "command",
				"rsvg-convert -w {size}"));
	table = fyai_imgconv_table(&cfg);
	expect_int("one converter", fy_len(table), 1);
	entry = fy_get(table, 0, fy_invalid);
	expect_int("loads", fyai_imgconv_load(entry, &c), 1);
	expect_str("name", c.name, "rsvg");
	expect_str("command", c.command, "rsvg-convert -w {size}");
	/* An entry without a command is not a converter. */
	entry = fy_mapping(gb, "name", "x", "program", "x", "types",
			   fy_seq_empty);
	expect_int("no command", fyai_imgconv_load(entry, &c), 0);
	return teardown();
}

int imgconv_reads(void)
{
	struct fyai_imgconv c;
	fy_generic table;

	if (setup())
		return 1;
	table = fyai_imgconv_table(&cfg);
	expect_int("dwebp found", fyai_imgconv_find(table, "dwebp", &c), 1);
	expect_int("dwebp webp", fyai_imgconv_reads(&c, "image/webp"), 1);
	expect_int("dwebp jpeg", fyai_imgconv_reads(&c, "image/jpeg"), 0);
	expect_int("dwebp png", fyai_imgconv_reads(&c, "image/png"), 0);
	expect_int("magick found", fyai_imgconv_find(table, "magick", &c), 1);
	expect_int("magick gif", fyai_imgconv_reads(&c, "image/gif"), 1);
	expect_int("unknown", fyai_imgconv_reads(&c, NULL), 0);
	expect_int("null", fyai_imgconv_reads(NULL, "image/gif"), 0);
	return teardown();
}

int imgconv_command(void)
{
	struct fyai_imgconv_args a = { .size = 300, .wait_ms = 2000 };
	char *cmd;

	failures = 0;
	cmd = fyai_imgconv_command("magick -[0] -resize '{size}x{size}>' png:-",
				   &a);
	expect_str("size", cmd, "magick -[0] -resize '300x300>' png:-");
	free(cmd);
	cmd = fyai_imgconv_command("dwebp -o - -- -", &a);
	expect_str("no size", cmd, "dwebp -o - -- -");
	free(cmd);
	cmd = fyai_imgconv_command("b {wait_ms} {source} {x}", &a);
	expect_str("source empty", cmd, "b 2000 '' {x}");
	free(cmd);
	a.source = "file:///a b";
	cmd = fyai_imgconv_command("b {source}", &a);
	expect_str("source quoted", cmd, "b 'file:///a b'");
	free(cmd);
	cmd = fyai_imgconv_command("b {network}|{file_access}", &a);
	expect_int("no network option", cmd && strstr(cmd, "host-resolver") &&
		   cmd[strlen(cmd) - 1] == '|', 1);
	free(cmd);
	a.network = true;
	a.file_access = true;
	cmd = fyai_imgconv_command("b {network}|{file_access}", &a);
	expect_str("open", cmd, "b |--allow-file-access-from-files");
	free(cmd);
	expect_int("null", fyai_imgconv_command(NULL, &a) == NULL, 1);
	return failures;
}

int imgconv_probe(void)
{
	const struct fyai_imgconv here = { "t", "sh", fy_seq_empty, "sh" };
	const struct fyai_imgconv gone = { "t", "fyai-no-such-program",
					   fy_seq_empty, "x" };
	char *old = getenv("PATH") ? strdup(getenv("PATH")) : NULL;

	failures = 0;
	setenv("PATH", "/nonexistent-fyai-dir", 1);
	expect_int("not on an empty path", fyai_imgconv_available(&here), 0);
	setenv("PATH", "/nonexistent-fyai-dir:/bin:/usr/bin", 1);
	expect_int("found later on the path", fyai_imgconv_available(&here), 1);
	expect_int("missing program", fyai_imgconv_available(&gone), 0);
	expect_int("null", fyai_imgconv_available(NULL), 0);
	if (old) {
		setenv("PATH", old, 1);
		free(old);
	}
	return failures;
}

/*
 * Each installed converter runs its real command, through a shell, on a GIF
 * of one pixel on standard input: it writes a PNG to standard output, and it
 * leaves no file.
 */
int imgconv_run_real(void)
{
	static const unsigned char gif[] = {
		'G', 'I', 'F', '8', '9', 'a', 1, 0, 1, 0, 0x80, 0, 0,
		0, 0, 0, 0xff, 0xff, 0xff, 0x2c, 0, 0, 0, 0, 1, 0, 1, 0, 0,
		2, 2, 0x44, 0x01, 0, 0x3b,
	};
	char dir[] = "fyai-imgconv-XXXXXX";
	struct fyai_imgconv_args args = { .size = DEFAULT_MEDIA_CONVERT_SIZE };
	struct fyai_imgconv c;
	fy_generic table, entry;
	unsigned char head[8];
	char *cmd, *line;
	FILE *fp;
	size_t n;

	if (setup())
		return 1;
	if (!mkdtemp(dir) || chdir(dir))
		return 1;
	fp = fopen("in.gif", "wb");
	if (!fp)
		return 1;
	n = fwrite(gif, 1, sizeof(gif), fp);
	expect_int("input", fclose(fp) == 0 && n == sizeof(gif), 1);
	table = fyai_imgconv_table(&cfg);
	fy_foreach(entry, table) {
		if (!fyai_imgconv_load(entry, &c) ||
		    !fyai_imgconv_reads(&c, "image/gif") ||
		    !fyai_imgconv_available(&c))
			continue;
		cmd = fyai_imgconv_command(c.command, &args);
		if (!cmd || asprintf(&line, "(%s) <in.gif 2>/dev/null", cmd) < 0) {
			free(cmd);
			failures++;
			break;
		}
		fp = popen(line, "r");
		free(line);
		free(cmd);
		n = fp ? fread(head, 1, sizeof(head), fp) : 0;
		while (fp && fgetc(fp) != EOF)
			;
		expect_int(c.name, fp && !pclose(fp), 1);
		expect_int(c.name, n == sizeof(head) &&
			   !memcmp(head, "\x89PNG", 4), 1);
	}
	/* A redirect in a command leaves a file, so the removal fails. */
	unlink("in.gif");
	if (chdir(".."))
		return 1;
	expect_int("no stray file", rmdir(dir), 0);
	return teardown();
}
