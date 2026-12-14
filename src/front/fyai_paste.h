/*
 * fyai_paste.h - shell-quoted path and file: URI parser for bracketed pastes
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * Terminals and upload clients often paste shell-quoted file paths or file:
 * URIs instead of raw image bytes. This module unquotes those words without
 * touching the filesystem or invoking a shell.
 */
#ifndef FYAI_PASTE_H
#define FYAI_PASTE_H

#include <stddef.h>

/* Maximum number of paths accepted from a single paste. */
#define FYAI_PASTE_PATHS_MAX 16

/*
 * Split @len bytes at @text into shell-unquoted file paths. Every word must be
 * an absolute path, start with "~/", "./", or "../", or decode from a local
 * file: URI. Reject any non-path word, unterminated quote, control byte, empty
 * input, or count above FYAI_PASTE_PATHS_MAX by returning -1 so the caller
 * keeps the paste as plain text. On success, return 0 and store an array of @n
 * heap-allocated strings in @pathsp; release it with
 * fyai_paste_paths_free().
 */
int fyai_paste_paths(const char *text, size_t len, char ***pathsp, size_t *np);

void fyai_paste_paths_free(char **paths, size_t n);

#endif /* FYAI_PASTE_H */
