/*
 * fyai_tool_spec_test.c - unit tests for the built-in tool specifications
 * (data/tools.yaml, see doc/tools-yaml.md)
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

#include "fyai.h"
#include "fyai_tool_spec.h"
#include "fyai_tool_template.h"
#include "fyai_tool_meter.h"
#include "fyai_tool_registry.h"
#include <sys/stat.h>
#include <unistd.h>

#include "fyai_test.h"
#include "fyai_test_registry.h"
#include "fyai_test_diag.h"

FYAI_TEST_ENTRY(tools, descriptions, tools_descriptions)
FYAI_TEST_ENTRY(tools, filtered, tools_filtered)
FYAI_TEST_ENTRY(tools, personas, tools_personas)
FYAI_TEST_ENTRY(tools, cache, tools_cache)
FYAI_TEST_ENTRY(tools, templates, tools_templates)
FYAI_TEST_ENTRY(tools, registry, tools_registry)
FYAI_TEST_ENTRY(tools, result_format, tools_result_format)
FYAI_TEST_ENTRY(tools, meter, tools_meter)

static struct fyai_cfg test_cfg;
static struct fyai_ctx test_ctx;

static int tools_setup(void)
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
	fyai_test_arena_of(&test_ctx)->durable_gb = fyai_test_transient_of(&test_ctx)->gb;
	fyai_test_arena_of(&test_ctx)->gb = fyai_test_transient_of(&test_ctx)->gb;
	test_cfg.gb = fyai_test_transient_of(&test_ctx)->gb;
	test_ctx.toolspec->spec = fy_invalid;
	return 0;
}

static void tools_teardown(void)
{
	fy_generic_builder_destroy(fyai_test_transient_of(&test_ctx)->gb);
}

static int tools_run(void (*testfn)(void))
{
	if (tools_setup())
		return 1;
	testfn();
	tools_teardown();
	return 0;
}

static fy_generic tool_by_name(fy_generic tools, const char *name)
{
	fy_generic tool, fn, n;

	fy_foreach(tool, tools) {
		fn = fy_get(tool, "function");
		n = fy_get(fn, "name");
		if (fy_equal(n, name))
			return tool;
	}
	return fy_invalid;
}

/*
 * The schema of property @prop of the parameters of tool @name. One call for
 * each step: a deep nest of fy_get() expands to megabytes.
 */
static fy_generic param_prop(fy_generic tools, const char *name, const char *prop)
{
	fy_generic v = tool_by_name(tools, name);

	v = fy_get(v, "function");
	v = fy_get(v, "parameters");
	v = fy_get(v, "properties");
	return fy_get(v, prop);
}

static fy_generic param_type(fy_generic tools, const char *name, const char *prop)
{
	return fy_get(param_prop(tools, name, prop), "type");
}

/* The configuration with one persona, built a level at a time. */
static fy_generic personas_doc(struct fy_generic_builder *gb)
{
	fy_generic triage, personas;

	triage = fy_mapping(gb, "description", "Triage persona");
	personas = fy_mapping(gb, "triage", triage);
	return fy_mapping(gb, "agent", fy_mapping(gb, "personas", personas));
}

static fy_generic persona_description(fy_generic tools)
{
	fy_generic tool = tool_by_name(tools, "agent");

	return fy_get(fy_get(fy_get(fy_get(fy_get(tool, "function"),
					   "parameters"), "properties"),
			     "persona"), "description");
}

static void fail(const char *msg)
{
	fprintf(stderr, "FAIL %s\n", msg);
	exit(1);
}

static void require(bool cond, const char *msg)
{
	if (!cond)
		fail(msg);
}

/* ---- tests ---- */

static void test_descriptions(void)
{
	fy_generic tools = make_tools(&test_ctx);
	fy_generic tool, fn, params, props, prop, desc, items;
	size_t i, n;

	fy_foreach(tool, tools) {
		fn = fy_get(tool, "function");
		desc = fy_get(fn, "description");
		require(fy_is_string(desc),
			"tool description must be a string");
		require(*fy_castp(&desc, ""), "tool description must not be empty");

		params = fy_get(fn, "parameters");
		props = fy_get(params, "properties");
		n = fy_generic_mapping_get_pair_count(props);
		for (i = 0; i < n; i++) {
			prop = fy_generic_mapping_get_at_value(props, i);
			desc = fy_get(prop, "description");
			require(fy_is_string(desc),
				"property description must be a string");
			require(*fy_castp(&desc, ""),
				"property description must not be empty");
		}
	}

	/* property schema types */
	require(fy_equal(param_type(tools, "exec_command", "timeout"), "integer"),
		"shell.timeout type");
	require(fy_equal(param_type(tools, "agent", "timeout"), "integer"),
		"agent.timeout type");
	require(fy_equal(param_type(tools, "ask_user", "questions"), "array"),
		"ask_user.questions type");
	items = fy_get(param_prop(tools, "ask_user", "questions"), "items");
	require(fy_equal(fy_get(items, "type"), "object"),
		"ask_user.questions items");
}

static void test_filtered(void)
{
	fy_generic tools, tool, fn, n;
	bool has_ask_user = false;
	bool has_ask_parent = false;
	bool has_agent = false;

	/* A plain context keeps all tools. */
	tools = make_tools_filtered(&test_ctx);
	fy_foreach(tool, tools) {
		fn = fy_get(tool, "function");
		n = fy_get(fn, "name");
		if (fy_equal(n, "ask_user"))
			has_ask_user = true;
		if (fy_equal(n, "ask_parent"))
			has_ask_parent = true;
		if (fy_equal(n, "agent"))
			has_agent = true;
	}
	require(has_ask_user && !has_ask_parent && has_agent,
		"root has ask_user, not ask_parent");

	/* A sub-agent context removes agent and parent agent controls. */
	test_cfg.agent_child = true;
	test_ctx.jobs->rpc = (struct jsonrpc_conn *)1;
	tools = make_tools_filtered(&test_ctx);
	has_ask_user = has_ask_parent = has_agent = false;
	fy_foreach(tool, tools) {
		fn = fy_get(tool, "function");
		n = fy_get(fn, "name");
		if (fy_equal(n, "ask_user"))
			has_ask_user = true;
		if (fy_equal(n, "ask_parent"))
			has_ask_parent = true;
		if (fy_equal(n, "agent"))
			has_agent = true;
	}
	require(!has_ask_user && has_ask_parent && !has_agent,
		"delegated agent has ask_parent, not ask_user");

	/* An admitted agent can delegate recursively. */
	test_ctx.astate->execution = 3;
	tools = make_tools_filtered(&test_ctx);
	has_ask_user = has_ask_parent = has_agent = false;
	fy_foreach(tool, tools) {
		n = fy_get(fy_get(tool, "function"), "name");
		if (fy_equal(n, "ask_user"))
			has_ask_user = true;
		if (fy_equal(n, "ask_parent"))
			has_ask_parent = true;
		if (fy_equal(n, "agent"))
			has_agent = true;
	}
	require(!has_ask_user && has_ask_parent && has_agent,
		"recursive agent keeps delegation and ask_parent");

	/* A user-resumed branch has no parent connection. */
	test_ctx.jobs->rpc = NULL;
	test_ctx.astate->execution = 0;
	tools = make_tools_filtered(&test_ctx);
	has_ask_user = has_ask_parent = false;
	fy_foreach(tool, tools) {
		n = fy_get(fy_get(tool, "function"), "name");
		if (fy_equal(n, "ask_user"))
			has_ask_user = true;
		if (fy_equal(n, "ask_parent"))
			has_ask_parent = true;
	}
	require(has_ask_user && !has_ask_parent,
		"user-resumed agent has ask_user again");
}

static void test_personas(void)
{
	fy_generic config_doc = personas_doc(fyai_test_arena_of(&test_ctx)->gb);
	fy_generic tools, tool, fn, params, props, persona, desc;
	const char *want =
		"Optional named persona for the sub-agent. Available:\n"
		"- `triage`: Triage persona";

	test_cfg.config_doc = config_doc;
	tools = make_tools_filtered(&test_ctx);

	tool = tool_by_name(tools, "agent");
	require(fy_is_valid(tool), "agent tool missing");
	fn = fy_get(tool, "function");
	params = fy_get(fn, "parameters");
	props = fy_get(params, "properties");
	persona = fy_get(props, "persona");
	desc = fy_get(persona, "description");
	require(fy_equal(desc, want), "persona description not enriched");
}

static void test_cache(void)
{
	fy_generic personas, first, second, desc;

	first = make_tools_filtered(&test_ctx);
	second = make_tools_filtered(&test_ctx);
	require(fy_equal(first, second), "the cached tool set must be stable");
	require(fy_equal(first, test_ctx.toolspec->spec),
		"the context must keep the cached tool set");

	personas = personas_doc(fyai_test_arena_of(&test_ctx)->gb);
	test_cfg.config_doc = personas;
	test_cfg.config_generation++;
	second = make_tools_filtered(&test_ctx);
	desc = persona_description(second);
	require(strstr(fy_castp(&desc, ""), "triage") != NULL,
		"a configuration change must rebuild the tool set");
}

/* ---- entries ---- */

int tools_descriptions(void)
{
	return tools_run(test_descriptions);
}

int tools_filtered(void)
{
	return tools_run(test_filtered);
}

int tools_personas(void)
{
	return tools_run(test_personas);
}

int tools_cache(void)
{
	return tools_run(test_cache);
}

/* Every {{name}} in the embedded tools is a name that has a value. */
static void template_names_known(fy_generic tree)
{
	fy_generic key, item;
	const char *text, *open, *close, *name;
	char buffer[64];
	size_t length;

	if (fy_is_string(tree)) {
		text = fy_castp(&tree, "");
		for (open = strstr(text, "{{"); open; open = strstr(close + 2, "{{")) {
			close = strstr(open + 2, "}}");
			require(close, "an unclosed {{ in a tool description");
			length = (size_t)(close - open - 2);
			require(length < sizeof(buffer), "a placeholder name is too long");
			memcpy(buffer, open + 2, length);
			buffer[length] = '\0';
			require(fyai_tool_template_state(&test_ctx, buffer),
				"a tool description names an unknown placeholder");
		}
	} else if (fy_is_mapping(tree)) {
		fy_foreach_key_value(name, item, tree)
			template_names_known(item);
	} else if (fy_is_sequence(tree)) {
		fy_foreach(item, tree)
			template_names_known(item);
	}
	(void)key;
}

static bool template_has(fy_generic tree, const char *needle)
{
	fy_generic item;
	const char *name;

	if (fy_is_string(tree))
		return strstr(fy_castp(&tree, ""), needle) != NULL;
	if (fy_is_mapping(tree)) {
		fy_foreach_key_value(name, item, tree)
			if (template_has(item, needle))
				return true;
	} else if (fy_is_sequence(tree)) {
		fy_foreach(item, tree)
			if (template_has(item, needle))
				return true;
	}
	return false;
}

static void test_templates(void)
{
#ifdef __linux__
	char root[] = "/tmp/fyai-tool-template-XXXXXX", arena[PATH_MAX];
#endif
	fy_generic tools, agent;

	template_names_known(make_tools(&test_ctx));

	/* A run that cannot isolate says nothing of it, and offers no tool for it. */
	tools = make_tools_filtered(&test_ctx);
	require(!template_has(tools, "{{"), "a placeholder was not expanded");
	require(!template_has(tools, "templates"), "the templates are sent to the provider");
	require(!template_has(tools, "private copy"), "isolation is described but unavailable");
	require(fy_is_invalid(tool_by_name(tools, "project_view")), "project_view is offered");
	agent = tool_by_name(tools, "agent");
	require(!fy_is_valid(fy_get(fy_get(fy_get(fy_get(agent, "function"), "parameters"),
					   "properties"), "isolated")),
		"the isolated parameter is offered");

#ifdef __linux__
	/* With an arena in the project, isolation is optional, or on. */
	require(mkdtemp(root) != NULL, "mkdtemp");
	fyai_test_path(arena, sizeof(arena), "%s/.fyai", root);
	require(!mkdir(arena, 0700), "mkdir .fyai");
	fyai_test_path(arena, sizeof(arena), "%s/.fyai/arena", root);
	require(!mkdir(arena, 0700), "mkdir arena");
	test_cfg.arena_dir = arena;
	test_cfg.config_generation++;
	tools = make_tools_filtered(&test_ctx);
	require(template_has(tools, "set `isolated` to true"), "the optional text is missing");
	require(!template_has(tools, "isolated by default"), "the default text is present");
	require(fy_is_valid(tool_by_name(tools, "project_view")), "project_view is missing");

	test_cfg.config_doc = fy_mapping(fyai_test_arena_of(&test_ctx)->gb, "agent",
					 fy_mapping(fyai_test_arena_of(&test_ctx)->gb, "isolation", "view"));
	test_cfg.config_generation++;
	tools = make_tools_filtered(&test_ctx);
	require(template_has(tools, "isolated by default"), "the enabled text is missing");
	require(!template_has(tools, "{{"), "a placeholder was not expanded");

	test_cfg.arena_dir = NULL;
	require(!rmdir(arena), "remove the arena directory");
	fyai_test_path(arena, sizeof(arena), "%s/.fyai", root);
	require(!rmdir(arena), "remove .fyai");
	require(!rmdir(root), "remove the project");
#endif
}

/* Run read_file on @path from @offset for @limit lines; return its meter. */
static struct fyai_tool_meter read_meter(const char *path, long long offset,
					 long long limit)
{
	struct fy_generic_builder *gb = fyai_test_transient_of(&test_ctx)->gb;
	const struct fyai_tool_def *def = fyai_tool_find("read_file");
	struct fyai_tool_meter m;
	fy_generic args, result;
	bool ok = false;

	args = fy_mapping(gb, "path", path, "offset", offset, "limit", limit);
	result = def->run(&test_ctx, args, &ok);
	require(ok, "read_file failed");
	fyai_tool_meter_of("read_file", args, result, ok, &m);
	return m;
}

static bool meter_lines(const struct fyai_tool_meter *m, long long first,
			long long last, long long total)
{
	return m->kind == FYAI_TOOL_METER_LINES && m->first == first &&
	       m->last == last && m->total == total;
}

/*
 * Verify read_file meters (from truncation notes, full files, and tail reads)
 * and apply_patch meters (counting added and removed lines while excluding
 * unified-diff file headers).
 */
static void test_meter(void)
{
	struct fy_generic_builder *gb = fyai_test_transient_of(&test_ctx)->gb;
	char path[] = "/tmp/fyai-tool-meter-XXXXXX";
	struct fyai_tool_meter m;
	fy_generic args;
	FILE *fp;
	int fd, i;

	fd = mkstemp(path);
	require(fd >= 0, "mkstemp");
	fp = fdopen(fd, "w");
	require(fp != NULL, "fdopen");
	for (i = 1; i <= 200; i++)
		fprintf(fp, "line %d\n", i);
	require(!fclose(fp), "fclose");

	m = read_meter(path, 41, 40);
	require(meter_lines(&m, 41, 80, 200), "a window of the file");
	m = read_meter(path, 0, 0);
	require(meter_lines(&m, 1, 200, 200), "the whole file");
	m = read_meter(path, 181, 0);
	require(meter_lines(&m, 181, 200, 200), "the end of the file");
	m = read_meter(path, 500, 0);
	require(m.kind == FYAI_TOOL_METER_NONE, "a read past the end");
	require(!unlink(path), "unlink");

	args = fy_mapping(gb, "path", "x.bin");
	fyai_tool_meter_of("read_file", args,
			   fy_value(gb, "binary file: 12 bytes"), true, &m);
	require(m.kind == FYAI_TOOL_METER_BYTES && m.first == 0 && m.last == 12 &&
		m.total == 12, "a binary file counts bytes");
	fyai_tool_meter_of("read_file", args,
			   fy_value(gb, "image: a.png, image/png 4x3, 98 B "
					"(98 bytes)"), true, &m);
	require(m.kind == FYAI_TOOL_METER_BYTES && m.last == 98 &&
		m.total == 98, "an image counts bytes");
	fyai_tool_meter_of("read_file",
			   fy_mapping(gb, "path", "x.bin", "format", "hex"),
			   fy_value(gb, "0000  00\n[fyai: bytes 0-4095 of 9000; "
					"continue with format=hex "
					"offset_bytes=4096]\n"), true, &m);
	require(m.kind == FYAI_TOOL_METER_BYTES && m.first == 0 &&
		m.last == 4096 && m.total == 9000, "a window of bytes");
	/* A call that failed shows no meter. */
	fyai_tool_meter_of("read_file", args, fy_value(gb, "one\n"), false, &m);
	require(m.kind == FYAI_TOOL_METER_NONE, "a failed call");

	args = fy_mapping(gb, "patch",
		"--- a/f.c\n+++ b/f.c\n@@ -1,3 +1,4 @@\n ctx\n-old\n+new\n"
		"+more\n--- -- a removed row that a removed row follows\n"
		"--- x\n");
	fyai_tool_meter_of("apply_patch", args, fy_value(gb, "ok"), true, &m);
	require(m.kind == FYAI_TOOL_METER_DIFF && m.added == 2 &&
		m.removed == 3, "the lines of a unified diff");
	args = fy_mapping(gb, "patch",
		"*** Begin Patch\n*** Update File: f.c\n@@\n-a\n+b\n+c\n"
		"*** End Patch\n");
	fyai_tool_meter_of("apply_patch", args, fy_value(gb, "ok"), true, &m);
	require(m.kind == FYAI_TOOL_METER_DIFF && m.added == 2 &&
		m.removed == 1, "the lines of an apply_patch patch");
	fyai_tool_meter_of("shell", fy_mapping(gb, "command", "ls"),
			   fy_value(gb, "a\n"), true, &m);
	require(m.kind == FYAI_TOOL_METER_NONE, "a tool without a meter");
}

int tools_meter(void)
{
	return tools_run(test_meter);
}

int tools_templates(void)
{
	return tools_run(test_templates);
}

/* Every tool of data/tools.yaml is registered with all that it needs. */
static void test_registry(void)
{
	fy_generic tools = make_tools(&test_ctx);
	const struct fyai_tool_def *def, *other;
	fy_generic tool, gname;
	const char *name;
	size_t i, j;

	fy_foreach(tool, tools) {
		gname = fy_get(fy_get(tool, "function"), "name");
		name = fy_castp(&gname, "");
		def = fyai_tool_find(name);
		if (!def) {
			fprintf(stderr, "tool '%s' is not registered\n", name);
			fail("a tool of tools.yaml has no registry entry");
		}
		require(def->run, "a tool needs a run function");
		require(def->head || (def->flags & FYAI_TOOL_SILENT),
			"a tool needs a head or must be silent");
	}

	/* The entries are unique, named, and hosted ones have no local run. */
	for (i = 0; (def = fyai_tool_at(i)); i++) {
		require(def->name && *def->name, "an entry needs a name");
		require(!(def->flags & FYAI_TOOL_HOSTED) ||
			!def->run,
			"a hosted tool is run by the provider");
		for (j = i + 1; (other = fyai_tool_at(j)); j++)
			require(strcmp(def->name, other->name),
				"a tool is registered twice");
	}

	/* A call that reads the tables of the parent never runs in a job. */
	for (i = 0; i < 5; i++) {
		static const char *const parent[] = {
			"agent_input", "agent_message", "cancel",
			"shell_close", "time",
		};

		require(fyai_tool_has(parent[i], FYAI_TOOL_PARENT),
			"a tool of the parent runs in a job");
		require(fyai_tool_find(parent[i])->effect !=
			FYAI_TOOL_EFFECT_NONE || !strcmp(parent[i], "time"),
			"a tool that ends processes needs an ordering class");
	}
	/* A wait stays in the parent unless it waits for an event. */
	require(fyai_tool_find("wait")->in_parent, "wait needs an in_parent test");
	/* The wire name of the shell finds the shell. */
	require(fyai_tool_find("exec_command") == fyai_tool_find("shell"),
		"the wire name of the shell must find it");
	require(!fyai_tool_find("no_such_tool"), "an unknown name has no entry");
}

int tools_registry(void)
{
	return tools_run(test_registry);
}

static void test_result_format(void)
{
	const struct fyai_tool_def *def;
	fy_generic args;
	char *text;

	def = fyai_tool_find("list");
	require(def && def->format_result, "list result formatter missing");
	args = fy_mapping(fyai_test_arena_of(&test_ctx)->gb, "kind", "agents");
	text = def->format_result(&test_ctx, fyai_test_arena_of(&test_ctx)->gb, args,
		"{\"agents\":[{\"name\":\"beta\",\"state\":\"running\",\"view\":false}]}");
	require(text && strstr(text, "| Name | State | View |") &&
		strstr(text, "| beta | running | no |") &&
		!strstr(text, "{\"agents\""), "list result is a table");
	free(text);
	text = def->format_result(&test_ctx, fyai_test_arena_of(&test_ctx)->gb, args,
		"{\"agents\":[]}");
	require(text && strstr(text, "_none_"), "empty list has a readable note");
	free(text);

	def = fyai_tool_find("project_view");
	require(def && def->format_result, "project_view result formatter missing");
	args = fy_mapping(fyai_test_arena_of(&test_ctx)->gb, "action", "apply");
	text = def->format_result(&test_ctx, fyai_test_arena_of(&test_ctx)->gb, args,
		"{\"applied\":1,\"satisfied\":0,\"conflicts\":0,\"skipped\":0,"
		"\"changes\":[{\"path\":\"a.c\",\"status\":\"changed\","
		"\"action\":\"applied\",\"reason\":\"\",\"before\":{\"large\":\"hidden\"}}]}");
	require(text && strstr(text, "1 applied") &&
		strstr(text, "| Path | Status | Action | Reason |") &&
		strstr(text, "| a.c | changed | applied |") &&
		!strstr(text, "large"), "project_view result summarizes changes");
	free(text);
	args = fy_mapping(fyai_test_arena_of(&test_ctx)->gb, "action", "changes");
	text = def->format_result(&test_ctx, fyai_test_arena_of(&test_ctx)->gb, args,
		"{\"changes\":[{\"path\":\"b.c\",\"status\":\"added\","
		"\"before\":{\"large\":\"hidden\"}}]}");
	require(text && strstr(text, "| Path | Status |") &&
		strstr(text, "| b.c | added |") && !strstr(text, "large"),
		"project_view changes shows only useful columns");
	free(text);
}

int tools_result_format(void)
{
	return tools_run(test_result_format);
}
