/*
 * fyai_sandbox_test.c - PATH visibility, mode names and the environment
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */
#include <stdlib.h>

#include "fyai_sandbox.h"
#include "fysandbox_test.h"

#ifdef __linux__
int sandbox_path_visible(void)
{
	const struct fyai_sandbox_path allow[] = {
		{ .path = "/home/u/.cargo/bin", .mode = FYAI_SB_RO },
	};
	const char *const deny[] = { "/home/u/proj/secret" };
	const char *const hide[] = { "/home/u/proj/.fyai" };
	struct fyai_sandbox_spec spec = {
		.hide = hide, .hide_n = 1,
		.project_root = "/home/u/proj",
		.allow = allow, .allow_n = 1,
		.deny = deny, .deny_n = 1, .deny_global_n = 1,
	};
	int fail = 0;

#define CHECK(expr) do { if (!(expr)) { \
	fprintf(stderr, "FAIL: %s\n", #expr); fail = 1; } } while (0)
	CHECK(fyai_sandbox_path_visible(&spec, "/usr/bin"));
	CHECK(fyai_sandbox_path_visible(&spec, "/usr/local/bin"));
	CHECK(fyai_sandbox_path_visible(&spec, "/tmp/x"));
	CHECK(fyai_sandbox_path_visible(&spec, "/home/u/proj/node_modules/.bin"));
	CHECK(fyai_sandbox_path_visible(&spec, "/home/u/.cargo/bin"));
	CHECK(!fyai_sandbox_path_visible(&spec, "/home/u/bin"));
	CHECK(!fyai_sandbox_path_visible(&spec, "/home/u/.cargo"));
	CHECK(!fyai_sandbox_path_visible(&spec, "/home/u/proj/secret/bin"));
	CHECK(!fyai_sandbox_path_visible(&spec, "/home/u/proj/.fyai/bin"));
	CHECK(!fyai_sandbox_path_visible(&spec, "/home/u/proj-other/bin"));
	CHECK(!fyai_sandbox_path_visible(&spec, "bin"));
	CHECK(!fyai_sandbox_path_visible(&spec, ""));
	CHECK(!fyai_sandbox_path_visible(&spec, "/usr/../home/u/bin"));
#undef CHECK
	return fail;
}
#else
/* The PATH filter belongs to the Landlock confinement of Linux. */
int sandbox_path_visible(void)
{
	return FYAI_TEST_SKIP;
}
#endif

FYAI_TEST_ENTRY(sandbox, path_visible, sandbox_path_visible)
FYAI_TEST_ENTRY(sandbox, mode_names, sandbox_mode_names)
FYAI_TEST_ENTRY(sandbox, env_sanitize, sandbox_env_sanitize)

int sandbox_mode_names(void)
{
	const char *const names[] = { "rw", "ro", "edit", "append" };
	const enum fyai_sandbox_mode modes[] = {
		FYAI_SB_RW, FYAI_SB_RO, FYAI_SB_EDIT, FYAI_SB_APPEND,
	};
	enum fyai_sandbox_mode mode;
	size_t i;

	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		FYAI_TCHECK(!fyai_sandbox_mode_parse(names[i], &mode));
		FYAI_TCHECK(mode == modes[i]);
	}
	FYAI_TCHECK(fyai_sandbox_mode_parse("RW", &mode) == -1);
	FYAI_TCHECK(fyai_sandbox_mode_parse("", &mode) == -1);
	FYAI_TCHECK(fyai_sandbox_mode_parse(NULL, &mode) == -1);
	return 0;
}

/* A tool gets no credential of its parent, only the plain variables. */
int sandbox_env_sanitize(void)
{
	const char *const keep[] = { "KEPT_BY_NAME", NULL };
	char longname[FYAI_ENV_NAME_MAX + 8];

	/* The run function of this test is a process of its own. */
	FYAI_TCHECK(!setenv("PATH", "/usr/bin", 1));
	FYAI_TCHECK(!setenv("LC_TIME", "C", 1));
	FYAI_TCHECK(!setenv("OPENAI_API_KEY", "secret", 1));
	FYAI_TCHECK(!setenv("PATHX", "x", 1));
	FYAI_TCHECK(!setenv("KEPT_BY_NAME", "yes", 1));
	FYAI_TCHECK(!setenv("KEPT", "no", 1));
	FYAI_TCHECK(!fyai_env_sanitize(keep));
	FYAI_TCHECK(getenv("PATH") && getenv("LC_TIME"));
	FYAI_TCHECK(getenv("KEPT_BY_NAME"));
	FYAI_TCHECK(!getenv("OPENAI_API_KEY"));
	FYAI_TCHECK(!getenv("PATHX") && !getenv("KEPT"));

	/* A name too long to remove fails closed. */
	memset(longname, 'A', sizeof(longname) - 1);
	longname[sizeof(longname) - 1] = '\0';
	FYAI_TCHECK(!setenv(longname, "x", 1));
	FYAI_TCHECK(fyai_env_sanitize(NULL) == -1);
	FYAI_TCHECK(!getenv("KEPT_BY_NAME"));
	return 0;
}
