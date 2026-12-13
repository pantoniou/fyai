/*
 * fyai_imgconv.h - external programs that turn an image into a PNG
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * The terminal draws PNG only (kitty graphics). fyai hands another type to an
 * external converter, so that it links no decoder. This changes only what the
 * terminal shows: the attachment, and what the model reads, stay the same.
 * The converters are data: data/converters.yaml, or media/converters.
 */
#ifndef FYAI_IMGCONV_H
#define FYAI_IMGCONV_H

#include <stdbool.h>
#include <stddef.h>

#include <libfyaml/libfyaml-generic.h>

#include "fyai_media.h"

struct fyai_ctx;
struct fyai_cfg;

/*
 * One converter. @command is a shell command that reads the image on standard
 * input and writes a PNG to standard output; {size} in it is the most pixels
 * of a side. The strings belong to the table that holds the converter.
 */
struct fyai_imgconv {
	const char *name;	/* what media/convert names */
	const char *program;	/* found on PATH: the probe */
	fy_generic types;	/* the media types it reads: a sequence */
	const char *command;
};

/*
 * The converters in force: media/converters when the configuration has it,
 * else the built-in list. A sequence of mappings, or the empty sequence.
 */
fy_generic fyai_imgconv_table(struct fyai_cfg *cfg);
/* Read @entry of a table into @c. False when it lacks a field. */
bool fyai_imgconv_load(fy_generic entry, struct fyai_imgconv *c);
/* The converter named @name of @table into @c. False when none is. */
bool fyai_imgconv_find(fy_generic table, const char *name,
		       struct fyai_imgconv *c);

/* Whether @c reads the media type @type, such as "image/gif". */
bool fyai_imgconv_reads(const struct fyai_imgconv *c, const char *type);
/* The probe: whether the program of @c is an executable on PATH. */
bool fyai_imgconv_available(const struct fyai_imgconv *c);

/*
 * The command text of @command for images of at most @size pixels a side:
 * {size} replaced. A malloc'd string, or NULL.
 */
char *fyai_imgconv_command(const char *command, unsigned int size);

struct fyai_imgconv_job;

/*
 * The end of a conversion: @png is the PNG of @len bytes, valid for the call,
 * or NULL when no converter made one. The job frees itself on return.
 */
typedef void (*fyai_imgconv_done_fn)(void *userdata, const void *png,
				     size_t len);

/*
 * Convert @len bytes at @data of the media type @type to a PNG with media/convert: "off", or
 * "auto" for each converter that is available and reads @type until one makes
 * a PNG, or the name of one. Another value is a shell command of its own. The
 * programs run beside the caller, on the event loop of @ctx, which calls
 * @done one time, never from inside this call. Returns the job, or NULL, with
 * no diagnostic, when nothing can convert: the caller shows the image as
 * text, as it does without graphics.
 */
struct fyai_imgconv_job *fyai_imgconv_start(struct fyai_ctx *ctx,
					    const char *type,
					    const void *data, size_t len,
					    fyai_imgconv_done_fn done,
					    void *userdata);
/* Stop the programs of @job and free it. Do not call @done. */
void fyai_imgconv_cancel(struct fyai_imgconv_job *job);

#endif /* FYAI_IMGCONV_H */
