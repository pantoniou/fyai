/* SPDX-License-Identifier: MIT */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fyai.h"
#include "fyai_auth.h"
#include "fyai_cred.h"
#include "fyai_auth_util.h"
#include "fyai_provider.h"
#include "fyai_cmd.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"
#include "utils.h"
#include "fyai_test_diag.h"

FYAI_TEST_ENTRY(auth, plan_permission, auth_plan_permission)
FYAI_TEST_ENTRY(auth, subscription_request, auth_subscription_request)
FYAI_TEST_ENTRY(auth, subscription_errors, auth_subscription_errors)
FYAI_TEST_ENTRY(auth, billing_route, auth_billing_route)
FYAI_TEST_ENTRY(auth, recorded_usage, auth_recorded_usage)
FYAI_TEST_ENTRY(auth, manual_input, auth_manual_input)

int auth_plan_permission(void)
{
	struct fy_generic_builder_cfg config = { .flags = FYGBCF_SCOPE_LEADER };
	struct fyai_cfg cfg = {};
	struct fyai_cred cred;
	struct fyai_ctx ctx = { .cfg = &cfg, .cred = &cred };
	struct fyai_credentials c = { .registrations = fy_invalid };
	fy_generic tokens, invalid;
	const char *old_access;
	int rc;
	bool ready;

	cfg.gb = fy_generic_builder_create(&config);
	fyai_cred_init(&cred, fyai_test_loop_of(&ctx), &cfg, fyai_test_transient_of(&ctx),
		       fyai_test_link_of(&ctx), fyai_test_transport_of(&ctx),
		       fyai_cfg_diag(&cfg));
	fyai_test_transient_of(&ctx)->gb = cfg.gb;
	tokens = fy_mapping(cfg.gb, "access_token", "oauth-access",
		"refresh_token", "refresh-1", "id_token", "id-token",
		"expires_in", 3600LL, "token_type", "Bearer",
		"scope", "openid offline_access resource.invoke chatgpt.tokens.use.direct");
	rc = fyai_auth_parse_tokens(ctx.cred, &c, tokens, false);
	FYAI_TCHECK(!rc);
	ready = fyai_auth_credentials_ready(&c);
	FYAI_TCHECK(!ready);
	c.client_id = "oaiapp_fyai";
	c.host_id = "urn:uuid:00000000-0000-4000-8000-000000000000";
	c.subject = "user-test";
	ready = fyai_auth_credentials_ready(&c);
	FYAI_TCHECK(ready);
	old_access = c.access_token;
	invalid = fy_assoc(cfg.gb, tokens, "scope", "openid resource.invoke chatgpt.tokens.use.direct.extra");
	rc = fyai_auth_parse_tokens(ctx.cred, &c, invalid, false);
	FYAI_TCHECK(rc && c.access_token == old_access);
	invalid = fy_delete_at_path(cfg.gb, tokens, "scope");
	rc = fyai_auth_parse_tokens(ctx.cred, &c, invalid, false);
	FYAI_TCHECK(rc);
	invalid = fy_assoc(cfg.gb, invalid, "refresh_token", "refresh-2");
	rc = fyai_auth_parse_tokens(ctx.cred, &c, invalid, true);
	FYAI_TCHECK(!rc && !strcmp(c.refresh_token, "refresh-2"));
	invalid = fy_assoc(cfg.gb, tokens, "scope", "openid");
	rc = fyai_auth_parse_tokens(ctx.cred, &c, invalid, true);
	FYAI_TCHECK(rc);
	c.client_id = "dynamic_agent_client";
	ready = fyai_auth_credentials_ready(&c);
	FYAI_TCHECK(!ready);
	fyai_auth_cleanup(ctx.cred);
	fy_generic_builder_destroy(cfg.gb);
	return 0;
}

int auth_subscription_request(void)
{
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb;
	fy_generic request, result, tool, input, fields, key, items, tools;
	fy_generic i_message, i_call, i_output, t_shell, t_search;

	gb = fy_generic_builder_create(&cfg);
	/* Each level is built apart: a nested builder call expands to megabytes. */
	i_message = fy_mapping(gb, "type", "message", "role", "system", "content", "prompt");
	i_call = fy_mapping(gb, "type", "function_call", "name", "shell", "call_id", "call-1");
	i_output = fy_mapping(gb, "type", "function_call_output", "call_id", "call-1",
			      "output", "done");
	items = fy_sequence(gb, i_message, i_call, i_output);
	t_shell = fy_mapping(gb, "type", "function", "name", "shell", "parameters", fy_map_empty);
	t_search = fy_mapping(gb, "type", "web_search");
	tools = fy_sequence(gb, t_shell, t_search);
	request = fy_mapping(gb, "model", "test-model", "store", true, "stream", false,
		"input", items, "tools", tools);
	fields = fy_sequence(gb, "background", "conversation", "max_output_tokens",
		"max_tool_calls", "metadata", "moderation", "multi_agent", "prompt",
		"prompt_cache_retention", "safety_identifier", "temperature", "top_logprobs",
		"top_p", "truncation", "user", "previous_response_id");
	fy_foreach(key, fields)
		request = fy_assoc(gb, request, key, "unsupported");
	result = fyai_auth_subscription_request(gb, request);
	FYAI_TCHECK(fy_is_valid(result));
	FYAI_TCHECK(!fy_get(result, "store", true) && fy_get(result, "stream", false));
	fy_foreach(key, fields) {
		tool = fy_get(result, key, fy_invalid);
		FYAI_TCHECK(fy_is_invalid(tool));
	}
	input = fy_get(result, "input", fy_invalid);
	FYAI_TCHECK(fy_len(input) == 3);
	FYAI_TCHECK(fy_equal(fy_get(fy_get_at(input, 0), "role", ""), "developer"));
	FYAI_TCHECK(fy_equal(fy_get(fy_get_at(input, 1), "namespace", ""), "fyai"));
	tool = fy_get_at(fy_get(result, "tools", fy_invalid), 1);
	FYAI_TCHECK(fy_equal(fy_get(tool, "type", ""), "namespace"));
	FYAI_TCHECK(fy_len(fy_get(tool, "tools", fy_invalid)) == 1);
	request = fy_assoc(gb, request, "tools", fy_sequence(gb, fy_mapping(gb, "type", "tool_search")));
	result = fyai_auth_subscription_request(gb, request);
	FYAI_TCHECK(fy_is_invalid(result));
	fy_generic_builder_destroy(gb);
	return 0;
}

int auth_subscription_errors(void)
{
	bool transient;

	transient = fyai_provider_error_transient(fy_mapping("code", "subscription_sharing_usage_limit_exceeded",
		"type", "rate_limit_error"));
	FYAI_TCHECK(!transient);
	transient = fyai_provider_error_transient(fy_mapping("code", "subscription_sharing_usage_unavailable"));
	FYAI_TCHECK(transient);
	transient = fyai_provider_error_transient(fy_mapping("code", "subscription_sharing_user_unavailable"));
	FYAI_TCHECK(transient);
	return 0;
}

int auth_billing_route(void)
{
	struct fy_generic_builder_cfg config = { .flags = FYGBCF_SCOPE_LEADER };
	struct fyai_cfg cfg = { .auth_mode = FYAI_AUTH_CHATGPT,
		.api_mode = FYAI_API_RESPONSES, .provider = "openai",
		.response_compaction_supported = true, .token_extents = true,
		.api_key = "unused-api-key", .api_url = OPENAI_RESPONSES_URL };
	struct fyai_cred cred;
	struct fyai_ctx ctx = { .cfg = &cfg, .cred = &cred };
	fy_generic record;
	char dir[] = "/tmp/fyai-auth-test-XXXXXX";
	char path[PATH_MAX];
	const char *created, *json;
	int rc;

	created = mkdtemp(dir);
	FYAI_TCHECK(created);
	cfg.auth_state_dir = created;
	cfg.gb = fy_generic_builder_create(&config);
	fyai_cred_init(&cred, fyai_test_loop_of(&ctx), &cfg, fyai_test_transient_of(&ctx),
		       fyai_test_link_of(&ctx), fyai_test_transport_of(&ctx),
		       fyai_cfg_diag(&cfg));
	fyai_test_transient_of(&ctx)->gb = cfg.gb;
	record = fy_mapping(cfg.gb, "type", "chatgpt", "client_id", "oaiapp_test",
		"ext_agent_host_id", "urn:uuid:00000000-0000-4000-8000-000000000000",
		"subject", "user-test", "scope", "resource.invoke chatgpt.tokens.use.direct",
		"access_token", "subscription-token", "refresh_token", "refresh-token",
		"id_token", "retained-token", "expires_at", (long long)time(NULL) + 3600);
	json = fyut_emit_json_string(cfg.gb, record);
	rc = fyai_auth_store_write(&ctx, "auth.json", json);
	FYAI_TCHECK(!rc);
	rc = fyai_auth_resolve(&ctx);
	FYAI_TCHECK(!rc && cfg.chatgpt_auth && cfg.stream);
	FYAI_TCHECK(!strcmp(cfg.api_url, OPENAI_RESPONSES_URL));
	FYAI_TCHECK(!cfg.response_compaction_supported && !cfg.token_extents);
	FYAI_TCHECK(!strcmp(ctx.cred->auth.access_token, "subscription-token"));
	cfg.chatgpt_auth = false;
	cfg.auth_mode = FYAI_AUTH_AUTO;
	rc = fyai_auth_resolve(&ctx);
	FYAI_TCHECK(!rc && !cfg.chatgpt_auth);
	cfg.api_key = NULL;
	record = fy_mapping(cfg.gb, "access_token", "legacy-token", "id_token", "legacy-id",
		"refresh_token", "legacy-refresh");
	json = fyut_emit_json_string(cfg.gb, record);
	rc = fyai_auth_store_write(&ctx, "auth.json", json);
	FYAI_TCHECK(!rc);
	rc = fyai_auth_resolve(&ctx);
	FYAI_TCHECK(rc && !cfg.chatgpt_auth);
	fyai_auth_cleanup(ctx.cred);
	fy_generic_builder_destroy(cfg.gb);
	fyai_test_path(path, sizeof(path), "%s/auth.json", created);
	unlink(path);
	rmdir(created);
	return 0;
}

int auth_recorded_usage(void)
{
	struct fy_generic_builder_cfg gbcfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb = fy_generic_builder_create(&gbcfg);
	struct fyai_branch_state bstate = {};
	struct fyai_turnstate turn = { .last_message = fy_invalid };
	struct fyai_ctx ctx = { .turn = &turn, .bstate = &bstate, .out = &(struct fyai_out){}, .uistores = &(struct fyai_uistores){}, .screen = &(struct fyai_screen){} };
	fy_generic result, usage, meta, prev;

	FYAI_TCHECK(gb != NULL);
	(void)fyai_test_arena_of(&ctx);
	FYAI_TCHECK(!fyai_auth_usage(&ctx, gb, true, &result));
	FYAI_TCHECK(fy_get(result, "total_tokens", -1LL) == 0);
	FYAI_TCHECK(fy_equal(fy_get(result, "scope"), "Selected conversation"));
	FYAI_TCHECK(fy_is_string(fy_get(result, "plan_remaining")));
	/* Without the subscription there is no plan and no settings link. */
	FYAI_TCHECK(!fyai_auth_usage(&ctx, gb, false, &result));
	FYAI_TCHECK(fy_is_invalid(fy_get(result, "plan", fy_invalid)));
	FYAI_TCHECK(fy_is_invalid(fy_get(result, "usage", fy_invalid)));
	usage = fy_mapping(gb, "input", 120, "output", 30, "total", 150);
	meta = fy_mapping(gb, "usage", usage);
	usage = fy_mapping(gb, "input", 80, "cached", 40, "output", 20, "total", 100);
	prev = fy_mapping(gb, "metadata", fy_mapping(gb, "usage", usage));
	ctx.turn->last_message = fy_mapping(gb, "metadata", meta, "previous", prev);
	FYAI_TCHECK(!fyai_auth_usage(&ctx, gb, true, &result));
	FYAI_TCHECK(fy_get(result, "calls", -1LL) == 2);
	FYAI_TCHECK(fy_get(result, "input_tokens", -1LL) == 200);
	FYAI_TCHECK(fy_get(result, "cached_tokens", -1LL) == 40);
	FYAI_TCHECK(fy_get(result, "output_tokens", -1LL) == 50);
	FYAI_TCHECK(fy_get(result, "total_tokens", -1LL) == 250);
	fy_generic_builder_destroy(gb);
	return 0;
}

static void manual_input_record(struct fyai_cmd_call *call, const char *line)
{
	FYAI_TCHECK(!strcmp(line, "sensitive-callback"));
	(*(int *)call->priv)++;
}

int auth_manual_input(void)
{
	struct fyai_out fout = {};
	struct fyai_uistores uistores = {};
	struct fyai_screen screen = {};
	struct fyai_ctx ctx = { .out = &fout, .uistores = &uistores, .screen = &screen };
	struct fyai_cmd_call call = { .input = manual_input_record };
	int inputs = 0;

	call.priv = &inputs;
	FYAI_TCHECK(!fyai_cmd_session_input(&ctx, "sensitive-callback"));
	ctx.screen->cmd_call = &call;
	FYAI_TCHECK(fyai_cmd_session_input(&ctx, "sensitive-callback"));
	FYAI_TCHECK(inputs == 1);
	call.done = true;
	FYAI_TCHECK(!fyai_cmd_session_input(&ctx, "sensitive-callback"));
	FYAI_TCHECK(inputs == 1);
	return 0;
}
