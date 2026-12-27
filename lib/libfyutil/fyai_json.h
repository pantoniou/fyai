/*
 * fyai_json.h - JSON text of generics
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_JSON_H
#define FYAI_JSON_H

#include <stdbool.h>
#include <stddef.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>
#include <libfyaml/libfyaml-util.h>

fy_generic fyut_parse_json_string(struct fy_generic_builder *gb, const char *str)
	FY_EXPORT;
fy_generic fyut_parse_json_string_size(struct fy_generic_builder *gb,
				       const char *str, size_t len)
	FY_EXPORT;
const char *fyut_emit_json_string(struct fy_generic_builder *gb, fy_generic v)
	FY_EXPORT;
const char *fyut_emit_request_body(struct fy_generic_builder *gb,
				   fy_generic request)
	FY_EXPORT;

/* Validate a name: non-empty, <= @max bytes, alnum or in @extra. */
bool fyai_word_valid(const char *s, size_t max, const char *extra)
	FY_EXPORT;
/* Resolve RFC 6901 JSON Pointer @ptr in @doc; return fy_invalid if absent. */
fy_generic fyai_json_pointer(fy_generic doc, const char *ptr)
	FY_EXPORT;

#endif
