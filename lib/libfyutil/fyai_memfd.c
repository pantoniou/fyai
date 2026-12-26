/*
 * fyai_memfd.c - anonymous memory files
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <errno.h>
#ifdef __linux__
#include <sys/mman.h>
#endif

#include "fyai_memfd.h"

bool fyai_memfd_available(void)
{
#ifdef __linux__
	return true;
#else
	return false;
#endif
}

int fyai_memfd(const char *name, bool cloexec)
{
#ifdef __linux__
	return memfd_create(name, cloexec ? MFD_CLOEXEC : 0);
#else
	(void)name;
	(void)cloexec;
	errno = ENOSYS;
	return -1;
#endif
}
