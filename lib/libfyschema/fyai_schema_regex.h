/*
 * fyai_schema_regex.h - the regular expressions of a schema
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 *
 * "pattern" and "patternProperties" hold ECMAScript expressions over Unicode
 * text. The engine is QuickJS libregexp, or PCRE2 when the build asks for it
 * with FYAI_REGEX_ENGINE=pcre2. The work and the memory of a match are
 * bounded, because a schema can come from a server that nobody trusts.
 */
#ifndef FYAI_SCHEMA_REGEX_H
#define FYAI_SCHEMA_REGEX_H

#define FYAI_SCHEMA_REGEX_INVALID	(-1)	/* not a pattern of the engine */
#define FYAI_SCHEMA_REGEX_LIMIT		(-2)	/* the match exceeded a bound */

/*
 * Whether @pattern matches somewhere in the UTF-8 text @value: 1 or 0, or one
 * of the negative codes above.
 */
int fyai_schema_regex_match(const char *pattern, const char *value);

#endif
