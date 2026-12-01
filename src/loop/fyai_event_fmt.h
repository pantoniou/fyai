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
 * always gets the text as it is. The data of a source is drawn as YAML,
 * folded to @width columns (0 for 80), and a kind may name how: see the
 * `render` of a kind in doc/event-sources-sdd.md.
 */
char *fyai_event_pretty(const char *text, int width);

/*
 * The data of a source as the user reads it. @text is the data as JSON. A
 * mapping, a sequence or a scalar is drawn as YAML in a fence, and a long
 * string is folded to fit @width columns. Returns a malloc'd string without
 * a final newline, or NULL when @text is no JSON.
 */
char *fyai_event_yaml(const char *text, size_t len, int width);

/* Draw a YAML value as @fyai_event_yaml does, from a generic. */
struct fy_generic_builder;
char *fyai_yaml_view(struct fy_generic_builder *gb, fy_generic data, int width);

#endif
