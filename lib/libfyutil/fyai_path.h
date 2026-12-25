/*
 * fyai_path.h - path helpers
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_PATH_H
#define FYAI_PATH_H

/* Make @path and its missing parents, with mode 0700. Returns 0 or -1. */
int fyai_mkdir_p(const char *path);

#endif
