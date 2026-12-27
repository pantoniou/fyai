/* SPDX-License-Identifier: MIT */
#ifndef FYAI_SCHEMA_H
#define FYAI_SCHEMA_H

#include <stdbool.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>
#include <libfyaml/libfyaml-util.h>

/*
 * Validate @instance against @schema (a JSON Schema draft 2020-12 subset),
 * using libfyaml generics as the data model. Returns a report mapping in the
 * same convention as fyai_config_validate_report:
 *
 *   { result: "ok" }  on success, or
 *   { result: "failed", problems: [ "path: message", ... ] }  on failure.
 *
 * Problems carry a path prefix (e.g. "questions/0/options/1/label: expected
 * string") so the caller can point at the failing node. All strings are
 * interned in @gb. Standardized but unsupported keywords fail validation with
 * a specific diagnostic; annotations and provider extension keywords are
 * accepted. See doc/schema-validator-plan.md for the exact support contract.
 */
fy_generic fyai_schema_validate(struct fy_generic_builder *gb,
				fy_generic schema,
				fy_generic instance)
	FY_EXPORT;

/*
 * The same with @resources, a mapping of URI to schema, for the references of
 * @schema to other documents. A reference is never fetched.
 */
fy_generic fyai_schema_validate_with(struct fy_generic_builder *gb,
				     fy_generic schema, fy_generic instance,
				     fy_generic resources)
	FY_EXPORT;

/* True iff the report's result is "ok". */
static inline bool fyai_schema_valid(fy_generic report)
{
	return fy_equal(fy_get(report, "result"), "ok");
}

/* Return the report problems as an allocated string, or NULL. */
char *fyai_schema_report_string(fy_generic report)
	FY_EXPORT;

#endif
