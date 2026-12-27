/*
 * fyai_test.h - assertions for the unit tests
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 *
 * assert() is compiled out under -DNDEBUG, which the Release build sets. A
 * test whose checks vanish in Release still links and still runs, so it
 * reports success without having verified anything. FYAI_TCHECK() is an
 * ordinary if/abort instead of an assert, so a check costs the same in every
 * build type and cannot be configured away.
 *
 * It is still not a place to put work: the condition is a predicate, and the
 * operation under test belongs in a local above it, exactly as
 * fyai_error_check() requires of the tree proper.
 */

#ifndef FYAI_TEST_H
#define FYAI_TEST_H

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/*
 * A child that ends with _exit() writes no coverage counts: it calls this
 * first.
 */
#ifdef FYAI_COVERAGE
extern void __gcov_dump(void);
#define fyai_test_coverage_flush() __gcov_dump()
#else
#define fyai_test_coverage_flush() do { } while (0)
#endif

#define FYAI_TCHECK(cond)						\
	do {								\
		if (!(cond)) {						\
			fprintf(stderr, "%s:%d: %s: check failed: %s\n",	\
				__FILE__, __LINE__, __func__, #cond);	\
			abort();					\
		}							\
	} while (0)

/*
 * Format a path into @buf. A truncated path names another file, and a test
 * that removes it removes the wrong one, so truncation fails the test.
 */
static inline __attribute__((format(printf, 3, 4)))
void fyai_test_path(char *buf, size_t size, const char *fmt, ...)
{
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(buf, size, fmt, ap);
	va_end(ap);
	FYAI_TCHECK(n >= 0 && (size_t)n < size);
}

#endif
