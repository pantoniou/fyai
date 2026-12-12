/*
 * fyai_imgconv.c - external programs that turn an image into a PNG
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */
#define FYAI_MODULE FYAIEM_DISPLAY
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fyai.h"
#include "fyai_buf.h"
#include "fyai_cmdjob.h"
#include "fyai_diag.h"
#include "fyai_imgconv.h"
#include "fyai_yaml_flags.h"

/* The embedded data/converters.yaml document. */
#include "embedded_converters.inc"

/* The most bytes of PNG that a converter can write. */
#define IMGCONV_OUT_MAX		(64u * 1024 * 1024)

fy_generic fyai_imgconv_table(struct fyai_cfg *cfg)
{
	fy_generic_sized_string embedded;
	fy_generic doc;

	if (fy_is_sequence(cfg->media_converters))
		return cfg->media_converters;
	if (fy_is_sequence(cfg->canned_converters))
		return cfg->canned_converters;
	embedded.data = (const char *)FYAI_EMBEDDED_CONVERTERS;
	embedded.size = FYAI_EMBEDDED_CONVERTERS_LEN;
	doc = fy_parse(cfg->gb, embedded,
		       FYAI_YAML_PARSE_FLAGS | FYOPPF_INPUT_TYPE_STRING, NULL);
	fyai_cfg_error_check(cfg, fy_is_sequence(doc), err_out,
			     "cannot parse the built-in image converters");
	cfg->canned_converters = doc;
	return doc;

err_out:
	return fy_seq_empty;
}

bool fyai_imgconv_load(fy_generic entry, struct fyai_imgconv *c)
{
	if (!fy_is_mapping(entry))
		return false;
	c->name = fy_get(entry, "name", "");
	c->program = fy_get(entry, "program", "");
	c->types = fy_get(entry, "types", fy_seq_empty);
	c->command = fy_get(entry, "command", "");
	return *c->name && *c->program && *c->command &&
	       fy_is_sequence(c->types);
}

bool fyai_imgconv_find(fy_generic table, const char *name,
		       struct fyai_imgconv *c)
{
	fy_generic entry;

	if (!name)
		return false;
	fy_foreach(entry, table)
		if (fyai_imgconv_load(entry, c) && !strcmp(c->name, name))
			return true;
	return false;
}

bool fyai_imgconv_reads(const struct fyai_imgconv *c,
			enum fyai_media_type type)
{
	const char *name = fyai_media_type_name(type), *t;
	fy_generic v;

	if (!c || !name)
		return false;
	fy_foreach(v, c->types) {
		t = fy_cast(v, "");
		if (!strcmp(t, name))
			return true;
	}
	return false;
}

bool fyai_imgconv_available(const struct fyai_imgconv *c)
{
	const char *path = getenv("PATH"), *e;
	char file[PATH_MAX];
	size_t n;
	int len;

	if (!c || !path)
		return false;
	for (; *path; path = *e ? e + 1 : e) {
		e = strchrnul(path, ':');
		n = (size_t)(e - path);
		len = snprintf(file, sizeof(file), "%.*s%s%s", (int)n, path,
			       n ? "/" : "", c->program);
		if (len >= (int)sizeof(file))
			continue;
		if (!access(file, X_OK))
			return true;
	}
	return false;
}

char *fyai_imgconv_command(const char *command, unsigned int size)
{
	struct fyai_buf b = {0};
	char digits[16];
	const char *p;
	char *s;

	if (!command)
		return NULL;
	snprintf(digits, sizeof(digits), "%u", size);
	for (p = command; *p;) {
		if (!strncmp(p, "{size}", 6)) {
			if (fyai_buf_append(&b, digits))
				goto err;
			p += 6;
		} else {
			if (fyai_buf_append_data(&b, p, 1))
				goto err;
			p++;
		}
	}
	if (fyai_buf_append_data(&b, "", 1))
		goto err;
	s = strdup(b.data);
	fyai_buf_free(&b);
	return s;
err:
	fyai_buf_free(&b);
	return NULL;
}

static bool imgconv_is_png(const char *data, size_t len)
{
	static const char magic[8] = "\x89PNG\r\n\x1a\n";

	return len > sizeof(magic) && !memcmp(data, magic, sizeof(magic));
}

/*
 * One conversion. It runs its commands one at a time until one writes a PNG:
 * between two commands the loop holds nothing of the job.
 */
struct fyai_imgconv_job {
	struct fyai_ctx *ctx;
	fyai_imgconv_done_fn done;
	void *userdata;
	char *data;			/* the image, a copy */
	size_t len;
	char **command;
	size_t ncommands, next;
	struct fyai_cmdjob *cmd;
};

void fyai_imgconv_cancel(struct fyai_imgconv_job *job)
{
	size_t i;

	if (!job)
		return;
	fyai_cmdjob_cancel(job->cmd);
	for (i = 0; i < job->ncommands; i++)
		free(job->command[i]);
	free(job->command);
	free(job->data);
	free(job);
}

static int imgconv_next(struct fyai_imgconv_job *job);

static inline struct fyai_ctx *
imgconv_job_ctx(const struct fyai_imgconv_job *job)
{
	return job->ctx;
}

/* A command ended: a PNG ends the job, else the next command goes. */
static void imgconv_ended(void *userdata, int status, const void *out,
			  size_t len)
{
	struct fyai_imgconv_job *job = userdata;
	bool ok = !status && imgconv_is_png(out, len);

	job->cmd = NULL;		/* the command job frees itself */
	if (!ok && !imgconv_next(job))
		return;
	job->done(job->userdata, ok ? out : NULL, ok ? len : 0);
	fyai_imgconv_cancel(job);
}

/* Start the next command of @job. 0, or -1 when none is left or starts. */
static int imgconv_next(struct fyai_imgconv_job *job)
{
	struct fyai_ctx *ctx = imgconv_job_ctx(job);
	long long timeout = ctx->cfg->media_convert_timeout_ms;

	while (job->next < job->ncommands) {
		job->cmd = fyai_cmdjob_start(ctx,
					     job->command[job->next++],
					     job->data, job->len,
					     IMGCONV_OUT_MAX, timeout,
					     imgconv_ended, job);
		if (job->cmd)
			return 0;
	}
	return -1;
}

/* Add the command of @c, or @mode itself, to @job. */
static int imgconv_add(struct fyai_imgconv_job *job, const char *command)
{
	struct fyai_ctx *ctx = imgconv_job_ctx(job);
	char *s = fyai_imgconv_command(command, ctx->cfg->media_convert_size);

	if (!s)
		return -1;
	job->command[job->ncommands++] = s;
	return 0;
}

struct fyai_imgconv_job *fyai_imgconv_start(struct fyai_ctx *ctx,
					    enum fyai_media_type type,
					    const void *data, size_t len,
					    fyai_imgconv_done_fn done,
					    void *userdata)
{
	struct fyai_imgconv_job *job;
	struct fyai_imgconv c, named;
	fy_generic table, entry;
	const char *mode;
	bool automatic, found;

	if (!ctx || !data || !len || !done || !fyai_media_type_name(type))
		return NULL;
	mode = ctx->cfg->media_convert;
	if (!mode || !*mode)
		mode = "auto";
	if (!strcmp(mode, "off"))
		return NULL;
	table = fyai_imgconv_table(ctx->cfg);
	job = calloc(1, sizeof(*job));
	if (!job)
		return NULL;
	job->ctx = ctx;
	job->done = done;
	job->userdata = userdata;
	job->command = calloc(fy_len(table) + 1, sizeof(*job->command));
	job->data = malloc(len);
	if (!job->command || !job->data)
		goto err;
	memcpy(job->data, data, len);
	job->len = len;
	automatic = !strcmp(mode, "auto");
	found = fyai_imgconv_find(table, mode, &named);
	if (!automatic && !found) {
		/* Not a name: a command of its own. */
		if (imgconv_add(job, mode))
			goto err;
	}
	fy_foreach(entry, table) {
		if (!(automatic || found) || !fyai_imgconv_load(entry, &c) ||
		    !fyai_imgconv_reads(&c, type) ||
		    (automatic ? !fyai_imgconv_available(&c) :
				 strcmp(c.name, named.name)))
			continue;
		if (imgconv_add(job, c.command))
			goto err;
	}
	if (imgconv_next(job))
		goto err;
	return job;
err:
	fyai_imgconv_cancel(job);
	/* A converter that does not run is not an error of the session. */
	fyai_diag_reset(fyai_ctx_diag(ctx));
	return NULL;
}
