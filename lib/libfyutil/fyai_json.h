/*
 * fyai_json.h - JSON text of generics
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_JSON_H
#define FYAI_JSON_H

#include <stddef.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

fy_generic parse_json_string(struct fy_generic_builder *gb, const char *str);
fy_generic parse_json_string_size(struct fy_generic_builder *gb,
				  const char *str, size_t len);
const char *emit_json_string(struct fy_generic_builder *gb, fy_generic v);
const char *emit_request_body(struct fy_generic_builder *gb,
			      fy_generic request);

#endif
