/* SPDX-License-Identifier: MIT */
#ifndef FYAI_MEMFD_H
#define FYAI_MEMFD_H

#include <stdbool.h>
#include <libfyaml/libfyaml-util.h>

/* Whether this system has anonymous memory files. */
bool fyai_memfd_available(void)
	FY_EXPORT;
/* A new one with the name @name, or -1 with errno set (ENOSYS without). */
int fyai_memfd(const char *name, bool cloexec)
	FY_EXPORT;

#endif
