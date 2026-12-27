/*
 * fyai_text.h - small text helpers
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_TEXT_H
#define FYAI_TEXT_H

#include <stddef.h>

#include "fyai_buf.h"
#include <libfyaml/libfyaml-util.h>

/* Append @s to @out in single quotes, so that a shell reads it as one word. */
int fyai_shell_quote(struct fyai_buf *out, const char *s)
	FY_EXPORT;
/* Split @text in place into rows. *@rowsp is malloc'd. Return 0, or -1 when out of memory. */
int fyai_text_rows(char *text, char ***rowsp, size_t *nrowsp)
	FY_EXPORT;

#endif
