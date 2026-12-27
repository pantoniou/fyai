/*
 * fyai_schema_test.c - unit tests for the JSON Schema validator
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai_schema.h"
#include "fyai_json.h"

#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(schema, type, schema_type)
FYAI_TEST_ENTRY(schema, boolean_schema, schema_boolean_schema)
FYAI_TEST_ENTRY(schema, required, schema_required)
FYAI_TEST_ENTRY(schema, additional_properties_false, schema_additional_properties_false)
FYAI_TEST_ENTRY(schema, additional_properties_schema, schema_additional_properties_schema)
FYAI_TEST_ENTRY(schema, pattern_properties, schema_pattern_properties)
FYAI_TEST_ENTRY(schema, dependencies, schema_dependencies)
FYAI_TEST_ENTRY(schema, enum, schema_enum)
FYAI_TEST_ENTRY(schema, const, schema_const)
FYAI_TEST_ENTRY(schema, any_of, schema_any_of)
FYAI_TEST_ENTRY(schema, all_of, schema_all_of)
FYAI_TEST_ENTRY(schema, one_of, schema_one_of)
FYAI_TEST_ENTRY(schema, not, schema_not)
FYAI_TEST_ENTRY(schema, conditional, schema_conditional)
FYAI_TEST_ENTRY(schema, local_ref, schema_local_ref)
FYAI_TEST_ENTRY(schema, unsupported_keywords, schema_unsupported_keywords)
FYAI_TEST_ENTRY(schema, string_bounds, schema_string_bounds)
FYAI_TEST_ENTRY(schema, pattern, schema_pattern)
FYAI_TEST_ENTRY(schema, numeric_bounds, schema_numeric_bounds)
FYAI_TEST_ENTRY(schema, multiple_of, schema_multiple_of)
FYAI_TEST_ENTRY(schema, property_bounds, schema_property_bounds)
FYAI_TEST_ENTRY(schema, items, schema_items)
FYAI_TEST_ENTRY(schema, prefix_items, schema_prefix_items)
FYAI_TEST_ENTRY(schema, unique_items, schema_unique_items)
FYAI_TEST_ENTRY(schema, contains, schema_contains)
FYAI_TEST_ENTRY(schema, property_names, schema_property_names)
FYAI_TEST_ENTRY(schema, nested, schema_nested)
FYAI_TEST_ENTRY(schema, non_standard_type, schema_non_standard_type)
FYAI_TEST_ENTRY(schema, format_uri, schema_format_uri)
FYAI_TEST_ENTRY(schema, problem_collection, schema_problem_collection)

struct schema_ctx {
	struct fy_generic_builder *gb;
};

static fy_generic parse(struct schema_ctx *ctx, const char *json)
{
	fy_generic v;

	v = fyut_parse_json_string(ctx->gb, json);
	if (fy_is_invalid(v)) {
		fprintf(stderr, "failed to parse fixture: %s\n", json);
		exit(1);
	}
	return v;
}

static fy_generic schema(struct schema_ctx *ctx, const char *json)
{
	return parse(ctx, json);
}

static fy_generic instance(struct schema_ctx *ctx, const char *json)
{
	return parse(ctx, json);
}

static fy_generic validate(struct schema_ctx *ctx, fy_generic sch,
			   fy_generic inst)
{
	return fyai_schema_validate(ctx->gb, sch, inst);
}

static void must_pass(struct schema_ctx *ctx, const char *label, fy_generic sch,
		      fy_generic inst)
{
	fy_generic report = validate(ctx, sch, inst);
	char *problems;

	if (!fyai_schema_valid(report)) {
		problems = fyai_schema_report_string(report);
		fprintf(stderr, "FAIL %s: expected valid: %s\n", label,
			problems ? problems : "");
		free(problems);
		exit(1);
	}
}

static void must_fail(struct schema_ctx *ctx, const char *label, fy_generic sch,
		      fy_generic inst)
{
	fy_generic report = validate(ctx, sch, inst);
	if (fyai_schema_valid(report)) {
		fprintf(stderr, "FAIL %s: expected invalid\n", label);
		exit(1);
	}
}

/* must fail and the problem string must contain @substr */
static void must_fail_containing(struct schema_ctx *ctx, const char *label,
				 fy_generic sch, fy_generic inst,
				 const char *substr)
{
	fy_generic report = validate(ctx, sch, inst);
	fy_generic problems, p;

	if (fyai_schema_valid(report)) {
		fprintf(stderr, "FAIL %s: expected invalid\n", label);
		exit(1);
	}
	problems = fy_get(report, "problems", fy_seq_empty);
	fy_foreach(p, problems) {
		if (strstr(fy_castp(&p, ""), substr))
			return;
	}
	fprintf(stderr, "FAIL %s: no problem containing '%s'\n", label, substr);
	exit(1);
}

/* ---- tests ---- */

static void test_type(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"type\":\"string\"}");
	must_pass(ctx, "type/string", s, instance(ctx, "\"hello\""));
	must_fail(ctx, "type/string-not", s, instance(ctx, "42"));

	s = schema(ctx, "{\"type\":\"integer\"}");
	must_pass(ctx, "type/int", s, instance(ctx, "42"));
	must_pass(ctx, "type/integral-float", s, instance(ctx, "42.0"));
	must_fail(ctx, "type/fractional-float", s, instance(ctx, "1.5"));
	must_fail(ctx, "type/int-not", s, instance(ctx, "\"x\""));

	s = schema(ctx, "{\"type\":\"number\"}");
	must_pass(ctx, "type/number-int", s, instance(ctx, "42"));
	must_pass(ctx, "type/number-float", s, instance(ctx, "3.14"));
	must_fail(ctx, "type/number-not", s, instance(ctx, "\"x\""));

	s = schema(ctx, "{\"type\":\"boolean\"}");
	must_pass(ctx, "type/bool", s, instance(ctx, "true"));
	must_fail(ctx, "type/bool-not", s, instance(ctx, "\"x\""));

	s = schema(ctx, "{\"type\":\"object\"}");
	must_pass(ctx, "type/object", s, instance(ctx, "{\"a\":1}"));
	must_fail(ctx, "type/object-not", s, instance(ctx, "[1]"));

	s = schema(ctx, "{\"type\":\"array\"}");
	must_pass(ctx, "type/array", s, instance(ctx, "[1]"));
	must_fail(ctx, "type/array-not", s, instance(ctx, "{\"a\":1}"));

	s = schema(ctx, "{\"type\":\"null\"}");
	must_pass(ctx, "type/null", s, instance(ctx, "null"));
	must_fail(ctx, "type/null-not", s, instance(ctx, "42"));

	/* array of types */
	s = schema(ctx, "{\"type\":[\"string\",\"integer\"]}");
	must_pass(ctx, "type/array-str", s, instance(ctx, "\"hi\""));
	must_pass(ctx, "type/array-int", s, instance(ctx, "42"));
	must_fail(ctx, "type/array-bool", s, instance(ctx, "true"));
}

static void test_boolean_schema(struct schema_ctx *ctx)
{
	fy_generic s;

	must_pass(ctx, "boolean-schema/true", schema(ctx, "true"),
		  instance(ctx, "42"));
	must_fail(ctx, "boolean-schema/false", schema(ctx, "false"),
		  instance(ctx, "42"));

	s = schema(ctx, "{\"type\":\"object\",\"properties\":{\"x\":false}}");
	must_fail(ctx, "boolean-schema/property", s,
		  instance(ctx, "{\"x\":1}"));

	s = schema(ctx, "{\"type\":\"array\",\"items\":false}");
	must_pass(ctx, "boolean-schema/empty-items", s, instance(ctx, "[]"));
	must_fail(ctx, "boolean-schema/items", s, instance(ctx, "[1]"));

	s = schema(ctx, "{\"type\":\"object\",\"additionalProperties\":false}");
	must_fail(ctx, "boolean-schema/additional-property", s,
		  instance(ctx, "{\"x\":1}"));

	s = schema(ctx, "{\"not\":false}");
	must_pass(ctx, "boolean-schema/not", s, instance(ctx, "1"));

	s = schema(ctx, "{\"type\":\"object\",\"propertyNames\":false}");
	must_pass(ctx, "boolean-schema/empty-property-names", s,
		  instance(ctx, "{}"));
	must_fail(ctx, "boolean-schema/property-names", s,
		  instance(ctx, "{\"x\":1}"));
}

static void test_required(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"type\":\"object\","
		   "\"properties\":{\"a\":{\"type\":\"string\"}},"
		   "\"required\":[\"a\"]}");
	must_pass(ctx, "required/present", s, instance(ctx, "{\"a\":\"x\"}"));
	must_fail_containing(ctx, "required/missing", s,
			      instance(ctx, "{}"), "missing required key");
}

static void test_additional_properties_false(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"type\":\"object\","
		   "\"properties\":{\"a\":{\"type\":\"string\"}},"
		   "\"additionalProperties\":false}");
	must_pass(ctx, "addl/exact", s, instance(ctx, "{\"a\":\"x\"}"));
	must_fail_containing(ctx, "addl/extra", s,
			     instance(ctx, "{\"a\":\"x\",\"b\":1}"),
			     "additional property");
}

static void test_additional_properties_schema(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"type\":\"object\","
		   "\"properties\":{\"a\":{\"type\":\"string\"}},"
		   "\"additionalProperties\":{\"type\":\"integer\"}}");
	must_pass(ctx, "addl-schema/valid", s,
		  instance(ctx, "{\"a\":\"x\",\"b\":1}"));
	must_fail(ctx, "addl-schema/invalid", s,
		  instance(ctx, "{\"a\":\"x\",\"b\":\"nope\"}"));
}

static void test_pattern_properties(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"type\":\"object\",\"patternProperties\":{"
		   "\"^x-\":{\"type\":\"integer\"}},"
		   "\"additionalProperties\":false}");
	must_pass(ctx, "patternProperties/pass", s,
		  instance(ctx, "{\"x-one\":1}"));
	must_fail(ctx, "patternProperties/type", s,
		  instance(ctx, "{\"x-one\":\"no\"}"));
	must_fail_containing(ctx, "patternProperties/additional", s,
			     instance(ctx, "{\"other\":1}"),
			     "additional property");

	s = schema(ctx, "{\"type\":\"object\",\"properties\":{"
		   "\"x\":{\"minimum\":0}},\"patternProperties\":{"
		   "\"^x$\":{\"maximum\":10}}}");
	must_pass(ctx, "patternProperties/both", s, instance(ctx, "{\"x\":5}"));
	must_fail(ctx, "patternProperties/both-properties", s,
		  instance(ctx, "{\"x\":-1}"));
	must_fail(ctx, "patternProperties/both-pattern", s,
		  instance(ctx, "{\"x\":11}"));
}

static void test_dependencies(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"type\":\"object\",\"dependentRequired\":{"
		   "\"credit_card\":[\"billing_address\"]}}");
	must_pass(ctx, "dependentRequired/absent", s, instance(ctx, "{}"));
	must_pass(ctx, "dependentRequired/present", s,
		  instance(ctx,
			   "{\"credit_card\":1,\"billing_address\":\"x\"}"));
	must_fail_containing(ctx, "dependentRequired/missing", s,
			     instance(ctx, "{\"credit_card\":1}"),
			     "requires key");

	s = schema(ctx, "{\"type\":\"object\",\"dependentSchemas\":{"
		   "\"name\":{\"required\":[\"age\"]}}}");
	must_pass(ctx, "dependentSchemas/absent", s, instance(ctx, "{}"));
	must_pass(ctx, "dependentSchemas/present", s,
		  instance(ctx, "{\"name\":\"n\",\"age\":1}"));
	must_fail(ctx, "dependentSchemas/fail", s,
		  instance(ctx, "{\"name\":\"n\"}"));
}

static void test_enum(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"enum\":[\"red\",\"green\",\"blue\"]}");
	must_pass(ctx, "enum/in", s, instance(ctx, "\"green\""));
	must_fail(ctx, "enum/out", s, instance(ctx, "\"purple\""));
}

static void test_const(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"const\":42}");
	must_pass(ctx, "const/equal", s, instance(ctx, "42"));
	must_fail(ctx, "const/unequal", s, instance(ctx, "43"));
}

static void test_any_of(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"anyOf\":[{\"type\":\"string\"},"
		   "{\"type\":\"integer\"}]}");
	must_pass(ctx, "anyOf/string", s, instance(ctx, "\"hi\""));
	must_pass(ctx, "anyOf/int", s, instance(ctx, "42"));
	must_fail(ctx, "anyOf/none", s, instance(ctx, "true"));
}

static void test_all_of(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"allOf\":[{\"type\":\"object\"},"
		   "{\"required\":[\"a\"]}]}");
	must_pass(ctx, "allOf/pass", s, instance(ctx, "{\"a\":1}"));
	must_fail(ctx, "allOf/fail", s, instance(ctx, "{\"b\":1}"));
	must_fail_containing(ctx, "allOf/problem", s,
			     instance(ctx, "{\"b\":1}"),
			     "missing required key 'a'");
	s = schema(ctx,
		   "{\"allOf\":[{\"if\":{\"properties\":{\"k\":{\"const\":\"x\"}}},"
		   "\"then\":{\"required\":[\"summary\"]}}]}");
	must_fail_containing(ctx, "allOf/if-then", s,
			     instance(ctx, "{\"k\":\"x\"}"),
			     "missing required key 'summary'");
}

static void test_one_of(struct schema_ctx *ctx)
{
	fy_generic s;

	/* exactly one matches */
	s = schema(ctx, "{\"oneOf\":[{\"type\":\"string\"},"
		   "{\"type\":\"integer\"}]}");
	must_pass(ctx, "oneOf/one", s, instance(ctx, "\"hi\""));
	must_pass(ctx, "oneOf/one-int", s, instance(ctx, "42"));

	/* both match => fail */
	s = schema(ctx, "{\"oneOf\":[{\"type\":\"string\"},"
		   "{\"type\":\"string\"}]}");
	must_fail_containing(ctx, "oneOf/two", s, instance(ctx, "\"x\""),
			     "matched 2 branches");

	/* zero match => fail */
	s = schema(ctx, "{\"oneOf\":[{\"type\":\"string\"}]}");
	must_fail_containing(ctx, "oneOf/zero", s, instance(ctx, "true"),
			     "matched 0 branches");
}

static void test_not(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"not\":{\"type\":\"string\"}}");
	must_fail(ctx, "not/match", s, instance(ctx, "\"hi\""));
	must_pass(ctx, "not/nomatch", s, instance(ctx, "42"));
}

static void test_conditional(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"type\":\"object\",\"if\":{\"properties\":{"
		   "\"kind\":{\"const\":\"number\"}},\"required\":[\"kind\"]},"
		   "\"then\":{\"properties\":{\"value\":{\"type\":\"number\"}},"
		   "\"required\":[\"value\"]},\"else\":{\"properties\":{"
		   "\"value\":{\"type\":\"string\"}},\"required\":[\"value\"]}}");
	must_pass(ctx, "conditional/then", s,
		  instance(ctx, "{\"kind\":\"number\",\"value\":1}"));
	must_fail(ctx, "conditional/then-fail", s,
		  instance(ctx, "{\"kind\":\"number\",\"value\":\"x\"}"));
	must_pass(ctx, "conditional/else", s,
		  instance(ctx, "{\"kind\":\"text\",\"value\":\"x\"}"));
	must_fail(ctx, "conditional/else-fail", s,
		  instance(ctx, "{\"kind\":\"text\",\"value\":1}"));
}

static void test_local_ref(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"$defs\":{\"positive\":{\"type\":\"integer\","
		   "\"minimum\":1}},\"$ref\":\"#/$defs/positive\"}");
	must_pass(ctx, "ref/basic", s, instance(ctx, "2"));
	must_fail(ctx, "ref/basic-fail", s, instance(ctx, "0"));

	s = schema(ctx, "{\"$defs\":{\"a/b~c\":{\"const\":1}},"
		   "\"$ref\":\"#/$defs/a~1b~0c\"}");
	must_pass(ctx, "ref/escaped", s, instance(ctx, "1"));
	must_fail(ctx, "ref/escaped-fail", s, instance(ctx, "2"));

	s = schema(ctx, "{\"$defs\":{\"\":{\"type\":\"string\"},"
		   "\"0\":{\"type\":\"integer\"}},\"anyOf\":["
		   "{\"$ref\":\"#/$defs/\"},{\"$ref\":\"#/$defs/0\"}]}");
	must_pass(ctx, "ref/empty-key", s, instance(ctx, "\"x\""));
	must_pass(ctx, "ref/numeric-map-key", s, instance(ctx, "1"));

	s = schema(ctx, "{\"$defs\":[{\"type\":\"boolean\"}],"
		   "\"$ref\":\"#/$defs/0\"}");
	must_pass(ctx, "ref/sequence-index", s, instance(ctx, "true"));
	must_fail(ctx, "ref/sequence-index-fail", s, instance(ctx, "0"));

	s = schema(ctx, "{\"$ref\":\"#/$defs/missing\",\"$defs\":{}}");
	must_fail_containing(ctx, "ref/unresolved", s, instance(ctx, "1"),
			     "unresolved local $ref");

	s = schema(ctx, "{\"$ref\":\"#\"}");
	must_fail_containing(ctx, "ref/cycle", s, instance(ctx, "1"),
			     "recursion limit");

	s = schema(ctx, "{\"$ref\":\"https://example.com/schema\"}");
	must_fail_containing(ctx, "ref/external", s, instance(ctx, "1"),
			     "external $ref is unsupported");

	s = schema(ctx, "{\"$ref\":\"#named\"}");
	must_fail_containing(ctx, "ref/anchor", s, instance(ctx, "1"),
			     "anchor $ref is unsupported");
}

static void test_unsupported_keywords(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"unevaluatedProperties\":false}");
	must_fail_containing(ctx, "unsupported/unevaluated", s,
			     instance(ctx, "{}"),
			     "unsupported JSON Schema keyword 'unevaluatedProperties'");

	s = schema(ctx, "{\"$id\":\"https://example.com/schema\"}");
	must_fail_containing(ctx, "unsupported/id", s, instance(ctx, "1"),
			     "unsupported JSON Schema keyword '$id'");

	s = schema(ctx, "{\"properties\":{\"absent\":{"
		   "\"unevaluatedItems\":false}}}");
	must_fail_containing(ctx, "unsupported/unvisited-branch", s,
			     instance(ctx, "{}"),
			     "<schema>/properties/absent");

	/* Annotations and provider extension keywords remain permissible. */
	s = schema(ctx, "{\"description\":\"x\",\"x-provider-option\":true}");
	must_pass(ctx, "unsupported/extensions-accepted", s,
		  instance(ctx, "1"));
}

static void test_string_bounds(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx,
		   "{\"type\":\"string\",\"minLength\":2,\"maxLength\":4}");
	must_pass(ctx, "len/in-range", s, instance(ctx, "\"abc\""));
	must_pass(ctx, "len/min", s, instance(ctx, "\"ab\""));
	must_pass(ctx, "len/max", s, instance(ctx, "\"abcd\""));
	must_fail_containing(ctx, "len/too-short", s, instance(ctx, "\"a\""),
			     "minLength");
	must_fail_containing(ctx, "len/too-long", s, instance(ctx, "\"abcde\""),
			     "maxLength");

	s = schema(ctx,
		   "{\"type\":\"string\",\"minLength\":1,\"maxLength\":1}");
	must_pass(ctx, "len/unicode-codepoint", s, instance(ctx, "\"é\""));
}

static void test_pattern(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"type\":\"string\",\"pattern\":\"^[a-z]+$\"}");
	must_pass(ctx, "pattern/match", s, instance(ctx, "\"hello\""));
	must_fail_containing(ctx, "pattern/miss", s,
			     instance(ctx, "\"Hello1\""),
			     "pattern");
}

static void test_numeric_bounds(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"type\":\"number\",\"minimum\":0,\"maximum\":100}");
	must_pass(ctx, "num/in-range", s, instance(ctx, "50"));
	must_pass(ctx, "num/min", s, instance(ctx, "0"));
	must_pass(ctx, "num/max", s, instance(ctx, "100"));
	must_fail_containing(ctx, "num/below", s, instance(ctx, "-1"),
			     "minimum");
	must_fail_containing(ctx, "num/above", s, instance(ctx, "101"),
			     "maximum");

	s = schema(ctx, "{\"type\":\"number\","
		   "\"exclusiveMinimum\":0,\"exclusiveMaximum\":100}");
	must_pass(ctx, "excl/in-range", s, instance(ctx, "50"));
	must_fail_containing(ctx, "excl/at-min", s, instance(ctx, "0"),
			     "exclusiveMinimum");
	must_fail_containing(ctx, "excl/at-max", s, instance(ctx, "100"),
			     "exclusiveMaximum");
}

static void test_multiple_of(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"type\":\"integer\",\"multipleOf\":3}");
	must_pass(ctx, "multipleOf/integer", s, instance(ctx, "12"));
	must_fail_containing(ctx, "multipleOf/integer-fail", s,
			     instance(ctx, "10"),
			     "multiple");

	s = schema(ctx, "{\"type\":\"number\",\"multipleOf\":0.1}");
	must_pass(ctx, "multipleOf/decimal", s, instance(ctx, "0.3"));
	must_fail(ctx, "multipleOf/decimal-fail", s, instance(ctx, "0.35"));
}

static void test_property_bounds(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"type\":\"object\",\"minProperties\":1,"
		   "\"maxProperties\":2}");
	must_pass(ctx, "properties/min", s, instance(ctx, "{\"a\":1}"));
	must_pass(ctx, "properties/max", s, instance(ctx, "{\"a\":1,\"b\":2}"));
	must_fail_containing(ctx, "properties/too-few", s, instance(ctx, "{}"),
			     "minProperties");
	must_fail_containing(ctx, "properties/too-many", s,
			     instance(ctx, "{\"a\":1,\"b\":2,\"c\":3}"),
			     "maxProperties");
}

static void test_items(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx,
		   "{\"type\":\"array\",\"items\":{\"type\":\"integer\"}}");
	must_pass(ctx, "items/all-valid", s, instance(ctx, "[1,2,3]"));
	must_fail_containing(ctx, "items/one-invalid", s,
			     instance(ctx, "[1,\"x\",3]"),
			     "type mismatch");
}

static void test_prefix_items(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"type\":\"array\",\"prefixItems\":["
		   "{\"type\":\"string\"},{\"type\":\"integer\"}],"
		   "\"items\":{\"type\":\"boolean\"}}");
	must_pass(ctx, "prefixItems/pass", s,
		  instance(ctx, "[\"x\",1,true,false]"));
	must_fail(ctx, "prefixItems/first", s, instance(ctx, "[1,1]"));
	must_fail(ctx, "prefixItems/second", s,
		  instance(ctx, "[\"x\",\"no\"]"));
	must_fail(ctx, "prefixItems/items", s, instance(ctx, "[\"x\",1,2]"));

	s = schema(ctx, "{\"type\":\"array\",\"prefixItems\":[true],"
		   "\"items\":false}");
	must_pass(ctx, "prefixItems/closed-pass", s, instance(ctx, "[1]"));
	must_fail(ctx, "prefixItems/closed-fail", s, instance(ctx, "[1,2]"));
}

static void test_unique_items(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"type\":\"array\",\"uniqueItems\":true}");
	must_pass(ctx, "uniqueItems/pass", s, instance(ctx, "[1,2,{\"a\":1}]"));
	must_fail_containing(ctx, "uniqueItems/scalar", s,
			     instance(ctx, "[1,2,1]"),
			     "not unique");
	must_fail_containing(ctx, "uniqueItems/numeric-equality", s,
			     instance(ctx, "[1,1.0]"), "not unique");
	must_fail_containing(ctx, "uniqueItems/structural", s,
			     instance(ctx, "[{\"a\":1},{\"a\":1}]"),
			     "not unique");
	must_fail_containing(ctx, "uniqueItems/structural-numeric", s,
			     instance(ctx, "[{\"a\":1},{\"a\":1.0}]"),
			     "not unique");
}

static void test_contains(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx,
		   "{\"type\":\"array\",\"contains\":{\"type\":\"integer\"}}");
	must_pass(ctx, "contains/default-min", s, instance(ctx, "[\"x\",1]"));
	must_fail_containing(ctx, "contains/default-min-fail", s,
			     instance(ctx, "[\"x\",true]"), "contains matched");

	s = schema(ctx,
		   "{\"type\":\"array\",\"contains\":{\"type\":\"integer\"},"
		   "\"minContains\":2,\"maxContains\":3}");
	must_pass(ctx, "contains/range", s, instance(ctx, "[1,2,\"x\"]"));
	must_fail(ctx, "contains/too-few", s, instance(ctx, "[1,\"x\"]"));
	must_fail(ctx, "contains/too-many", s, instance(ctx, "[1,2,3,4]"));

	s = schema(ctx,
		   "{\"type\":\"array\",\"contains\":false,\"minContains\":0}");
	must_pass(ctx, "contains/boolean-min-zero", s, instance(ctx, "[1,2]"));
}

static void test_property_names(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"type\":\"object\","
		   "\"propertyNames\":{\"type\":\"string\"}}");
	must_pass(ctx, "propNames/valid", s, instance(ctx, "{\"any-key\":1}"));

	/* All JSON keys are strings, so this always passes; test a pattern. */
	s = schema(ctx, "{\"type\":\"object\","
		   "\"propertyNames\":{\"type\":\"string\","
		   "\"pattern\":\"^[a-z]+$\"}}");
	must_pass(ctx, "propNames/pattern-ok", s, instance(ctx, "{\"abc\":1}"));
	must_fail_containing(ctx, "propNames/pattern-bad", s,
			     instance(ctx, "{\"ABC\":1}"), "propertyNames");
}

static void test_nested(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"type\":\"object\","
		   "\"properties\":{\"items\":{\"type\":\"array\","
		   "\"items\":{\"type\":\"object\","
		   "\"properties\":{\"name\":{\"type\":\"string\"}},"
		   "\"required\":[\"name\"]}}}}");
	must_pass(ctx, "nested/valid", s,
		  instance(ctx,
			   "{\"items\":[{\"name\":\"a\"},{\"name\":\"b\"}]}"));
	must_fail_containing(ctx, "nested/missing", s,
			     instance(ctx, "{\"items\":[{\"name\":\"a\"},{}]}"),
			     "missing required key");
}

static void test_non_standard_type(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"type\":\"custom\"}");
	must_pass(ctx, "custom/string", s, instance(ctx, "\"anything\""));
	must_pass(ctx, "custom/object", s, instance(ctx, "{\"a\":1}"));
	must_pass(ctx, "custom/array", s, instance(ctx, "[1,2]"));
	must_pass(ctx, "custom/number", s, instance(ctx, "42"));
}

static void test_format_uri(struct schema_ctx *ctx)
{
	fy_generic s;

	s = schema(ctx, "{\"type\":\"string\",\"format\":\"uri\"}");
	must_pass(ctx, "uri/valid", s,
		  instance(ctx, "\"https://example.com\""));
	must_fail_containing(ctx, "uri/invalid", s,
			     instance(ctx, "\"not a uri\""),
			     "format");
	must_fail_containing(ctx, "uri/numeric-scheme", s,
			     instance(ctx, "\"1:test\""),
			     "format");
	must_fail_containing(ctx, "uri/punctuation-scheme", s,
			     instance(ctx, "\"+:test\""),
			     "format");
}

static void test_problem_collection(struct schema_ctx *ctx)
{
	fy_generic s, report, problems;
	size_t count;

	/* Two errors: missing required key + wrong type */
	s = schema(ctx, "{\"type\":\"object\","
		   "\"properties\":{\"a\":{\"type\":\"string\"}},"
		   "\"required\":[\"a\",\"b\"]}");
	report = validate(ctx, s, instance(ctx, "{\"a\":1}"));
	if (fyai_schema_valid(report)) {
		fprintf(stderr, "FAIL problem_collection: expected invalid\n");
		exit(1);
	}
	problems = fy_get(report, "problems", fy_seq_empty);
	count = fy_len(problems);
	if (count < 2) {
		fprintf(stderr,
			"FAIL problem_collection: expected >=2 problems, got %zu\n",
			count);
		exit(1);
	}
}

/* Run one test with an isolated generic builder. */

static int schema_run(void (*testfn)(struct schema_ctx *ctx))
{
	struct schema_ctx ctx;
	struct fy_generic_builder_cfg gb_cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};

	ctx.gb = fy_generic_builder_create(&gb_cfg);
	if (!ctx.gb)
		return 1;

	testfn(&ctx);

	fy_generic_builder_destroy(ctx.gb);
	return 0;
}

int schema_type(void)
{
	return schema_run(test_type);
}

int schema_boolean_schema(void)
{
	return schema_run(test_boolean_schema);
}

int schema_required(void)
{
	return schema_run(test_required);
}

int schema_additional_properties_false(void)
{
	return schema_run(test_additional_properties_false);
}

int schema_additional_properties_schema(void)
{
	return schema_run(test_additional_properties_schema);
}

int schema_pattern_properties(void)
{
	return schema_run(test_pattern_properties);
}

int schema_dependencies(void)
{
	return schema_run(test_dependencies);
}

int schema_enum(void)
{
	return schema_run(test_enum);
}

int schema_const(void)
{
	return schema_run(test_const);
}

int schema_any_of(void)
{
	return schema_run(test_any_of);
}

int schema_all_of(void)
{
	return schema_run(test_all_of);
}

int schema_one_of(void)
{
	return schema_run(test_one_of);
}

int schema_not(void)
{
	return schema_run(test_not);
}

int schema_conditional(void)
{
	return schema_run(test_conditional);
}

int schema_local_ref(void)
{
	return schema_run(test_local_ref);
}

int schema_unsupported_keywords(void)
{
	return schema_run(test_unsupported_keywords);
}

int schema_string_bounds(void)
{
	return schema_run(test_string_bounds);
}

int schema_pattern(void)
{
	return schema_run(test_pattern);
}

int schema_numeric_bounds(void)
{
	return schema_run(test_numeric_bounds);
}

int schema_multiple_of(void)
{
	return schema_run(test_multiple_of);
}

int schema_property_bounds(void)
{
	return schema_run(test_property_bounds);
}

int schema_items(void)
{
	return schema_run(test_items);
}

int schema_prefix_items(void)
{
	return schema_run(test_prefix_items);
}

int schema_unique_items(void)
{
	return schema_run(test_unique_items);
}

int schema_contains(void)
{
	return schema_run(test_contains);
}

int schema_property_names(void)
{
	return schema_run(test_property_names);
}

int schema_nested(void)
{
	return schema_run(test_nested);
}

int schema_non_standard_type(void)
{
	return schema_run(test_non_standard_type);
}

int schema_format_uri(void)
{
	return schema_run(test_format_uri);
}

int schema_problem_collection(void)
{
	return schema_run(test_problem_collection);
}
