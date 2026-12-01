/* SPDX-License-Identifier: MIT */
#ifndef FYAI_EVENT_FMT_H
#define FYAI_EVENT_FMT_H

#include <stddef.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

/*
 * An event is a line of text for the model: "[KIND 'NAME' TAIL]", then an
 * optional body. Write one as Markdown for the user: the kind in bold, the
 * name in code, the tail, and the body under them. The answers of a question
 * are listed as the answer of the ask_user tool is. Returns a malloc'd string,
 * or NULL for a text that is not an event, which is shown as it is. The model
 * always gets the text as it is. Renders source payloads as YAML wrapped to
 * @width columns (0 defaults to 80), honoring optional kind `render`
 * templates (see doc/event-sources-sdd.md).
 */
char *fyai_event_pretty(const char *text, int width);

/*
 * Convert JSON payload @text (of @len bytes) into pretty-printed YAML wrapped
 * for @width columns. Returns a malloc'd string with no trailing newline, or
 * NULL if @text is not valid non-null JSON.
 */
char *fyai_event_yaml(const char *text, size_t len, int width);

/*
 * Format @age seconds as a truncated human-readable duration ("40 s",
 * "5 min", "3 h", "2 days"). Writes at most @size bytes into @buf and
 * returns @buf.
 */
char *fyai_event_age_words(long long age, char *buf, size_t size);

/*
 * Annotate event @text with its wait duration (@age seconds) without
 * modifying the payload frame: appends " (received ... ago)" to a bracketed
 * header line, or prepends "[received ... ago]\n" otherwise. Returns a
 * malloc'd string, or NULL on allocation failure.
 */
char *fyai_event_aged_text(const char *text, long long age);

/* Format generic @data as YAML wrapped for @width columns (malloc'd). */
struct fy_generic_builder;
char *fyai_yaml_view(struct fy_generic_builder *gb, fy_generic data, int width);

#endif
