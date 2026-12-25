/*
 * fyai_remote_key.c - the key of `fyai serve` and its commands
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "fyai.h"
#include "fyai_cmd_int.h"
#include "fyai_remote_int.h"
#include "fyai_remote_key.h"
#include "fyai_tls.h"

#define FYAI_MODULE FYAIEM_REMOTE

char *fyai_tls_default_path(struct fyai_ctx *ctx)
{
	const char *home = getenv("HOME");
	char *dir = NULL, *path = NULL;
	int rc;

	fyai_error_check(ctx, home && *home, out, "no HOME for the TLS directory");
	rc = asprintf(&dir, "%s/.fyai/tls", home);
	fyai_error_check(ctx, rc >= 0, out, "cannot make the TLS directory path");
	rc = fyai_remote_mkdirs(ctx->cfg, strlen(home), dir);
	fyai_error_check(ctx, !rc, out, "cannot make '%s'", dir);
	rc = asprintf(&path, "%s/server.pem", dir);
	if (rc < 0)
		path = NULL;
	fyai_error_check(ctx, path, out, "cannot make the path of the certificate");
out:
	free(dir);
	return path;
}

/* ---- the commands --------------------------------------------------------- */

int fyai_cmd_remote_fingerprint(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	char fp[FYAI_TLS_FP_SIZE], *path = NULL;
	const char *file = fyai_cmd_arg_str(call, "file");
	struct stat st;
	int rc = -1;

	if (!file) {
		path = fyai_tls_default_path(ctx);
		if (!path)
			return -1;
		file = path;
		fyai_error_check(ctx, !stat(file, &st), out, "there is no key at '%s': "
				 "start `fyai serve --listen https://ADDRESS`, or `fyai "
				 "remote rekey`", file);
	}
	if (fyai_tls_file_fingerprint(fyai_ctx_diag(ctx), file, fp))
		goto out;
	*result = fy_mapping(call->gb, "fingerprint", fp, "file", file);
	rc = 0;
out:
	free(path);
	return rc;
}

int fyai_cmd_remote_rekey(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	fy_generic list = fy_get(call->args, "tls_name", fy_invalid);
	char fp[FYAI_TLS_FP_SIZE], *path;
	const char **names = NULL, *name;
	size_t n = 0;
	int rc = -1;

	path = fyai_tls_default_path(ctx);
	if (!path)
		return -1;
	names = calloc((fy_is_valid(list) ? fy_len(list) : 0) + 1, sizeof(*names));
	fyai_error_check(ctx, names, out, "cannot keep the TLS names");
	if (fy_is_valid(list))
		fy_foreach(name, list)
			names[n++] = name;
	if (fyai_tls_generate(fyai_ctx_diag(ctx), path, names) ||
	    fyai_tls_file_fingerprint(fyai_ctx_diag(ctx), path, fp))
		goto out;
	*result = fy_mapping(call->gb, "fingerprint", fp, "file", path);
	rc = 0;
out:
	free(names);
	free(path);
	return rc;
}
