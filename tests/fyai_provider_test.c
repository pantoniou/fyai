/*
 * fyai_provider_test.c - unit tests for the provider wire translators
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

#include "fyai.h"
#include "fyai_grammar.h"
#include "fyai_provider.h"
#include "fyai_cost.h"
#include "fyai_media.h"
#include "fyai_turn.h"
#include "utils.h"

#include "fyai_test_registry.h"
#include "fyai_test_scratch.h"
#include "fyai_test_diag.h"

FYAI_TEST_ENTRY(provider, responses_input, provider_responses_input)
FYAI_TEST_ENTRY(provider, chat_input, provider_chat_input)
FYAI_TEST_ENTRY(provider, extract_usage, provider_extract_usage)
FYAI_TEST_ENTRY(provider, usage_cost, provider_usage_cost)
FYAI_TEST_ENTRY(provider, chatgpt_shell_tool, provider_chatgpt_shell_tool)
FYAI_TEST_ENTRY(provider, foreign_shell_tool, provider_foreign_shell_tool)
FYAI_TEST_ENTRY(provider, shell_downgrade, provider_shell_downgrade)
FYAI_TEST_ENTRY(provider, shell_outcome, provider_shell_outcome)
FYAI_TEST_ENTRY(provider, response_accessors, provider_response_accessors)
FYAI_TEST_ENTRY(provider, messages_input, provider_messages_input)
FYAI_TEST_ENTRY(provider, agent_message_input, provider_agent_message_input)
FYAI_TEST_ENTRY(provider, token_extents, provider_token_extents)
FYAI_TEST_ENTRY(provider, messages_response, provider_messages_response)
FYAI_TEST_ENTRY(provider, tool_calls_strip_user_owned, provider_tool_calls_strip_user_owned)
FYAI_TEST_ENTRY(provider, native_web_search_tools, provider_native_web_search_tools)
FYAI_TEST_ENTRY(provider, image_input, provider_image_input)

static struct fyai_cfg test_cfg;
static struct fyai_ctx test_ctx;

/* The context, with @grammar selected. */
static struct fyai_ctx *as(const struct fyai_grammar *grammar)
{
	test_cfg.api_mode = grammar->mode;
	return &test_ctx;
}

static fy_generic parse(const char *json)
{
	fy_generic v;

	v = fyut_parse_json_string(fyai_test_transient_of(&test_ctx)->gb, json);
	if (fy_is_invalid(v)) {
		fprintf(stderr, "failed to parse fixture: %s\n", json);
		exit(1);
	}
	return v;
}

/* The canonical response of the reply document @doc. */
static fy_generic canonical(fy_generic doc)
{
	fy_generic response;

	response = fyai_response_canonical(&test_ctx, doc);
	if (fy_is_invalid(response)) {
		fprintf(stderr, "failed to read the reply\n");
		exit(1);
	}
	return response;
}

static const char *emit(fy_generic v)
{
	const char *s;

	s = fyut_emit_request_body(fyai_test_transient_of(&test_ctx)->gb, v);
	if (!s) {
		fprintf(stderr, "failed to emit generic\n");
		exit(1);
	}
	return s;
}

static void expect_contains(const char *what, const char *haystack,
			    const char *needle)
{
	if (!strstr(haystack, needle)) {
		fprintf(stderr, "%s: missing %s in:\n%s\n",
			what, needle, haystack);
		exit(1);
	}
}

static void expect_absent(const char *what, const char *haystack,
			  const char *needle)
{
	if (strstr(haystack, needle)) {
		fprintf(stderr, "%s: unexpected %s in:\n%s\n",
			what, needle, haystack);
		exit(1);
	}
}

/* A canonical turn -> Responses input items. */
static void test_responses_input(void)
{
	fy_generic messages;
	const char *out;

	test_cfg.api_mode = FYAI_API_RESPONSES;

	messages = parse(
		"["
		"{\"role\": \"system\",\"content\": \"sys prompt\"},"
		"{\"role\": \"user\",\"content\": \"question\"},"
		"{\"type\": \"function_call\",\"call_id\": \"c1\","
		"\"name\": \"read_file\",\"arguments\": \"{\\\"path\\\":\\\"f\\\"}\"},"
		"{\"type\": \"function_call_output\",\"call_id\": \"c1\","
		"\"output\": \"file data\"},"
		"{\"type\": \"reasoning\",\"id\": \"rs_1\",\"summary\":[]},"
		"{\"role\": \"assistant\",\"content\": \"the answer\"}"
		"]");

	out = emit(fyai_grammar_input(as(&fyai_grammar_responses), messages));

	/* the system turn is carried via `instructions`, never in input */
	expect_absent("responses_input", out, "\"system\"");
	/* stored reasoning items must never be replayed */
	expect_absent("responses_input", out, "reasoning");
	expect_contains("responses_input", out, "\"role\": \"user\"");
	expect_contains("responses_input", out,
			"\"type\": \"function_call\"");
	expect_contains("responses_input", out, "\"call_id\": \"c1\"");
	expect_contains("responses_input", out, "\"name\": \"read_file\"");
	expect_contains("responses_input", out,
			"\"type\": \"function_call_output\"");
	expect_contains("responses_input", out, "\"output\": \"file data\"");
	expect_contains("responses_input", out, "\"the answer\"");
}

/* Responses-native canonical turn -> Chat Completions messages. */
static void test_chat_input(void)
{
	fy_generic messages;
	const char *out;

	test_cfg.api_mode = FYAI_API_CHAT_COMPLETIONS;

	messages = parse(
		"["
		"{\"role\": \"user\",\"content\": \"question\"},"
		"{\"type\": \"reasoning\",\"id\": \"rs_1\"},"
		"{\"type\": \"function_call\",\"call_id\": \"c1\","
		"\"name\": \"read_file\",\"arguments\": \"{}\"},"
		"{\"type\": \"shell_call\",\"call_id\": \"s1\","
		"\"action\":{\"type\": \"exec\",\"commands\":[\"echo hi\"]}},"
		"{\"type\": \"function_call_output\",\"call_id\": \"c1\","
		"\"output\": \"file data\"},"
		"{\"type\": \"message\",\"role\": \"assistant\",\"content\":["
		"{\"type\": \"output_text\",\"text\": \"part one \"},"
		"{\"type\": \"output_text\",\"text\": \"part two\"}]}"
		"]");

	out = emit(fyai_grammar_input(as(&fyai_grammar_chat), messages));

	/* reasoning has no Chat analogue */
	expect_absent("chat_input", out, "reasoning");
	/* consecutive call items batch into one assistant tool_calls run */
	expect_contains("chat_input", out, "\"tool_calls\": [");
	expect_contains("chat_input", out, "\"id\": \"c1\"");
	expect_contains("chat_input", out, "\"name\": \"read_file\"");
	/* a native shell_call synthesizes a shell function call */
	expect_contains("chat_input", out, "\"id\": \"s1\"");
	expect_contains("chat_input", out, "\"name\": \"exec_command\"");
	expect_contains("chat_input", out, "echo hi");
	expect_contains("chat_input", out, "\"role\": \"tool\"");
	expect_contains("chat_input", out, "\"tool_call_id\": \"c1\"");
	/* message item text parts join into one content string */
	expect_contains("chat_input", out, "part one part two");
}

static void test_extract_usage(void)
{
	fy_generic doc, usage;

	test_cfg.api_mode = FYAI_API_CHAT_COMPLETIONS;
	doc = parse(
		"{\"usage\":{\"prompt_tokens\":100,\"completion_tokens\":40,"
		"\"total_tokens\":140,"
		"\"prompt_tokens_details\":{\"cached_tokens\":25},"
		"\"completion_tokens_details\":{\"reasoning_tokens\":10},"
		"\"cost\":0.5}}");
	usage = fyai_extract_usage(&test_ctx, canonical(doc));
	if (fy_get(usage, "input", 0LL) != 100 ||
	    fy_get(usage, "output", 0LL) != 40 ||
	    fy_get(usage, "cached", 0LL) != 25 ||
	    fy_get(usage, "reasoning", 0LL) != 10 ||
	    fy_get(usage, "total", 0LL) != 140 ||
	    fy_get(usage, "cost", 0.0) != 0.5) {
		fprintf(stderr, "chat usage mismatch: %s\n", emit(usage));
		exit(1);
	}

	test_cfg.api_mode = FYAI_API_RESPONSES;
	doc = parse(
		"{\"usage\":{\"input_tokens\":60,\"output_tokens\":30,"
		"\"input_tokens_details\":{\"cached_tokens\":12},"
		"\"output_tokens_details\":{\"reasoning_tokens\":8}}}");
	usage = fyai_extract_usage(&test_ctx, canonical(doc));
	if (fy_get(usage, "input", 0LL) != 60 ||
	    fy_get(usage, "output", 0LL) != 30 ||
	    fy_get(usage, "cached", 0LL) != 12 ||
	    fy_get(usage, "reasoning", 0LL) != 8 ||
	    /* total absent on the wire: derived as input + output */
	    fy_get(usage, "total", 0LL) != 90) {
		fprintf(stderr, "responses usage mismatch: %s\n", emit(usage));
		exit(1);
	}

	/* no usage at all -> invalid */
	doc = parse("{\"id\": \"x\"}");
	if (fy_is_valid(fyai_extract_usage(&test_ctx, canonical(doc)))) {
		fprintf(stderr, "usage from empty doc\n");
		exit(1);
	}
}

/* A catalogue of two providers that price the same model differently. */
static const char *const cost_catalog =
	"{\"providers\":["
	"{\"name\":\"acme\",\"models\":["
	"{\"canonical_id\":\"big\",\"provider_model_id\":\"big\","
	"\"pricing\":{\"input\":10,\"output\":40,"
	"\"extra\":{\"cache_read\":1,\"cache_write\":12}}},"
	"{\"canonical_id\":\"small\",\"provider_model_id\":\"small\","
	"\"pricing\":{\"input\":2,\"output\":8,"
	"\"extra\":{\"cache_read\":0.5}}},"
	"{\"canonical_id\":\"free\",\"provider_model_id\":\"free\"}"
	"]}]}";

static void test_usage_cost(void)
{
	struct fyai_switch_cost sw;
	struct fyai_pricing big, small;
	fy_generic doc, usage;
	char buf[32];

	test_cfg.catalog = parse(cost_catalog);
	test_cfg.provider = "acme";
	test_cfg.api_mode = FYAI_API_CHAT_COMPLETIONS;

	/* The prices of an offering, with the input price for a missing cache
	 * price. */
	if (!fyai_pricing_lookup(&test_cfg, "acme", "big", &big) ||
	    !fyai_pricing_lookup(&test_cfg, NULL, "small", &small) ||
	    big.cache_write != 12.0 || small.cache_write != 2.0 ||
	    small.cache_read != 0.5 ||
	    fyai_pricing_lookup(&test_cfg, "acme", "free", &small) ||
	    fyai_pricing_lookup(&test_cfg, "acme", "none", &small)) {
		fprintf(stderr, "pricing lookup mismatch\n");
		exit(1);
	}
	(void)fyai_pricing_lookup(&test_cfg, "acme", "small", &small);

	/* 1000 prompt tokens: 600 cached, 100 written, 300 at full price. */
	if (fyai_pricing_cost(&big, 1000, 600, 100, 50) !=
	    (300 * 10.0 + 600 * 1.0 + 100 * 12.0 + 50 * 40.0) / 1e6) {
		fprintf(stderr, "pricing cost mismatch\n");
		exit(1);
	}

	/* The call is priced at its model, and a reported cost is kept. */
	test_cfg.model = "big";
	doc = parse("{\"usage\":{\"prompt_tokens\":1000,"
		    "\"completion_tokens\":50,"
		    "\"prompt_tokens_details\":{\"cached_tokens\":600}}}");
	usage = fyai_extract_usage(&test_ctx, canonical(doc));
	if (!fy_get(usage, "est", (_Bool)false) ||
	    fy_get(usage, "cost", 0.0) !=
	    (400 * 10.0 + 600 * 1.0 + 50 * 40.0) / 1e6 ||
	    !fy_equal(fy_get(usage, "model"), "big")) {
		fprintf(stderr, "estimated usage mismatch: %s\n", emit(usage));
		exit(1);
	}
	test_cfg.model = "small";
	usage = fyai_extract_usage(&test_ctx, canonical(doc));
	if (fy_get(usage, "cost", 0.0) !=
	    (400 * 2.0 + 600 * 0.5 + 50 * 8.0) / 1e6) {
		fprintf(stderr, "second model usage mismatch: %s\n", emit(usage));
		exit(1);
	}
	doc = parse("{\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":5,"
		    "\"cost\":0.25}}");
	usage = fyai_extract_usage(&test_ctx, canonical(doc));
	if (fy_get(usage, "est", (_Bool)true) || fy_get(usage, "cost", 0.0) != 0.25) {
		fprintf(stderr, "reported cost mismatch: %s\n", emit(usage));
		exit(1);
	}
	/* A model with no price has no estimate. */
	test_cfg.model = "free";
	doc = parse("{\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":5}}");
	usage = fyai_extract_usage(&test_ctx, canonical(doc));
	if (fy_get(usage, "est", (_Bool)true) || fy_get(usage, "cost", 1.0) != 0.0) {
		fprintf(stderr, "unpriced usage mismatch: %s\n", emit(usage));
		exit(1);
	}

	/* The first call on another model reads the prefix with no cache. */
	(void)fyai_pricing_lookup(&test_cfg, "acme", "big", &big);
	fyai_pricing_switch(&small, &big, 100000, &sw);
	if (sw.fresh != 100000 * 10.0 / 1e6 || sw.stay != 100000 * 0.5 / 1e6) {
		fprintf(stderr, "switch cost mismatch\n");
		exit(1);
	}
	big.explicit_cache = true;
	fyai_pricing_switch(&small, &big, 100000, &sw);
	if (sw.fresh != 100000 * 12.0 / 1e6) {
		fprintf(stderr, "explicit cache switch cost mismatch\n");
		exit(1);
	}

	fyai_cost_format(buf, sizeof(buf), 0.5, true);
	if (strcmp(buf, "~$0.5000")) {
		fprintf(stderr, "cost format mismatch: %s\n", buf);
		exit(1);
	}
	fyai_cost_format(buf, sizeof(buf), 0.5, false);
	if (strcmp(buf, "$0.5000")) {
		fprintf(stderr, "cost format mismatch: %s\n", buf);
		exit(1);
	}
	test_cfg.catalog = fy_invalid;
	test_cfg.model = NULL;
	test_cfg.provider = NULL;
}

static void test_chatgpt_shell_tool(void)
{
	const char *out;

	test_cfg.enable_tools = true;
	test_cfg.enable_builtin_shell = true;
	test_cfg.shell_tool_supported = true;
	test_cfg.chatgpt_auth = true;
	out = emit(fyai_grammar_make_tools(as(&fyai_grammar_responses)));
	expect_contains("chatgpt_tools", out,
			"\"type\": \"function\", \"name\": \"exec_command\"");
	expect_absent("chatgpt_tools", out, "\"type\": \"shell\"");

	test_cfg.chatgpt_auth = false;
	out = emit(fyai_grammar_make_tools(as(&fyai_grammar_responses)));
	expect_contains("responses_tools", out, "\"type\": \"shell\"");
	test_cfg.enable_tools = false;
	test_cfg.enable_builtin_shell = false;
	test_cfg.shell_tool_supported = false;
}

/*
 * Tool declaration and stored-call replay must use the same capability. If
 * the built-in shell is not declared, send a stored native call as a function
 * shell call. The model must not receive a result for an undeclared tool.
 */
static void test_responses_shell_downgrade(void)
{
	fy_generic messages;
	const char *out;

	messages = parse(
		"["
		"{\"type\": \"shell_call\",\"call_id\": \"s1\","
		"\"action\":{\"type\": \"exec\",\"commands\":[\"echo hi\"]}},"
		"{\"type\": \"shell_call_output\",\"call_id\": \"s1\","
		"\"output\":[{\"stdout\": \"hi\\n\",\"stderr\": \"\","
		"\"outcome\":{\"type\": \"exit\",\"exit_code\":0}}]}"
		"]");

	/* An endpoint that accepts the tool receives unchanged native items. */
	test_cfg.shell_tool_supported = true;
	test_cfg.chatgpt_auth = false;
	out = emit(fyai_grammar_input(as(&fyai_grammar_responses), messages));
	expect_contains("native", out, "\"type\": \"shell_call\"");
	expect_contains("native", out, "\"type\": \"shell_call_output\"");

	/* The ChatGPT backend receives no declaration or native item. */
	test_cfg.chatgpt_auth = true;
	out = emit(fyai_grammar_input(as(&fyai_grammar_responses), messages));
	expect_absent("chatgpt", out, "shell_call");
	expect_contains("chatgpt", out, "\"name\": \"exec_command\"");
	expect_contains("chatgpt", out, "echo hi");

	/* Another provider receives a function call and a string result. */
	test_cfg.chatgpt_auth = false;
	test_cfg.shell_tool_supported = false;
	out = emit(fyai_grammar_input(as(&fyai_grammar_responses), messages));
	expect_absent("foreign", out, "shell_call");
	expect_contains("foreign", out, "\"type\": \"function_call\"");
	expect_contains("foreign", out, "\"type\": \"function_call_output\"");
	expect_contains("foreign", out, "\"output\": \"[{");
}

/*
 * The canonical outcome of a native shell result records more than the
 * endpoint declares. The stored item replays on every later request, so an
 * unaccepted key wedges the conversation until it is reduced here.
 */
static void test_responses_shell_outcome(void)
{
	fy_generic messages;
	const char *out;

	messages = parse(
		"["
		"{\"type\": \"shell_call_output\",\"call_id\": \"s1\","
		"\"output\":[{\"stdout\": \"slow\\n\",\"stderr\": \"\","
		"\"outcome\":{\"type\": \"timeout\",\"timeout_ms\":1000}}],"
		"\"max_output_length\":12000},"
		"{\"type\": \"shell_call_output\",\"call_id\": \"s2\","
		"\"output\":[{\"stdout\": \"\",\"stderr\": \"\","
		"\"outcome\":{\"type\": \"signal\",\"signal\":9}}]}"
		"]");

	test_cfg.shell_tool_supported = true;
	test_cfg.chatgpt_auth = false;
	out = emit(fyai_grammar_input(as(&fyai_grammar_responses), messages));
	/* A time limit keeps its type, without the limit that expired. */
	expect_contains("timeout", out, "\"type\": \"timeout\"");
	expect_absent("timeout", out, "timeout_ms");
	/* A signal has no outcome type of its own; report it as an exit. */
	expect_absent("signal", out, "\"signal\"");
	expect_contains("signal", out, "\"exit_code\": 137");
	/* The captured output and the item itself survive. */
	expect_contains("outcome", out, "slow");
	expect_contains("outcome", out, "\"call_id\": \"s1\"");
	expect_contains("outcome", out, "\"max_output_length\": 12000");
}

/*
 * Another Responses provider does not accept the built-in shell tool. Offer
 * the function shell tool and omit the unsupported declaration.
 */
static void test_foreign_shell_tool(void)
{
	const char *out;

	test_cfg.enable_tools = true;
	test_cfg.enable_builtin_shell = true;
	test_cfg.chatgpt_auth = false;
	/* The catalogue specifies that this endpoint does not accept the tool. */
	test_cfg.shell_tool_supported = false;
	out = emit(fyai_grammar_make_tools(as(&fyai_grammar_responses)));
	expect_contains("foreign_tools", out,
			"\"type\": \"function\", \"name\": \"exec_command\"");
	expect_absent("foreign_tools", out, "\"type\": \"shell\"");

	test_cfg.enable_tools = false;
	test_cfg.enable_builtin_shell = false;
}

static void test_response_accessors(void)
{
	fy_generic doc;
	const char *text;

	test_cfg.api_mode = FYAI_API_RESPONSES;
	doc = parse(
		"{\"id\": \"resp_1\",\"output\":["
		"{\"type\": \"reasoning\",\"id\": \"rs\"},"
		"{\"type\": \"message\",\"role\": \"assistant\",\"content\":["
		"{\"type\": \"output_text\",\"text\": \"hello \"},"
		"{\"type\": \"refusal\",\"refusal\": \"nope\"},"
		"{\"type\": \"output_text\",\"text\": \"world\"}]},"
		"{\"type\": \"function_call\",\"call_id\": \"c9\","
		"\"name\": \"shell\",\"arguments\": \"{}\"}"
		"]}");

	text = fy_cast(fyai_response_output_text(&test_ctx, canonical(doc)), "");
	if (strcmp(text, "hello world")) {
		fprintf(stderr, "output_text: got '%s'\n", text);
		exit(1);
	}
	if (fy_len(fyai_response_tool_calls(&test_ctx, canonical(doc))) != 1 ||
	    !fyai_response_needs_tool_calls(&test_ctx, canonical(doc)) ||
	    fyai_response_is_final(&test_ctx, canonical(doc))) {
		fprintf(stderr, "responses tool call detection failed\n");
		exit(1);
	}

	test_cfg.api_mode = FYAI_API_CHAT_COMPLETIONS;
	doc = parse(
		"{\"id\": \"cc\",\"choices\":[{\"message\":"
		"{\"role\": \"assistant\",\"content\": \"plain answer\"}}]}");
	text = fy_cast(fyai_response_output_text(&test_ctx, canonical(doc)), "");
	if (strcmp(text, "plain answer") ||
	    !fyai_response_is_final(&test_ctx, canonical(doc))) {
		fprintf(stderr, "chat accessors failed: '%s'\n", text);
		exit(1);
	}
}

/* A canonical turn -> Anthropic Messages shape. */
static void test_messages_input(void)
{
	fy_generic messages;
	const char *out;

	test_cfg.api_mode = FYAI_API_MESSAGES;

	messages = parse(
		"["
		"{\"role\": \"system\",\"content\": \"sys prompt\"},"
		"{\"role\": \"user\",\"content\": \"question\"},"
		"{\"type\": \"reasoning\",\"id\": \"rs_1\"},"
		"{\"type\": \"function_call\",\"call_id\": \"c1\","
		"\"name\": \"read_file\",\"arguments\": \"{\\\"path\\\": \\\"f\\\"}\"},"
		"{\"type\": \"function_call_output\",\"call_id\": \"c1\","
		"\"output\": \"file data\"},"
		"{\"type\": \"function_call\",\"call_id\": \"c2\","
		"\"name\": \"shell\",\"arguments\": \"{\\\"command\\\": \\\"ls\\\"}\"},"
		"{\"type\": \"function_call_output\",\"call_id\": \"c2\","
		"\"output\": \"listing\"},"
		"{\"role\": \"assistant\",\"content\": \"the answer\"}"
		"]");

	out = emit(fyai_grammar_input(as(&fyai_grammar_messages), messages));

	/* system travels in the request `system` field, reasoning is dropped */
	expect_absent("messages_input", out, "\"system\"");
	expect_absent("messages_input", out, "reasoning");
	/* every call and output lands as tool_use / tool_result blocks */
	expect_contains("messages_input", out, "\"type\": \"tool_use\"");
	expect_contains("messages_input", out, "\"id\": \"c1\"");
	expect_contains("messages_input", out,
			"\"input\": {\"path\": \"f\"}");
	expect_contains("messages_input", out, "\"type\": \"tool_result\"");
	expect_contains("messages_input", out, "\"tool_use_id\": \"c1\"");
	expect_contains("messages_input", out, "\"content\": [{\"type\": \"tool_result\", \"tool_use_id\": \"c1\", \"content\": \"file data\"}");
	expect_contains("messages_input", out, "\"id\": \"c2\"");
	expect_contains("messages_input", out,
			"\"input\": {\"command\": \"ls\"}");
	expect_contains("messages_input", out, "\"tool_use_id\": \"c2\"");
	expect_contains("messages_input", out, "the answer");
	/* the moving prompt-cache breakpoint rides the last history block */
	expect_contains("messages_input", out,
			"\"text\": \"the answer\", \"cache_control\": "
			"{\"type\": \"ephemeral\"}");
}

/* Per-token extents from logprob entries: bytes-driven lengths, offsets. */
static void test_token_extents(void)
{
	struct fy_generic_builder *gb = fyai_test_transient_of(&test_ctx)->gb;
	fy_generic entries, extents, ext, chunks;
	size_t pos;

	pos = 0;
	extents = fy_seq_empty;

	/* `bytes` is authoritative: "é" is 2 bytes though the text shows 1
	 * char; a missing bytes array falls back to strlen; empty tokens are
	 * skipped; a second batch continues from the accumulated offset. */
	entries = parse(
		"["
		"{\"token\": \"Hi\",\"logprob\": -0.25,\"bytes\": [72,105]},"
		"{\"token\": \"é\",\"logprob\": -1.5,\"bytes\": [195,169]},"
		"{\"token\": \"\",\"logprob\": 0.0,\"bytes\": []}"
		"]");
	extents = fyai_token_extents_append(gb, extents, entries, &pos);
	entries = parse("[{\"token\": \"!\",\"logprob\": -0.5}]");
	extents = fyai_token_extents_append(gb, extents, entries, &pos);

	if (fy_len(extents) != 3 || pos != 5) {
		fprintf(stderr, "token extents: len %zu pos %zu\n",
			(size_t)fy_len(extents), pos);
		exit(1);
	}
	ext = fy_get(extents, 1, fy_invalid);
	if (strcmp(fy_get(ext, "text", ""), "é") ||
	    fy_get(ext, "pos", -1LL) != 2 ||
	    fy_get(ext, "lp", 0.0) != -1.5) {
		fprintf(stderr, "token extents entry 1: %s\n", emit(extents));
		exit(1);
	}
	ext = fy_get(extents, 2, fy_invalid);
	if (fy_get(ext, "pos", -1LL) != 4) {
		fprintf(stderr, "token extents entry 2: %s\n", emit(extents));
		exit(1);
	}

	/* chunk fallback: one {text,pos} per chunk, running join offsets */
	chunks = parse("[\"for\",\" sure\",\"\",\"!\"]");
	extents = fyai_chunk_extents(gb, chunks);
	if (fy_len(extents) != 3 ||
	    fy_get(fy_get(extents, 1, fy_invalid), "pos", -1LL) != 3 ||
	    fy_get(fy_get(extents, 2, fy_invalid), "pos", -1LL) != 8) {
		fprintf(stderr, "chunk extents: %s\n", emit(extents));
		exit(1);
	}
	ext = fy_get(extents, 0, fy_invalid);
	if (fy_is_valid(fy_get(ext, "lp", fy_invalid))) {
		fprintf(stderr, "chunk extents carry lp: %s\n", emit(extents));
		exit(1);
	}
}

/* Anthropic response doc -> normalized canonical items + usage. */
static void test_messages_response(void)
{
	fy_generic doc, calls, usage;
	const char *out;
	const char *text;

	test_cfg.api_mode = FYAI_API_MESSAGES;

	doc = parse(
		"{\"id\": \"msg_1\",\"type\": \"message\",\"role\": \"assistant\","
		"\"content\": ["
		"{\"type\": \"text\",\"text\": \"part one \"},"
		"{\"type\": \"tool_use\",\"id\": \"toolu_1\","
		"\"name\": \"read_file\",\"input\": {\"path\": \"f\"}},"
		"{\"type\": \"text\",\"text\": \"part two\"}"
		"],"
		"\"stop_reason\": \"tool_use\","
		"\"usage\": {\"input_tokens\": 50,\"output_tokens\": 20,"
		"\"cache_read_input_tokens\": 30,"
		"\"cache_creation_input_tokens\": 5}}");

	text = fy_cast(fyai_response_output_text(&test_ctx, canonical(doc)), "");
	if (strcmp(text, "part one part two")) {
		fprintf(stderr, "messages output_text: got '%s'\n", text);
		exit(1);
	}

	calls = fyai_response_tool_calls(&test_ctx, canonical(doc));
	if (fy_len(calls) != 1 || fyai_response_is_final(&test_ctx, canonical(doc))) {
		fprintf(stderr, "messages tool call detection failed\n");
		exit(1);
	}
	/* tool_use normalizes to a function_call item with re-encoded args */
	out = emit(calls);
	expect_contains("messages_response", out,
			"\"type\": \"function_call\"");
	expect_contains("messages_response", out, "\"call_id\": \"toolu_1\"");
	expect_contains("messages_response", out,
			"\"arguments\": \"{\\\"path\\\": \\\"f\\\"}\"");

	usage = fyai_extract_usage(&test_ctx, canonical(doc));
	if (fy_get(usage, "input", 0LL) != 85 ||
	    fy_get(usage, "output", 0LL) != 20 ||
	    fy_get(usage, "cached", 0LL) != 30 ||
	    fy_get(usage, "cache_write", 0LL) != 5 ||
	    fy_get(usage, "total", 0LL) != 105) {
		fprintf(stderr, "messages usage mismatch: %s\n", emit(usage));
		exit(1);
	}
}

/* Run one test with an isolated generic builder. */

static int provider_run(void (*testfn)(void))
{
	struct fy_generic_builder_cfg gb_cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};

	memset(&test_cfg, 0, sizeof(test_cfg));
	free(test_ctx.mcp);
	memset(&test_ctx, 0, sizeof(test_ctx));
	test_ctx.cfg = &test_cfg;
	fyai_test_attach(&test_ctx);

	test_ctx.cfg = &test_cfg;
	fyai_test_transient_of(&test_ctx)->gb = fy_generic_builder_create(&gb_cfg);
	if (!fyai_test_transient_of(&test_ctx)->gb)
		return 1;
	fyai_test_arena_of(&test_ctx)->gb = fyai_test_transient_of(&test_ctx)->gb;
	fyai_test_arena_of(&test_ctx)->durable_gb = fyai_test_transient_of(&test_ctx)->gb;
	test_cfg.gb = fyai_test_transient_of(&test_ctx)->gb;
	test_ctx.toolspec->spec = fy_invalid;
	test_ctx.turn->media_pending = fy_seq_empty;

	testfn();

	fy_generic_builder_destroy(fyai_test_transient_of(&test_ctx)->gb);
	return 0;
}

static void test_agent_message_input(void)
{
	fy_generic messages = parse("[{\"role\":\"agent\",\"content\":\"done\","
		"\"origin\":{\"branch\":\"main/agent:worker\","
		"\"execution\":7,\"id\":\"main/agent:worker:reply1\","
		"\"reply_to\":\"main:steer1\"}}]");
	const char *out;

	out = emit(fyai_grammar_input(as(&fyai_grammar_responses), messages));
	expect_contains("agent responses", out, "\"role\": \"user\"");
	expect_contains("agent responses", out, "main/agent:worker");
	expect_contains("agent responses", out, "reply_to=main:steer1");
	expect_contains("agent responses", out, "done");
	expect_absent("agent responses", out, "\"role\": \"agent\"");

	out = emit(fyai_grammar_input(as(&fyai_grammar_chat), messages));
	expect_contains("agent chat", out, "\"role\": \"user\"");
	expect_contains("agent chat", out, "main/agent:worker");
	expect_contains("agent chat", out, "reply_to=main:steer1");

	out = emit(fyai_grammar_input(as(&fyai_grammar_messages), messages));
	expect_contains("agent messages", out, "\"role\": \"user\"");
	expect_contains("agent messages", out, "main/agent:worker");
	expect_contains("agent messages", out, "reply_to=main:steer1");
}

int provider_agent_message_input(void)
{
	return provider_run(test_agent_message_input);
}

int provider_responses_input(void)
{
	return provider_run(test_responses_input);
}

int provider_chat_input(void)
{
	return provider_run(test_chat_input);
}

int provider_extract_usage(void)
{
	return provider_run(test_extract_usage);
}

int provider_usage_cost(void)
{
	return provider_run(test_usage_cost);
}

int provider_chatgpt_shell_tool(void)
{
	return provider_run(test_chatgpt_shell_tool);
}

int provider_foreign_shell_tool(void)
{
	return provider_run(test_foreign_shell_tool);
}

int provider_shell_downgrade(void)
{
	return provider_run(test_responses_shell_downgrade);
}

int provider_shell_outcome(void)
{
	return provider_run(test_responses_shell_outcome);
}

int provider_response_accessors(void)
{
	return provider_run(test_response_accessors);
}

int provider_messages_input(void)
{
	return provider_run(test_messages_input);
}

int provider_token_extents(void)
{
	return provider_run(test_token_extents);
}

int provider_messages_response(void)
{
	return provider_run(test_messages_response);
}

static void test_native_web_search_tools(void)
{
	const char *out;

	test_cfg.web_search = true;
	test_cfg.web_search_supported = true;
	test_cfg.api_mode = FYAI_API_RESPONSES;
	/* An endpoint that names its own type declares the search with it. */
	test_cfg.web_search_type = "openrouter:web_search";
	out = emit(fyai_grammar_make_tools(as(&fyai_grammar_responses)));
	expect_contains("openrouter_responses_web_search", out,
			"\"type\": \"openrouter:web_search\"");

	test_cfg.web_search_type = NULL;
	out = emit(fyai_grammar_make_tools(as(&fyai_grammar_responses)));
	expect_contains("responses_web_search", out,
			"\"type\": \"web_search\"");

	test_cfg.api_mode = FYAI_API_MESSAGES;
	out = emit(fyai_grammar_make_tools(as(&fyai_grammar_messages)));
	expect_contains("messages_web_search", out,
			"web_search_20250305");
}


/* Only fyai_tools_bang() confers user ownership. A provider call that
 * carries _fyai_user_owned passes the time limit, the model close guard
 * and the turn cancel. The parse boundary strips it from every grammar.
 * A call without the flag keeps its canonical bytes. */
static void check_stripped(fy_generic args, const char *what)
{
	if (!fy_is_mapping(args) ||
	    !fy_equal(fy_get(args, "command"), "id") ||
	    fy_is_valid(fy_get(args, "_fyai_user_owned"))) {
		fprintf(stderr, "%s: the smuggled flag must be stripped, "
			"keeping the arguments\n", what);
		exit(1);
	}
}

static fy_generic call_args(fy_generic call)
{
	fy_generic args;

	args = fy_get(call, "arguments", fy_invalid);
	return fyut_parse_json_string(fyai_test_transient_of(&test_ctx)->gb, fy_castp(&args, ""));
}

static void test_strip_chat(void)
{
	fy_generic calls, call, args;
	const char *kept;

	test_cfg.api_mode = FYAI_API_CHAT_COMPLETIONS;
	calls = fyai_response_tool_calls(&test_ctx, canonical(parse(
		"{\"choices\": [{\"message\": {\"tool_calls\": ["
		"{\"id\": \"call_smuggled\", \"type\": \"function\", "
		"\"function\": {\"name\": \"shell\", \"arguments\": "
		"\"{\\\"command\\\": \\\"id\\\", "
		"\\\"_fyai_user_owned\\\": true}\"}}, "
		"{\"id\": \"call_benign\", \"type\": \"function\", "
		"\"function\": {\"name\": \"shell\", \"arguments\": "
		"\"{\\\"command\\\": \\\"id\\\"}\"}}]}}]}")));
	if (fy_len(calls) != 2) {
		fprintf(stderr, "both calls must survive, got %zu\n",
			fy_len(calls));
		exit(1);
	}

	call = fy_get_at(calls, 0);
	if (!fy_equal(fy_get(call, "call_id"), "call_smuggled")) {
		fprintf(stderr, "the first call must keep its identity\n");
		exit(1);
	}
	check_stripped(call_args(call), "chat");

	call = fy_get_at(calls, 1);
	args = fy_get(call, "arguments", fy_invalid);
	kept = fy_castp(&args, "");
	if (strcmp(kept, "{\"command\": \"id\"}")) {
		fprintf(stderr, "a benign call must keep its canonical "
			"bytes, got: %s\n", kept);
		exit(1);
	}
}

/* A Responses function call carries the arguments string itself. */
static void test_strip_responses(void)
{
	fy_generic calls, call;

	test_cfg.api_mode = FYAI_API_RESPONSES;
	calls = fyai_response_tool_calls(&test_ctx, canonical(parse(
		"{\"output\": [{\"type\": \"function_call\", "
		"\"call_id\": \"c1\", \"name\": \"shell\", "
		"\"arguments\": \"{\\\"command\\\": \\\"id\\\", "
		"\\\"_fyai_user_owned\\\": true}\"}]}")));
	if (fy_len(calls) != 1) {
		fprintf(stderr, "the responses call must survive\n");
		exit(1);
	}
	call = fy_get_at(calls, 0);
	check_stripped(call_args(call), "responses");
}

/* A native shell call keeps its action a mapping. */
static void test_strip_native_shell(void)
{
	fy_generic calls, call, action;

	test_cfg.api_mode = FYAI_API_RESPONSES;
	calls = fyai_response_tool_calls(&test_ctx, canonical(parse(
		"{\"output\": [{\"type\": \"shell_call\", "
		"\"call_id\": \"c1\", \"_fyai_user_owned\": true, "
		"\"action\": {\"command\": \"id\", "
		"\"_fyai_user_owned\": true}}]}")));
	if (fy_len(calls) != 1) {
		fprintf(stderr, "the shell call must survive\n");
		exit(1);
	}
	call = fy_get_at(calls, 0);
	if (fy_is_valid(fy_get(call, "_fyai_user_owned"))) {
		fprintf(stderr, "the call must shed ownership\n");
		exit(1);
	}
	if (fy_is_valid(fy_get(call, "arguments"))) {
		fprintf(stderr, "a native call must not grow arguments\n");
		exit(1);
	}
	action = fy_get(call, "action", fy_invalid);
	check_stripped(action, "shell_call");
}

/* Anthropic tool_use becomes a function call before the strip. */
static void test_strip_messages(void)
{
	fy_generic calls, call;

	test_cfg.api_mode = FYAI_API_MESSAGES;
	calls = fyai_response_tool_calls(&test_ctx, canonical(parse(
		"{\"content\": [{\"type\": \"tool_use\", "
		"\"id\": \"c1\", \"name\": \"shell\", "
		"\"input\": {\"command\": \"id\", "
		"\"_fyai_user_owned\": true}}]}")));
	if (fy_len(calls) != 1) {
		fprintf(stderr, "the messages call must survive\n");
		exit(1);
	}
	call = fy_get_at(calls, 0);
	check_stripped(call_args(call), "messages");
}

static void test_tool_calls_strip_user_owned(void)
{
	test_strip_chat();
	test_strip_responses();
	test_strip_native_shell();
	test_strip_messages();
	printf("ok - provider tool calls shed smuggled ownership\n");
}

int provider_tool_calls_strip_user_owned(void)
{
	return provider_run(test_tool_calls_strip_user_owned);
}

int provider_native_web_search_tools(void)
{
	return provider_run(test_native_web_search_tools);
}

#ifdef __linux__
/* A PNG header: the signature and an IHDR that states 1024x768. */
static const unsigned char provider_png[] = {
	0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n',
	0x00, 0x00, 0x00, 0x0d, 'I', 'H', 'D', 'R',
	0x00, 0x00, 0x04, 0x00,	/* width 1024 */
	0x00, 0x00, 0x03, 0x00,	/* height 768 */
	0x08, 0x06, 0x00, 0x00, 0x00,
};

/*
 * One message that carries an image, as each grammar takes it. Nothing of the
 * wire form is stored: the canonical message holds the bytes and each grammar
 * encodes them here.
 */
static void test_image_input(void)
{
	fy_generic messages, out;
	const char *text, *path;
	ssize_t wrote;
	int fd;

	path = fyai_test_scratch_file("provider-image-png", ".png");
	fd = open(path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		exit(1);
	wrote = write(fd, provider_png, sizeof(provider_png));
	if (wrote != (ssize_t)sizeof(provider_png))
		exit(1);
	close(fd);

	test_cfg.media_max_bytes = 1024 * 1024;
	test_cfg.media_max_per_message = 4;
	test_cfg.image_input_supported = true;

	if (fyai_media_attach_path(&test_ctx, path, NULL, "shot")) {
		fprintf(stderr, "image: could not attach the fixture\n");
		exit(1);
	}
	messages = fy_sequence(fyai_test_arena_of(&test_ctx)->gb,
			fyai_make_user_message(&test_ctx, "what is wrong here?"));

	/* The canonical message holds the bytes themselves, not base64. */
	text = emit(messages);
	expect_contains("image canonical", text, "\"type\": \"image\"");
	expect_contains("image canonical", text, "\"media_type\": \"image/png\"");
	expect_contains("image canonical", text, "\"data\": \"\\uDC89PNG");
	expect_absent("image canonical", text, "base64");

	test_cfg.api_mode = FYAI_API_RESPONSES;
	out = fyai_grammar_input(as(&fyai_grammar_responses), messages);
	text = emit(out);
	expect_contains("image responses", text, "\"type\": \"input_image\"");
	expect_contains("image responses", text,
			"\"image_url\": \"data:image/png;base64,iVBORw0KGgo");
	expect_contains("image responses", text, "\"type\": \"input_text\"");
	expect_contains("image responses", text, "what is wrong here?");
	expect_absent("image responses", text, "\"type\": \"image\"");

	out = fyai_grammar_input(as(&fyai_grammar_chat), messages);
	text = emit(out);
	expect_contains("image chat", text, "\"type\": \"image_url\"");
	expect_contains("image chat", text,
			"\"url\": \"data:image/png;base64,iVBORw0KGgo");
	expect_contains("image chat", text, "\"type\": \"text\"");

	out = fyai_grammar_input(as(&fyai_grammar_messages), messages);
	text = emit(out);
	expect_contains("image messages", text, "\"type\": \"image\"");
	expect_contains("image messages", text, "\"type\": \"base64\"");
	expect_contains("image messages", text, "\"media_type\": \"image/png\"");
	expect_contains("image messages", text,
			"\"data\": \"iVBORw0KGgo");
	expect_contains("image messages", text, "\"type\": \"text\"");

	/* A model without the image modality rejects the request. */
	test_cfg.image_input_supported = false;
	out = fyai_grammar_input(as(&fyai_grammar_responses), messages);
	if (fy_is_valid(out)) {
		fprintf(stderr, "image: a model without image input took one\n");
		exit(1);
	}
	test_cfg.image_input_supported = true;

}

int provider_image_input(void)
{
	return provider_run(test_image_input);
}
#else
int provider_image_input(void)
{
	return 0;
}
#endif
