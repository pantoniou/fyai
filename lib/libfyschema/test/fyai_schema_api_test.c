/*
 * fyai_schema_api_test.c - the report, its texts and the edges of the keywords
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

#include "fyai_json.h"
#include "fyai_schema.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(schema_report, texts, schema_report_texts)
FYAI_TEST_ENTRY(schema_report, string, schema_report_joined)
FYAI_TEST_ENTRY(schema_report, paths, schema_report_paths)
FYAI_TEST_ENTRY(schema_report, structural_equality, schema_equality)
FYAI_TEST_ENTRY(schema_report, ignored_values, schema_ignored_values)
FYAI_TEST_ENTRY(schema_report, subschema_locations, schema_locations)
FYAI_TEST_ENTRY(schema_report, unsupported_list, schema_unsupported_list)
FYAI_TEST_ENTRY(schema_report, unevaluated, schema_unevaluated)
FYAI_TEST_ENTRY(schema_report, references, schema_references)
FYAI_TEST_ENTRY(schema_report, pointer_refusals, schema_pointer_refusals)
FYAI_TEST_ENTRY(schema_report, numbers_and_formats, schema_numbers)
FYAI_TEST_ENTRY(schema_report, recursion_bound, schema_depth)

static struct fy_generic_builder *report_builder(void)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fy_generic_builder *gb = fy_generic_builder_create(&cfg);

	FYAI_TCHECK(gb);
	return gb;
}

/*
 * Validate and compare the report with @want: the problems joined by "; ", or
 * NULL for a value that passes.
 */
static void expect(struct fy_generic_builder *gb, const char *schema,
		   const char *instance, const char *want)
{
	fy_generic s, i, report;
	char *got;

	s = fyut_parse_json_string(gb, schema);
	i = fyut_parse_json_string(gb, instance);
	FYAI_TCHECK(fy_is_valid(s) && fy_is_valid(i));
	report = fyai_schema_validate(gb, s, i);
	got = fyai_schema_report_string(report);
	if (!want != !got || (want && strcmp(want, got)))
		fprintf(stderr, "%s with %s\n  want: %s\n  got:  %s\n", schema,
			instance, want ? want : "(valid)",
			got ? got : "(valid)");
	FYAI_TCHECK(want ? got && !strcmp(want, got) : !got);
	FYAI_TCHECK(fyai_schema_valid(report) == !want);
	free(got);
}

int schema_report_texts(void)
{
	struct fy_generic_builder *gb = report_builder();

	expect(gb, "false", "1",
	       "<root>: false schema does not allow this value");
	expect(gb, "{\"type\":\"string\"}", "1", "<root>: type mismatch");
	expect(gb, "{\"const\":1}", "2", "<root>: does not match const");
	expect(gb, "{\"enum\":[1]}", "2", "<root>: not in enum");
	expect(gb, "{\"enum\":[\"a\"]}", "\"b\"", "<root>: not in enum");
	expect(gb, "{\"minLength\":3}", "\"ab\"",
	       "<root>: string length 2 < minLength 3");
	expect(gb, "{\"maxLength\":1}", "\"ab\"",
	       "<root>: string length 2 > maxLength 1");
	expect(gb, "{\"pattern\":\"^a\"}", "\"b\"",
	       "<root>: does not match pattern '^a'");
	expect(gb, "{\"pattern\":\"(\"}", "\"b\"",
	       "<root>: invalid pattern '('");
	/* ECMAScript escapes mean the same on every platform */
	expect(gb, "{\"pattern\":\"\"}", "\"b\"", NULL);
	expect(gb, "{\"patternProperties\":{\"\":{\"type\":\"integer\"}},"
		   "\"additionalProperties\":false}", "{\"a\":1}", NULL);
	expect(gb, "{\"pattern\":\"^\\\\d\\\\s\\\\w\\\\t$\"}",
	       "\"1 _\\t\"", NULL);
	expect(gb, "{\"pattern\":\"^\\\\D\\\\S\\\\W$\"}", "\"a.-\"", NULL);
	expect(gb, "{\"pattern\":\"^[\\\\w\\\\-\\\\.]+$\"}", "\"a-1.b_\"", NULL);
	/* escapes that Unicode mode refuses are read as the character */
	expect(gb, "{\"pattern\":\"^a\\\\-b\\\\_c\\\\,$\"}", "\"a-b_c,\"", NULL);
	expect(gb, "{\"pattern\":\"^a\\\\.b\\\\/$\"}", "\"a.b/\"", NULL);
	/* groups, lookarounds, lazy repeats and word boundaries */
	expect(gb, "{\"pattern\":\"^(?:ab)+?(?=c)c\\\\b$\"}", "\"ababc\"", NULL);
	expect(gb, "{\"pattern\":\"^(?!x)\"}", "\"x\"",
	       "<root>: does not match pattern '^(?!x)'");
	/* a character is one, whatever its length in UTF-8 */
	expect(gb, "{\"pattern\":\"^.[é][à-ü]🐲+$\"}", "\"éée🐲🐲\"",
	       "<root>: does not match pattern '^.[é][à-ü]🐲+$'");
	expect(gb, "{\"pattern\":\"^.[é][à-ü]🐲+$\"}", "\"ééé🐲🐲\"", NULL);
	expect(gb, "{\"pattern\":\"^\\\\p{L}+\\\\p{Letter}\\\\P{L}\\\\u00e9$\"}",
	       "\"Γιώργος1é\"", NULL);
	expect(gb, "{\"pattern\":\"^\\\\s\\\\S$\"}", "\"\\u00a0x\"", NULL);
	expect(gb, "{\"pattern\":\"\\\\p{Nope}\"}", "\"b\"",
	       "<root>: invalid pattern '\\p{Nope}'");
	/* a match that backtracks without end stops at a bound */
	expect(gb, "{\"pattern\":\"^(a|a)*$\"}",
	       "\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab\"",
	       "<root>: pattern '^(a|a)*$' exceeded the match limit");
	expect(gb, "{\"patternProperties\":{\"^(a|a)*$\":true}}",
	       "{\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab\":1}",
	       "<root>: patternProperties pattern '^(a|a)*$' exceeded the match limit");
	/* "format" is an annotation */
	expect(gb, "{\"format\":\"uri\"}", "\"x\"", NULL);
	/* "dependencies" holds a list of names or a schema for a key */
	expect(gb, "{\"dependencies\":{\"a\":[\"b\"],\"c\":{\"required\":[\"d\"]}}}",
	       "{\"a\":1,\"b\":2,\"c\":3,\"d\":4}", NULL);
	expect(gb, "{\"dependencies\":{\"a\":[\"b\"]}}", "{\"a\":1}",
	       "<root>: key 'a' requires key 'b'");
	expect(gb, "{\"dependencies\":{\"c\":{\"required\":[\"d\"]}}}",
	       "{\"c\":1}", "<root>: missing required key 'd'");
	expect(gb, "{\"minimum\":2}", "1", "<root>: 1 < minimum 2");
	expect(gb, "{\"maximum\":2}", "2.5", "<root>: 2.5 > maximum 2");
	expect(gb, "{\"exclusiveMinimum\":2}", "2",
	       "<root>: 2 <= exclusiveMinimum 2");
	expect(gb, "{\"exclusiveMaximum\":2}", "3",
	       "<root>: 3 >= exclusiveMaximum 2");
	expect(gb, "{\"multipleOf\":2}", "3",
	       "<root>: 3 is not a multiple of 2");
	expect(gb, "{\"required\":[\"a\",\"b\"]}", "{}",
	       "<root>: missing required key 'a'; "
	       "<root>: missing required key 'b'");
	expect(gb, "{\"dependentRequired\":{\"a\":[\"b\"]}}", "{\"a\":1}",
	       "<root>: key 'a' requires key 'b'");
	expect(gb, "{\"minProperties\":1}", "{}",
	       "<root>: property count 0 < minProperties 1");
	expect(gb, "{\"maxProperties\":0}", "{\"a\":1}",
	       "<root>: property count 1 > maxProperties 0");
	expect(gb, "{\"additionalProperties\":false}", "{\"a\":1}",
	       "<root>: additional property 'a' not allowed");
	expect(gb, "{\"propertyNames\":{\"maxLength\":1}}", "{\"ab\":1}",
	       "<root>: key 'ab' fails propertyNames");
	expect(gb, "{\"patternProperties\":{\"(\":true}}", "{\"a\":1}",
	       "<root>: invalid patternProperties pattern '('");
	expect(gb, "{\"minItems\":1}", "[]",
	       "<root>: array length 0 < minItems 1");
	expect(gb, "{\"maxItems\":0}", "[1]",
	       "<root>: array length 1 > maxItems 0");
	expect(gb, "{\"uniqueItems\":true}", "[1,2,2,1]",
	       "<root>: array items 0 and 3 are not unique");
	expect(gb, "{\"contains\":true}", "[]",
	       "<root>: contains matched 0 items, fewer than 1");
	expect(gb, "{\"contains\":true,\"maxContains\":1}", "[1,2]",
	       "<root>: contains matched 2 items, more than 1");
	expect(gb, "{\"anyOf\":[false]}", "1", "<root>: no anyOf branch matched");
	expect(gb, "{\"oneOf\":[true,true,true]}", "1",
	       "<root>: oneOf matched 3 branches (expected 1)");
	expect(gb, "{\"not\":true}", "1",
	       "<root>: 'not' subschema matched (should not)");
	expect(gb, "{\"allOf\":[false,{\"type\":\"null\"}]}", "1",
	       "<root>: false schema does not allow this value; "
	       "<root>: type mismatch");
	expect(gb, "{\"if\":true,\"then\":false}", "1",
	       "<root>: false schema does not allow this value");
	expect(gb, "{\"if\":false,\"then\":false}", "1", NULL);
	expect(gb, "{\"if\":false,\"else\":false}", "1",
	       "<root>: false schema does not allow this value");
	/* "then" and "else" do nothing with no "if". */
	expect(gb, "{\"then\":false,\"else\":false}", "1", NULL);
	/* The keywords beside a $ref apply too. */
	expect(gb, "{\"$defs\":{\"s\":{\"minLength\":2}},\"$ref\":\"#/$defs/s\","
	       "\"maxLength\":0}", "\"a\"",
	       "<root>: string length 1 < minLength 2; "
	       "<root>: string length 1 > maxLength 0");
	/* A type mismatch ends the check of that node. */
	expect(gb, "{\"type\":\"string\",\"minimum\":5}", "1",
	       "<root>: type mismatch");
	fy_generic_builder_destroy(gb);
	return 0;
}

int schema_report_joined(void)
{
	struct fy_generic_builder *gb = report_builder();
	fy_generic report;
	char *s;

	report = fy_mapping(gb, "result", "ok");
	FYAI_TCHECK(fyai_schema_valid(report));
	s = fyai_schema_report_string(report);
	FYAI_TCHECK(!s);
	/* A failed report with no problem is an empty text. */
	report = fy_mapping(gb, "result", "failed");
	FYAI_TCHECK(!fyai_schema_valid(report));
	s = fyai_schema_report_string(report);
	FYAI_TCHECK(s && !*s);
	free(s);
	report = fy_mapping(gb, "result", "failed", "problems",
			    fy_sequence(gb, "a", "bb", "c"));
	s = fyai_schema_report_string(report);
	FYAI_TCHECK(s && !strcmp(s, "a; bb; c"));
	free(s);
	/* No schema allows anything. */
	report = fyai_schema_validate(gb, fy_invalid, fy_value(gb, 1));
	FYAI_TCHECK(fyai_schema_valid(report));
	fy_generic_builder_destroy(gb);
	return 0;
}

int schema_report_paths(void)
{
	struct fy_generic_builder *gb = report_builder();

	expect(gb, "{\"properties\":{\"q\":{\"items\":{\"properties\":{"
	       "\"label\":{\"type\":\"string\"}}}}}}",
	       "{\"q\":[{},{\"label\":1}]}", "q/1/label: type mismatch");
	expect(gb, "{\"prefixItems\":[{\"items\":false}]}", "[[1]]",
	       "0/0: false schema does not allow this value");
	expect(gb, "{\"items\":{\"required\":[\"a\"]}}", "[{}]",
	       "0: missing required key 'a'");
	expect(gb, "{\"properties\":{\"o\":{\"additionalProperties\":false}}}",
	       "{\"o\":{\"z\":1}}", "o: additional property 'z' not allowed");
	expect(gb, "{\"dependentSchemas\":{\"a\":{\"properties\":{\"a\":"
	       "false}}}}", "{\"a\":1}",
	       "a: false schema does not allow this value");
	fy_generic_builder_destroy(gb);
	return 0;
}

int schema_equality(void)
{
	struct fy_generic_builder *gb = report_builder();
	static const char miss[] = "<root>: does not match const";

	expect(gb, "{\"const\":1}", "1.0", NULL);
	expect(gb, "{\"const\":1.5}", "1.5", NULL);
	expect(gb, "{\"const\":1}", "\"1\"", miss);
	expect(gb, "{\"const\":null}", "null", NULL);
	expect(gb, "{\"const\":null}", "false", miss);
	expect(gb, "{\"const\":[1,[2]]}", "[1.0,[2.0]]", NULL);
	expect(gb, "{\"const\":[1,2]}", "[1]", miss);
	expect(gb, "{\"const\":[1,2]}", "[2,1]", miss);
	expect(gb, "{\"const\":{\"a\":1,\"b\":[]}}", "{\"b\":[],\"a\":1.0}",
	       NULL);
	expect(gb, "{\"const\":{\"a\":1}}", "{\"a\":1,\"b\":2}", miss);
	expect(gb, "{\"const\":{\"a\":1}}", "{\"b\":1}", miss);
	expect(gb, "{\"const\":{\"a\":1}}", "{\"a\":2}", miss);
	expect(gb, "{\"enum\":[1,2]}", "2.0", NULL);
	expect(gb, "{\"enum\":[null,true,\"x\",[1],{\"a\":1}]}", "null", NULL);
	expect(gb, "{\"enum\":[null,true,\"x\",[1],{\"a\":1}]}", "[1]", NULL);
	expect(gb, "{\"enum\":[null,true,\"x\",[1],{\"a\":1}]}", "{\"a\":1}",
	       NULL);
	expect(gb, "{\"enum\":[[1,[2]]]}", "[1.0,[2.0]]", NULL);
	expect(gb, "{\"enum\":[{\"a\":1}]}", "{\"a\":1.0}", NULL);
	expect(gb, "{\"enum\":[true]}", "false", "<root>: not in enum");
	expect(gb, "{\"enum\":[]}", "1", "<root>: not in enum");
	expect(gb, "{\"uniqueItems\":true}", "[[1],[1.0]]",
	       "<root>: array items 0 and 1 are not unique");
	expect(gb, "{\"uniqueItems\":true}", "[1,\"1\",true,null,[],{}]", NULL);
	fy_generic_builder_destroy(gb);
	return 0;
}

/* A keyword whose value has the wrong kind does nothing. */
int schema_ignored_values(void)
{
	struct fy_generic_builder *gb = report_builder();

	expect(gb, "{\"type\":5}", "1", NULL);
	expect(gb, "{\"type\":[]}", "1", "<root>: type mismatch");
	expect(gb, "{\"enum\":1}", "2", NULL);
	expect(gb, "{\"minLength\":-1,\"maxLength\":\"1\"}", "\"ab\"", NULL);
	expect(gb, "{\"minItems\":-1,\"maxItems\":true}", "[1]", NULL);
	expect(gb, "{\"minProperties\":null,\"maxProperties\":-2}",
	       "{\"a\":1}", NULL);
	expect(gb, "{\"pattern\":1,\"format\":2}", "\"x\"", NULL);
	expect(gb, "{\"minimum\":\"5\",\"maximum\":null,"
	       "\"exclusiveMinimum\":true,\"exclusiveMaximum\":true,"
	       "\"multipleOf\":\"2\"}", "1", NULL);
	expect(gb, "{\"required\":\"a\"}", "{}", NULL);
	expect(gb, "{\"dependentRequired\":[\"a\"]}", "{}", NULL);
	expect(gb, "{\"dependentRequired\":{\"a\":\"b\"}}", "{\"a\":1}", NULL);
	expect(gb, "{\"dependentSchemas\":[false]}", "{\"a\":1}", NULL);
	expect(gb, "{\"properties\":1,\"patternProperties\":[]}",
	       "{\"a\":1}", NULL);
	expect(gb, "{\"prefixItems\":{},\"uniqueItems\":false}", "[1,1]", NULL);
	expect(gb, "{\"allOf\":{},\"anyOf\":{},\"oneOf\":{}}", "1", NULL);
	expect(gb, "{\"contains\":true,\"minContains\":-1}", "[]",
	       "<root>: contains matched 0 items, fewer than 1");
	/* A keyword of another kind of value does not apply. */
	expect(gb, "{\"minLength\":9,\"minimum\":9,\"minItems\":9,"
	       "\"minProperties\":9}", "true", NULL);
	/* A $ref that is no string is no reference. */
	expect(gb, "{\"$ref\":1}", "1", NULL);
	/* An unknown format allows any string; uri takes no other kind. */
	expect(gb, "{\"format\":\"email\"}", "\"nope\"", NULL);
	expect(gb, "{\"format\":\"uri\"}", "1", NULL);
	fy_generic_builder_destroy(gb);
	return 0;
}

/* The whole schema is checked, also where no value reaches. */
int schema_locations(void)
{
	const char *const direct[] = {
		"additionalProperties", "propertyNames", "items", "contains",
		"not", "if", "then", "else",
	};
	const char *const maps[] = {
		"properties", "patternProperties", "dependentSchemas", "$defs",
	};
	const char *const seqs[] = {
		"prefixItems", "allOf", "anyOf", "oneOf",
	};
	struct fy_generic_builder *gb = report_builder();
	char schema[128], want[128];
	size_t i;

	for (i = 0; i < sizeof(direct) / sizeof(direct[0]); i++) {
		snprintf(schema, sizeof(schema), "{\"%s\":3}", direct[i]);
		snprintf(want, sizeof(want),
			 "<schema>/%s: schema must be a mapping or boolean",
			 direct[i]);
		expect(gb, schema, "null", want);
	}
	for (i = 0; i < sizeof(maps) / sizeof(maps[0]); i++) {
		snprintf(schema, sizeof(schema), "{\"%s\":{\"k\":[]}}",
			 maps[i]);
		snprintf(want, sizeof(want),
			 "<schema>/%s/k: schema must be a mapping or boolean",
			 maps[i]);
		expect(gb, schema, "null", want);
	}
	for (i = 0; i < sizeof(seqs) / sizeof(seqs[0]); i++) {
		snprintf(schema, sizeof(schema), "{\"%s\":[true,\"s\"]}",
			 seqs[i]);
		snprintf(want, sizeof(want),
			 "<schema>/%s/1: schema must be a mapping or boolean",
			 seqs[i]);
		expect(gb, schema, "null", want);
	}
	expect(gb, "1", "null",
	       "<schema>: schema must be a mapping or boolean");
	expect(gb, "{\"$defs\":{\"a\":{\"$ref\":\"x.json\"},"
	       "\"b\":{\"$ref\":\"#n\"}}}", "null",
	       "<schema>/$defs/a: unresolved $ref 'x.json'; "
	       "<schema>/$defs/b: unresolved local $ref '#n'");
	fy_generic_builder_destroy(gb);
	return 0;
}

int schema_unsupported_list(void)
{
	const char *const keyword[] = {
		"$vocabulary", "definitions",
		"additionalItems",
	};
	const char *const accepted[] = {
		"$schema", "$comment", "title", "description", "default",
		"examples", "deprecated", "readOnly", "writeOnly",
		"contentEncoding", "contentMediaType", "strict",
	};
	struct fy_generic_builder *gb = report_builder();
	char schema[128], want[128];
	size_t i;

	for (i = 0; i < sizeof(keyword) / sizeof(keyword[0]); i++) {
		snprintf(schema, sizeof(schema), "{\"%s\":true}", keyword[i]);
		snprintf(want, sizeof(want),
			 "<schema>: unsupported JSON Schema keyword '%s'",
			 keyword[i]);
		expect(gb, schema, "1", want);
	}
	for (i = 0; i < sizeof(accepted) / sizeof(accepted[0]); i++) {
		snprintf(schema, sizeof(schema), "{\"%s\":\"x\"}", accepted[i]);
		expect(gb, schema, "1", NULL);
	}
	fy_generic_builder_destroy(gb);
	return 0;
}

int schema_unevaluated(void)
{
	static const char one_of[] =
		"{\"oneOf\":[{\"required\":[\"a\"],\"properties\":{\"a\":true}},"
		"{\"required\":[\"b\"],\"properties\":{\"b\":true}}],"
		"\"unevaluatedProperties\":false}";
	static const char items[] =
		"{\"prefixItems\":[true],\"contains\":{\"type\":\"string\"},"
		"\"unevaluatedItems\":{\"type\":\"integer\"}}";
	struct fy_generic_builder *gb = report_builder();

	expect(gb, "{\"unevaluatedProperties\":false}", "{}", NULL);
	expect(gb, "{\"unevaluatedProperties\":false}", "{\"a\":1}",
	       "<root>: unevaluated property 'a' not allowed");
	expect(gb, "{\"unevaluatedItems\":false}", "[1]",
	       "<root>: unevaluated item 0 not allowed");

	/* only the branch that holds evaluates its property */
	expect(gb, one_of, "{\"a\":1}", NULL);
	expect(gb, one_of, "{\"a\":1,\"c\":1}",
	       "<root>: unevaluated property 'c' not allowed");

	/* $ref applies in place; a cousin does not see its properties */
	expect(gb, "{\"$defs\":{\"a\":{\"properties\":{\"a\":true}}},"
		   "\"$ref\":\"#/$defs/a\",\"unevaluatedProperties\":false}",
	       "{\"a\":1}", NULL);
	expect(gb, "{\"allOf\":[{\"properties\":{\"a\":true}},"
		   "{\"unevaluatedProperties\":false}]}",
	       "{\"a\":1}", "<root>: unevaluated property 'a' not allowed");

	/* "not" gives no annotations */
	expect(gb, "{\"not\":{\"not\":{\"properties\":{\"a\":true}}},"
		   "\"unevaluatedProperties\":false}",
	       "{\"a\":1}", "<root>: unevaluated property 'a' not allowed");

	/* what "contains" matched is evaluated */
	expect(gb, items, "[null,\"x\",2]", NULL);
	expect(gb, items, "[null,\"x\",true]", "2: type mismatch");
	fy_generic_builder_destroy(gb);
	return 0;
}

/* Like expect(), with the schemas that the caller supplies. */
static void expect_with(struct fy_generic_builder *gb, const char *resources,
			const char *schema, const char *instance,
			const char *want)
{
	fy_generic report;
	char *got;

	report = fyai_schema_validate_with(gb,
		fyut_parse_json_string(gb, schema),
		fyut_parse_json_string(gb, instance),
		fyut_parse_json_string(gb, resources));
	got = fyai_schema_report_string(report);
	if (want ? !got || strcmp(want, got) : got != NULL)
		fprintf(stderr, "  schema: %s\n  want: %s\n  got:  %s\n",
			schema, want ? want : "(valid)", got ? got : "(valid)");
	FYAI_TCHECK(want ? got && !strcmp(want, got) : !got);
	free(got);
}

int schema_references(void)
{
	static const char res[] =
		"{\"http://a/b/c/g\":{\"const\":1},\"http://a/b/g\":{\"const\":2},"
		"\"http://a/g\":{\"const\":3},\"http://g/x\":{\"const\":4},"
		"\"urn:x:y\":{\"$defs\":{\"n\":{\"$anchor\":\"n\",\"const\":5}}},"
		"\"http://unused/\":{\"$vocabulary\":{},\"$ref\":\"gone\"},"
		"\"http://bad/\":{\"$vocabulary\":{}}}";
	static const struct {
		const char *ref, *value;
	} uri[] = {
		{ "g", "1" }, { "./g", "1" }, { "../g", "2" },
		{ "../../../g", "3" }, { "/g", "3" }, { "//g/x", "4" },
		{ "x/../g", "1" }, { "HTTP://a/g", NULL },
		{ "urn:x:y#n", "5" },
	};
	static const char list[] =
		"{\"$id\":\"http://s/strings\",\"$ref\":\"list\",\"$defs\":{"
		"\"item\":{\"$dynamicAnchor\":\"item\",\"type\":\"string\"},"
		"\"list\":{\"$id\":\"list\",\"items\":{\"$dynamicRef\":\"#item\"},"
		"\"$defs\":{\"any\":{\"$dynamicAnchor\":\"item\"}}}}}";
	struct fy_generic_builder *gb = report_builder();
	char schema[256], want[256];
	size_t i;

	for (i = 0; i < sizeof(uri) / sizeof(uri[0]); i++) {
		snprintf(schema, sizeof(schema),
			 "{\"$id\":\"http://a/b/c/d\",\"$ref\":\"%s\"}",
			 uri[i].ref);
		snprintf(want, sizeof(want),
			 "<schema>: unresolved $ref '%s'", uri[i].ref);
		expect_with(gb, res, schema, uri[i].value ? uri[i].value : "0",
			    uri[i].value ? NULL : want);
	}

	/* a supplied schema counts only when a reference reaches it */
	expect_with(gb, res, "{\"$ref\":\"http://bad/\"}", "1",
		    "http://bad/: unsupported JSON Schema keyword '$vocabulary'");

	/* "$anchor", and a pointer with percent encoding through an "$id" */
	expect(gb, "{\"$ref\":\"#a\",\"$defs\":{\"x\":{\"$anchor\":\"a\","
		   "\"const\":1}}}", "1", NULL);
	expect(gb, "{\"$ref\":\"#/$defs/a%20b/$defs/c\",\"$defs\":{\"a b\":{"
		   "\"$id\":\"http://s/in\",\"$defs\":{\"c\":{\"$ref\":\"#d\"},"
		   "\"d\":{\"$anchor\":\"d\",\"const\":1}}}}}", "1", NULL);

	/* the outermost "$dynamicAnchor" in scope wins */
	expect(gb, list, "[\"a\"]", NULL);
	expect(gb, list, "[1]", "0: type mismatch");
	fy_generic_builder_destroy(gb);
	return 0;
}

int schema_pointer_refusals(void)
{
	const char *const ref[] = {
		"#/$defs/a~2b", "#/$defs/a~", "#/s/x", "#/s/1", "#/s/",
		"#/s/00", "#/s/99999999999999999999999", "#/n/deeper", "#/no/where",
	};
	struct fy_generic_builder *gb = report_builder();
	char schema[160], want[128];
	size_t i;

	for (i = 0; i < sizeof(ref) / sizeof(ref[0]); i++) {
		snprintf(schema, sizeof(schema),
			 "{\"s\":[true],\"n\":1,\"$ref\":\"%s\"}", ref[i]);
		snprintf(want, sizeof(want),
			 "<schema>: unresolved local $ref '%s'", ref[i]);
		expect(gb, schema, "1", want);
	}
	/* A token can follow an index. */
	/* A target that no keyword names is checked when it is followed. */
	expect(gb, "{\"x\":{\"$ref\":\"y.json\"},\"$ref\":\"#/x\"}", "1",
	       "<root>: unresolved $ref 'y.json'");
	expect(gb, "{\"x\":{\"$ref\":\"#y\"},\"$ref\":\"#/x\"}", "1",
	       "<root>: unresolved local $ref '#y'");
	expect(gb, "{\"allOf\":[{\"$defs\":{\"t\":false}}],"
	       "\"$ref\":\"#/allOf/0/$defs/t\"}", "1",
	       "<root>: false schema does not allow this value");
	fy_generic_builder_destroy(gb);
	return 0;
}

int schema_numbers(void)
{
	struct fy_generic_builder *gb = report_builder();

	expect(gb, "{\"multipleOf\":0}", "4",
	       "<root>: 4 is not a multiple of 0");
	expect(gb, "{\"multipleOf\":-2}", "4",
	       "<root>: 4 is not a multiple of -2");
	expect(gb, "{\"multipleOf\":0.0}", "4",
	       "<root>: 4 is not a multiple of 0");
	expect(gb, "{\"multipleOf\":2}", "-4", NULL);
	expect(gb, "{\"multipleOf\":0.5}", "4", NULL);
	expect(gb, "{\"multipleOf\":2}", "4.0", NULL);
	expect(gb, "{\"minimum\":-1.5,\"maximum\":-1.5}", "-1.5", NULL);
	/* numbers that fit no C int or float are numbers too */
	expect(gb, "{\"type\":\"integer\"}", "12391239123", NULL);
	expect(gb, "{\"type\":\"number\"}", "1e308", NULL);
	expect(gb, "{\"const\":9007199254740992}", "9007199254740992.0", NULL);
	expect(gb, "{\"const\":9007199254740993}", "9007199254740992",
	       "<root>: does not match const");
	expect(gb, "{\"maximum\":9007199254740992}", "9007199254740993",
	       "<root>: 9.0072e+15 > maximum 9.0072e+15");

	/* "multipleOf" is exact in decimal */
	expect(gb, "{\"multipleOf\":0.0001}", "0.0075", NULL);
	expect(gb, "{\"multipleOf\":1e-8}", "12391239123", NULL);
	expect(gb, "{\"multipleOf\":0.5}", "1e308", NULL);
	expect(gb, "{\"multipleOf\":1}", "1e-20",
	       "<root>: 1e-20 is not a multiple of 1");
	expect(gb, "{\"multipleOf\":0.25}", "8.75000000000001",
	       "<root>: 8.75 is not a multiple of 0.25");
	expect(gb, "{\"multipleOf\":9223372036854775807}", "1e19",
	       "<root>: 1e+19 is not a multiple of 9.22337e+18");

	/* a count may be written with a fraction of zero, and only so */
	expect(gb, "{\"maxLength\":1.0}", "\"ab\"",
	       "<root>: string length 2 > maxLength 1");
	expect(gb, "{\"minItems\":2.0}", "[1]",
	       "<root>: array length 1 < minItems 2");
	expect(gb, "{\"maxLength\":1.5}", "\"ab\"", NULL);
	fy_generic_builder_destroy(gb);
	return 0;
}

/* A schema that nests too far is refused and not followed. */
int schema_depth(void)
{
	struct fy_generic_builder *gb = report_builder();
	fy_generic deep, report;
	char *s;
	int i;

	deep = fy_mapping(gb, "type", "integer");
	for (i = 0; i < 64; i++)
		deep = fy_mapping(gb, "not", deep);
	report = fyai_schema_validate(gb, deep, fy_value(gb, 1));
	FYAI_TCHECK(fyai_schema_valid(report));
	for (i = 0; i < 100; i++)
		deep = fy_mapping(gb, "not", deep);
	report = fyai_schema_validate(gb, deep, fy_value(gb, 1));
	s = fyai_schema_report_string(report);
	FYAI_TCHECK(s && strstr(s, ": schema recursion limit exceeded"));
	free(s);
	fy_generic_builder_destroy(gb);
	return 0;
}
