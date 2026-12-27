/*
 * fyai_path.h - path helpers
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_PATH_H
#define FYAI_PATH_H

#include <stdbool.h>
#include <libfyaml/libfyaml-util.h>

/* Make @path and its missing parents, with mode 0700. Returns 0 or -1. */
int fyai_mkdir_p(const char *path)
	FY_EXPORT;

/* True when @path is @root or a path under it. A '/' at the end of @root is ignored. */
bool fyai_path_beneath(const char *path, const char *root)
	FY_EXPORT;

#endif
