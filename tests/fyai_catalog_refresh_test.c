/*
 * fyai_catalog_refresh_test.c - provider model-list refresh tests
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

/* Diagnostics raised from this file are the test harness's own. */
#define FYAI_MODULE FYAIEM_UNKNOWN

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai.h"
#include "fyai_catalog.h"
#include "fyai_schema.h"
#include "utils.h"
#include "fyai_test.h"

#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(catalog_refresh, merge, catalog_refresh_merge)
FYAI_TEST_ENTRY(catalog_refresh, rejects, catalog_refresh_rejects)

static struct fy_generic_builder *refresh_builder(void)
{
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };

	return fy_generic_builder_create(&cfg);
}

static const char refresh_catalog_json[] =
	"{"
	"\"models\":["
	" {\"name\":\"deepseek-v4.1-flash\",\"display_name\":\"Existing DeepSeek\","
	"  \"context_window\":1048576,\"max_output_tokens\":393216,"
	"  \"capabilities\":[\"tool_calling\"]},"
	" {\"name\":\"claude-haiku-5.5\",\"context_window\":1000000,"
	"  \"max_output_tokens\":128000,\"capabilities\":[\"tool_calling\"]},"
	" {\"name\":\"glm-5.3\",\"context_window\":1000000,"
	"  \"max_output_tokens\":131072,\"capabilities\":[\"tool_calling\"]}"
	"],"
	"\"providers\":[{"
	" \"name\":\"opencode-go\","
	" \"root_url\":\"https://opencode.ai/inference/go\","
	" \"access_policy\":\"opencode-go\","
	" \"usage_url\":\"https://opencode.ai/inference/go/v1/usage\","
	" \"models_url\":\"https://opencode.ai/inference/go/v1/models\","
	" \"endpoints\":["
	"  {\"protocol\":\"chat_completions\",\"endpoint\":\"/openai/v1/chat/completions\"},"
	"  {\"protocol\":\"responses\",\"endpoint\":\"/openai/v1/responses\"},"
	"  {\"protocol\":\"messages\",\"endpoint\":\"/anthropic/v1/messages\"}"
	" ],"
	" \"models\":[{\"canonical_id\":\"deepseek-v4.1-flash\","
	"            \"provider_model_id\":\"deepseek-v4.1-flash\"}]"
	"}],"
	"\"agents\":[]"
	"}";

static const char refresh_api_json[] =
	"{\"object\":\"list\",\"data\":["
	" {\"id\":\"deepseek-v4.1-flash\",\"type\":\"chat\","
	"  \"name\":\"DeepSeek V4.1 Flash 1214\","
	"  \"canonical_id\":\"deepseek/deepseek-v4.1-flash-1214\","
	"  \"open_weights\":true,\"release_date\":\"2026-12-14\","
	"  \"modalities\":{\"input\":[\"text\",\"image/png\"],\"output\":[\"text\"]},"
	"  \"capabilities\":{\"tools\":{\"supported\":true},"
	"   \"reasoning\":{\"supported\":true,\"effort\":[\"low\",\"high\"]},"
	"   \"structured_output\":true,\"temperature\":true},"
	"  \"limit\":{\"context\":1000000,\"output\":384000},"
	"  \"cost\":{\"text\":{\"input\":{\"price\":0.15,"
	"           \"cache\":{\"read\":0.003}},\"output\":{\"price\":0.6}}},"
	"  \"api\":{\"chat-completions\":{\"base_url\":"
	"   \"https://opencode.ai/inference/go/openai/v1\"}}},"
	" {\"id\":\"deepseek-v4.1-flash-fast\",\"type\":\"chat\","
	"  \"canonical_id\":\"deepseek/deepseek-v4.1-flash-1214\","
	"  \"limit\":{\"context\":1000000,\"output\":384000},"
	"  \"cost\":{\"text\":{\"input\":{\"price\":0.3},\"output\":{\"price\":1.2}}},"
	"  \"api\":{\"chat-completions\":{\"base_url\":"
	"   \"https://opencode.ai/inference/go/openai/v1\"}}},"
	" {\"id\":\"claude-haiku-5-5\",\"type\":\"chat\","
	"  \"canonical_id\":\"anthropic/claude-haiku-5-5\","
	"  \"modalities\":{\"input\":[\"text\",\"image/png\"],\"output\":[\"text\"]},"
	"  \"capabilities\":{\"tools\":{\"supported\":true},"
	"   \"reasoning\":{\"supported\":true,\"effort\":[\"low\"]}},"
	"  \"limit\":{\"context\":1000000,\"output\":128000},"
	"  \"cost\":{\"text\":{\"input\":{\"price\":0.1,"
	"           \"cache\":{\"read\":0.01,\"write\":0.125}},"
	"           \"output\":{\"price\":0.5}}},"
	"  \"api\":{\"messages\":{\"base_url\":"
	"   \"https://opencode.ai/inference/go/anthropic/v1\"}}},"
	" {\"id\":\"gpt-5.6-luna\",\"type\":\"chat\",\"name\":\"GPT-5.6 Luna\","
	"  \"canonical_id\":\"openai/gpt-5.6-luna\","
	"  \"open_weights\":false,\"release_date\":\"2026-07-09\","
	"  \"last_updated\":\"2026-07-09\","
	"  \"modalities\":{\"input\":[\"text\",\"image/png\",\"application/pdf\"],"
	"   \"output\":[\"text\"]},"
	"  \"capabilities\":{\"tools\":{\"supported\":true},"
	"   \"reasoning\":{\"supported\":true,"
	"    \"effort\":[\"none\",\"low\",\"max\"]},\"structured_output\":true},"
	"  \"limit\":{\"context\":1050000,\"output\":128000},"
	"  \"cost\":{\"text\":{\"input\":{\"price\":0.2,"
	"           \"cache\":{\"read\":0.02,"
	"            \"write\":{\"30m\":0.25,\"12h\":0.5}}},"
	"           \"output\":{\"price\":1.2}}},"
	"  \"api\":{\"responses\":{\"base_url\":"
	"   \"https://opencode.ai/inference/go/openai/v1\"}}},"
	" {\"id\":\"iceman-contributor-free\",\"type\":\"chat\","
	"  \"name\":\"Iceman Contributor Free\","
	"  \"limit\":{\"context\":1048576,\"output\":131072},"
	"  \"cost\":{\"text\":{\"input\":{\"price\":0},\"output\":{\"price\":0}}},"
	"  \"api\":{\"chat-completions\":{\"base_url\":"
	"   \"https://opencode.ai/inference/go/openai/v1\"}}},"
	" {\"id\":\"text-embedding-3-small\",\"type\":\"embedding\","
	"  \"canonical_id\":\"openai/text-embedding-3-small\"},"
	" {\"id\":\"jev-1.14\",\"type\":\"decision\","
	"  \"canonical_id\":\"typesafe/jev-1.14.0\"}"
	"]}";

static fy_generic refresh_offering(fy_generic provider, const char *pmid)
{
	fy_generic offers, o, v;

	offers = fy_get(provider, "models", fy_seq_empty);
	fy_foreach(o, offers) {
		v = fy_get(o, "provider_model_id", fy_invalid);
		if (fy_is_string(v) && !strcmp(fy_castp(&v, ""), pmid))
			return o;
	}
	return fy_invalid;
}

static fy_generic refresh_model(fy_generic cat, const char *name)
{
	return fyai_catalog_model(cat, name);
}

int catalog_refresh_merge(void)
{
	struct fy_generic_builder *gb;
	fy_generic cat, api, out, schema, report;
	fy_generic prov, offering, extra, model, caps, mods;
	char why[256];

	gb = refresh_builder();
	FYAI_TCHECK(gb);
	cat = fyut_parse_json_string(gb, refresh_catalog_json);
	api = fyut_parse_json_string(gb, refresh_api_json);
	FYAI_TCHECK(fy_is_mapping(cat));
	FYAI_TCHECK(fy_is_mapping(api));
	out = fy_invalid;
	why[0] = '\0';
	FYAI_TCHECK(fyai_catalog_refresh_merge(gb, cat, "opencode-go", api,
					       &out, &report, why,
					       sizeof(why)));
	FYAI_TCHECK(fy_is_mapping(out));
	FYAI_TCHECK(fy_get(report, "models", 0) == 5);
	FYAI_TCHECK(fy_get(report, "added", 0) == 2);

	/* The provider keeps its policy and endpoints, with refreshed models. */
	prov = fyai_catalog_provider(out, "opencode-go");
	FYAI_TCHECK(fy_is_valid(prov));
	FYAI_TCHECK(fy_equal(fy_get(prov, "access_policy"), "opencode-go"));
	FYAI_TCHECK(fy_equal(fy_get(prov, "usage_url"),
			     "https://opencode.ai/inference/go/v1/usage"));
	FYAI_TCHECK(fy_equal(fy_get(prov, "models_url"),
			     "https://opencode.ai/inference/go/v1/models"));
	FYAI_TCHECK(fy_len(fy_get(prov, "endpoints", fy_seq_empty)) == 3);
	FYAI_TCHECK(fy_len(fy_get(prov, "models", fy_seq_empty)) == 5);

	/* Non-chat entries are skipped; the embedding and decision are gone. */
	FYAI_TCHECK(fy_is_valid(refresh_offering(prov, "deepseek-v4.1-flash")));
	FYAI_TCHECK(fy_is_valid(refresh_offering(prov,
						 "deepseek-v4.1-flash-fast")));
	FYAI_TCHECK(fy_is_valid(refresh_offering(prov, "claude-haiku-5-5")));
	FYAI_TCHECK(fy_is_valid(refresh_offering(prov, "gpt-5.6-luna")));
	FYAI_TCHECK(fy_is_valid(refresh_offering(prov,
						 "iceman-contributor-free")));
	FYAI_TCHECK(fy_is_invalid(refresh_offering(prov,
						   "text-embedding-3-small")));
	FYAI_TCHECK(fy_is_invalid(refresh_offering(prov, "jev-1.14")));

	/* A model id and its fast variant share the vendor canonical model. */
	offering = refresh_offering(prov, "deepseek-v4.1-flash");
	FYAI_TCHECK(fy_equal(fy_get(offering, "canonical_id"),
			     "deepseek-v4.1-flash"));
	offering = refresh_offering(prov, "deepseek-v4.1-flash-fast");
	FYAI_TCHECK(fy_equal(fy_get(offering, "canonical_id"),
			     "deepseek-v4.1-flash"));
	FYAI_TCHECK(fy_get(fy_get(offering, "pricing", fy_map_empty),
			   "input", -1.0) == 0.3);

	/* A hyphenated version reconciles with the dotted existing name. */
	offering = refresh_offering(prov, "claude-haiku-5-5");
	FYAI_TCHECK(fy_equal(fy_get(offering, "canonical_id"),
			     "claude-haiku-5.5"));
	extra = fy_get(fy_get(offering, "pricing", fy_map_empty), "extra",
		       fy_map_empty);
	FYAI_TCHECK(fy_get(extra, "cache_read", -1.0) == 0.01);
	FYAI_TCHECK(fy_get(extra, "cache_write", -1.0) == 0.125);

	/* A new canonical model is described from the list, without replacing
	 * an existing model's own entry. */
	model = refresh_model(out, "deepseek-v4.1-flash");
	FYAI_TCHECK(fy_equal(fy_get(model, "display_name"),
			     "Existing DeepSeek"));
	model = refresh_model(out, "gpt-5.6-luna");
	FYAI_TCHECK(fy_is_valid(model));
	FYAI_TCHECK(fy_equal(fy_get(model, "display_name"), "GPT-5.6 Luna"));
	FYAI_TCHECK(fy_get(model, "context_window", 0LL) == 1050000);
	FYAI_TCHECK(fy_get(model, "max_output_tokens", 0LL) == 128000);
	FYAI_TCHECK(fy_equal(fy_get(model, "open_source"), false));
	FYAI_TCHECK(fy_equal(fy_get(model, "introduced"), "2026-07-09"));
	mods = fy_get(model, "modalities", fy_seq_empty);
	FYAI_TCHECK(fy_len(mods) == 3);
	caps = fy_get(model, "capabilities", fy_seq_empty);
	FYAI_TCHECK(fy_len(caps) == 4);
	FYAI_TCHECK(fy_cast(fy_contains(caps, "tool_calling"), false));
	FYAI_TCHECK(fy_cast(fy_contains(caps, "structured_outputs"), false));
	FYAI_TCHECK(fy_cast(fy_contains(caps, "reasoning"), false));
	FYAI_TCHECK(fy_cast(fy_contains(caps, "reasoning_effort"), false));
	offering = refresh_offering(prov, "gpt-5.6-luna");
	FYAI_TCHECK(fy_equal(fy_get(offering, "canonical_id"),
			     "gpt-5.6-luna"));
	extra = fy_get(fy_get(offering, "pricing", fy_map_empty), "extra",
		       fy_map_empty);
	FYAI_TCHECK(fy_get(extra, "cache_write", -1.0) == 0.25);
	FYAI_TCHECK(fy_get(extra, "cache_write_30m", -1.0) == 0.25);
	FYAI_TCHECK(fy_get(extra, "cache_write_12h", -1.0) == 0.5);

	/* A list entry with no canonical id becomes a model of its own id. */
	model = refresh_model(out, "iceman-contributor-free");
	FYAI_TCHECK(fy_is_valid(model));
	FYAI_TCHECK(fy_equal(fy_get(model, "display_name"),
			     "Iceman Contributor Free"));

	/* The merged document satisfies the catalogue schema. */
	schema = fyai_catalog_schema(gb);
	FYAI_TCHECK(fy_is_valid(schema));
	report = fyai_schema_validate(gb, schema, out);
	FYAI_TCHECK(fyai_schema_valid(report));

	fy_generic_builder_destroy(gb);
	return 0;
}

int catalog_refresh_rejects(void)
{
	struct fy_generic_builder *gb;
	fy_generic cat, api, out, report;
	char why[256];

	gb = refresh_builder();
	FYAI_TCHECK(gb);
	cat = fyut_parse_json_string(gb, refresh_catalog_json);
	FYAI_TCHECK(fy_is_mapping(cat));

	/* An endpoint outside the provider root is refused. */
	api = fyut_parse_json_string(gb,
		"{\"data\":[{\"id\":\"x\",\"type\":\"chat\","
		"\"api\":{\"responses\":{\"base_url\":\"https://evil.example/v1\"}}}]}");
	FYAI_TCHECK(!fyai_catalog_refresh_merge(gb, cat, "opencode-go", api,
						&out, &report, why,
						sizeof(why)));
	FYAI_TCHECK(strstr(why, "outside the provider root"));

	/* An origin under the root but a path for another route is refused. */
	api = fyut_parse_json_string(gb,
		"{\"data\":[{\"id\":\"x\",\"type\":\"chat\","
		"\"api\":{\"chat-completions\":{\"base_url\":"
		"\"https://opencode.ai/inference/go/wrong/v1\"}}}]}");
	FYAI_TCHECK(!fyai_catalog_refresh_merge(gb, cat, "opencode-go", api,
						&out, &report, why,
						sizeof(why)));
	FYAI_TCHECK(strstr(why, "path does not match"));

	/* A response is not a list, or has no chat model. */
	api = fyut_parse_json_string(gb, "{\"data\":\"no\"}");
	FYAI_TCHECK(!fyai_catalog_refresh_merge(gb, cat, "opencode-go", api,
						&out, &report, why,
						sizeof(why)));
	FYAI_TCHECK(strstr(why, "no data array"));
	api = fyut_parse_json_string(gb,
		"{\"data\":[{\"id\":\"x\",\"type\":\"embedding\"}]}");
	FYAI_TCHECK(!fyai_catalog_refresh_merge(gb, cat, "opencode-go", api,
						&out, &report, why,
						sizeof(why)));
	FYAI_TCHECK(strstr(why, "no supported chat models"));

	/* An unknown provider is refused, and no partial doc is returned. */
	api = fyut_parse_json_string(gb, refresh_api_json);
	FYAI_TCHECK(!fyai_catalog_refresh_merge(gb, cat, "missing", api,
						&out, &report, why,
						sizeof(why)));
	FYAI_TCHECK(fy_is_invalid(out));
	FYAI_TCHECK(strstr(why, "not in the catalogue"));

	fy_generic_builder_destroy(gb);
	return 0;
}
