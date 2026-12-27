/*
 * fyai_schema_spec.c - run one file of the official JSON Schema Test Suite
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * usage: fyai_schema_spec SUITE_TESTS_DIR FILE XFAIL_LIST [--list]
 *
 * The cases of draft 2020-12 in FILE run against fyai_schema_validate(). A
 * case that the validator calls unsupported fails, whatever it expects: a
 * refused schema must not count as a correct "invalid".
 *
 * XFAIL_LIST holds one known failure in each line, as FILE|GROUP|TEST. The
 * run fails on a failure that is not listed, and on a listed case that now
 * passes or no longer exists, so the list only gets shorter. --list prints
 * the lines of the failures of FILE.
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai_json.h"
#include "fyai_schema.h"

#define SPEC_DRAFT 2020

struct xfail {
	char *line;
	bool seen;
};

struct spec {
	const char *file;
	bool optional;
	bool list;
	struct xfail *xfail;
	size_t nxfail;
	size_t passed, known, failed;
};

static char *read_all(const char *path)
{
	char *data = NULL, *p;
	size_t len = 0, size = 0, n;
	FILE *fp;

	fp = fopen(path, "rb");
	if (!fp)
		return NULL;
	do {
		if (size - len < 4096) {
			size = size ? size * 2 : 65536;
			p = realloc(data, size);
			if (!p)
				goto err;
			data = p;
		}
		n = fread(data + len, 1, size - len - 1, fp);
		len += n;
	} while (n);
	if (ferror(fp))
		goto err;
	fclose(fp);
	data[len] = '\0';
	return data;
err:
	fclose(fp);
	free(data);
	return NULL;
}

/* The lines of the list that name the file of this run. */
static int load_xfail(struct spec *s, char *text)
{
	struct xfail *p;
	size_t flen = strlen(s->file);
	char *line, *save = NULL;

	for (line = strtok_r(text, "\n", &save); line;
	     line = strtok_r(NULL, "\n", &save)) {
		if (strncmp(line, s->file, flen) || line[flen] != '|')
			continue;
		p = realloc(s->xfail, (s->nxfail + 1) * sizeof(*p));
		if (!p)
			return -1;
		s->xfail = p;
		s->xfail[s->nxfail++] = (struct xfail){ .line = line };
	}
	return 0;
}

/*
 * The "compatibility" of a case, as the README of the suite reads it: a list
 * of N (from N on), <=N and =N.
 */
static bool compatible(const char *c)
{
	bool res = true, le, eq;
	char *end;
	long n;

	while (c && *c) {
		le = !strncmp(c, "<=", 2);
		eq = *c == '=';
		c += le ? 2 : eq ? 1 : 0;
		n = strtol(c, &end, 10);
		res = le ? SPEC_DRAFT <= n : eq ? SPEC_DRAFT == n :
		      SPEC_DRAFT >= n;
		if (SPEC_DRAFT <= n || *end != ',')
			break;
		c = end + 1;
	}
	return res;
}

/* Whether a group or a test of this run applies to the draft. */
static bool applies(const struct spec *s, fy_generic v)
{
	fy_generic tags, tag;

	if (!compatible(fy_get(v, "compatibility", "")))
		return false;
	/* Draft 2020-12 takes "format" as an annotation unless asked. */
	if (s->optional)
		return true;
	tags = fy_get(v, "tags");
	fy_foreach(tag, tags) {
		if (fy_equal(tag, "format-assertion"))
			return false;
	}
	return true;
}

static void run_case(struct spec *s, struct fy_generic_builder *gb,
		     fy_generic group, fy_generic test)
{
	fy_generic report;
	char key[1024], *why, *p;
	bool pass, listed = false;
	size_t i;

	report = fyai_schema_validate_with(gb, fy_get(group, "schema"),
					   fy_get(test, "data"),
					   fy_get(group, "externalSchemas"));
	why = fyai_schema_report_string(report);
	pass = fyai_schema_valid(report) ==
			fy_get(test, "valid", (_Bool)false) &&
	       !(why && (strstr(why, "unsupported") ||
			 strstr(why, "unresolved")));

	snprintf(key, sizeof(key), "%s|%s|%s", s->file,
		 fy_get(group, "description", ""),
		 fy_get(test, "description", ""));
	for (p = key; *p; p++)
		if (*p == '\n' || *p == '\r')
			*p = ' ';
	for (i = 0; i < s->nxfail; i++) {
		if (strcmp(s->xfail[i].line, key))
			continue;
		s->xfail[i].seen = true;
		listed = true;
	}

	if (s->list) {
		if (!pass)
			puts(key);
	} else if (pass && !listed) {
		s->passed++;
	} else if (!pass && listed) {
		s->known++;
	} else {
		s->failed++;
		printf("%s: %s\n  %s\n",
		       pass ? "passes but is listed" : "FAIL", key,
		       why ? why : "accepted");
	}
	free(why);
}

int main(int argc, char **argv)
{
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb = NULL;
	struct spec s = {};
	char path[4096], *text = NULL, *xtext = NULL;
	fy_generic doc, groups, group, tests, test;
	size_t i;
	int rc = EXIT_FAILURE;

	if (argc < 4) {
		fprintf(stderr, "usage: %s DIR FILE XFAIL [--list]\n", argv[0]);
		return rc;
	}
	s.file = argv[2];
	s.optional = !strncmp(s.file, "optional/", 9);
	s.list = argc > 4 && !strcmp(argv[4], "--list");
	snprintf(path, sizeof(path), "%s/%s", argv[1], s.file);
	text = read_all(path);
	xtext = read_all(argv[3]);
	gb = fy_generic_builder_create(&cfg);
	if (!text || !xtext || !gb || load_xfail(&s, xtext)) {
		fprintf(stderr, "cannot read %s or %s\n", path, argv[3]);
		goto out;
	}
	doc = fyut_parse_json_string(gb, text);
	groups = fy_get(doc, "tests");
	if (!fy_is_sequence(groups)) {
		fprintf(stderr, "%s is not a file of the suite\n", path);
		goto out;
	}
	fy_foreach(group, groups) {
		if (!applies(&s, group))
			continue;
		tests = fy_get(group, "tests");
		fy_foreach(test, tests) {
			if (applies(&s, test))
				run_case(&s, gb, group, test);
		}
	}
	for (i = 0; !s.list && i < s.nxfail; i++) {
		if (s.xfail[i].seen)
			continue;
		printf("listed but not in the suite: %s\n", s.xfail[i].line);
		s.failed++;
	}
	if (!s.list)
		printf("%zu passed, %zu known failures, %zu unexpected\n",
		       s.passed, s.known, s.failed);
	rc = s.failed ? EXIT_FAILURE : EXIT_SUCCESS;
out:
	fy_generic_builder_destroy(gb);
	free(s.xfail);
	free(xtext);
	free(text);
	return rc;
}
