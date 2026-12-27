/*
 * fyai_cmd_fixture.h - the definitions document and helpers of the tests
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#ifndef FYAI_CMD_FIXTURE_H
#define FYAI_CMD_FIXTURE_H

#include <stdlib.h>
#include <string.h>

#include <libfyaml.h>

#include "libfydiag.h"
#include "fyai_cmdline.h"
#include "fyai_test.h"

static const char fixture_defs[] =
"global:\n"
"  arguments:\n"
"    type: object\n"
"    properties:\n"
"      model: {type: string, x-fy-short: m, x-fy-complete: model,\n"
"              description: the model}\n"
"      verbose: {type: boolean, x-fy-short: v, description: talk more}\n"
"      color: {type: string, enum: [auto, never]}\n"
"topics:\n"
"- {topic: zones, title: About zones}\n"
"- {topic: auth-keys, title: About keys}\n"
"commands:\n"
"- command: box\n"
"  title: Boxes\n"
"  default: list\n"
"  fallback: open\n"
"  commands:\n"
"  - command: open\n"
"    title: Open a box\n"
"    status: true\n"
"    while_busy: run\n"
"    arguments:\n"
"      type: object\n"
"      required: [name]\n"
"      properties:\n"
"        name: {type: string, x-fy-positional: 0, x-fy-complete: box,\n"
"               x-fy-meta: NAME}\n"
"        times: {type: integer, x-fy-short: t, default: 1, minimum: 1,\n"
"                maximum: 9, x-fy-meta: N, description: how often}\n"
"        ratio: {type: number, x-fy-short: r, minimum: 0, maximum: 1}\n"
"        force: {type: boolean, x-fy-short: f, description: do it}\n"
"        color: {type: boolean, x-fy-negate: true}\n"
"        tag: {type: array, x-fy-short: g, x-fy-repeat: true,\n"
"              items: {type: string, pattern: '^[a-z]+$'}}\n"
"        label: {type: string, minLength: 2}\n"
"        mode: {type: string, enum: [fast, slow]}\n"
"        broken: {type: string, pattern: '('}\n"
"        out_dir: {type: string}\n"
"        odd: {type: string, x-fy-long: Odd-Name}\n"
"        secret: {type: boolean, x-fy-hidden: true}\n"
"        remote: {type: string, x-fy-surfaces: [cli]}\n"
"  - command: list\n"
"    aliases: [ls]\n"
"    title: List boxes\n"
"    while_busy: bare\n"
"    arguments:\n"
"      type: object\n"
"      properties:\n"
"        filter: {type: string, x-fy-positional: 0, x-fy-complete: filter}\n"
"        all: {type: boolean, x-fy-short: a}\n"
"  - command: purge\n"
"    title: Purge\n"
"    hidden: true\n"
"  - command: web\n"
"    title: Web view\n"
"    surfaces: [cli]\n"
"- command: auth\n"
"  title: Accounts\n"
"  arguments:\n"
"    type: object\n"
"    properties:\n"
"      provider: {type: string, x-fy-positional: 0, x-fy-meta: PROVIDER,\n"
"                 enum: [openai, acme]}\n"
"      slot: {type: integer, x-fy-positional: 1}\n"
"      region: {type: string, default: eu}\n"
"  commands:\n"
"  - command: login\n"
"    title: Log in\n"
"    arguments:\n"
"      type: object\n"
"      properties:\n"
"        account: {type: string, x-fy-positional: 0,\n"
"                  x-fy-complete: account}\n"
"  - command: logout\n"
"    title: Log out\n"
"    while_busy: wait\n"
"- command: bench\n"
"  title: Benchmarks\n"
"- command: note\n"
"  title: Note\n"
"  arguments:\n"
"    type: object\n"
"    required: [text]\n"
"    properties:\n"
"      text: {type: string, x-fy-positional: 0, x-fy-rest: true,\n"
"             x-fy-meta: TEXT}\n"
"      loud: {type: boolean, x-fy-short: l}\n"
"- command: exec\n"
"  title: Execute\n"
"  arguments:\n"
"    type: object\n"
"    properties:\n"
"      argv: {type: array, x-fy-positional: 0, x-fy-rest: true,\n"
"             items: {type: string}}\n"
"      verbose: {type: boolean, x-fy-short: v}\n"
"- command: wrap\n"
"  title: Wrap\n"
"  arguments:\n"
"    type: object\n"
"    properties:\n"
"      dir: {type: string, x-fy-positional: 0}\n"
"      argv: {type: array, x-fy-positional: 1, x-fy-rest: true,\n"
"             items: {type: integer}}\n"
"- command: sum\n"
"  title: Sum\n"
"  arguments:\n"
"    type: object\n"
"    required: [nums, who, remote]\n"
"    properties:\n"
"      nums: {type: array, x-fy-positional: 0, minItems: 2,\n"
"             items: {type: integer, minimum: 0, maximum: 100}}\n"
"      who: {type: string}\n"
"      remote: {type: string, x-fy-surfaces: [cli]}\n"
"      flags: {type: array, items: {type: boolean}}\n"
"- command: pick\n"
"  title: Pick\n"
"  arguments:\n"
"    type: object\n"
"    properties:\n"
"      items: {type: array, x-fy-positional: 0, x-fy-complete: item,\n"
"              items: {type: string, enum: [apple, banana]}}\n"
"      deep: {type: boolean, x-fy-short: d}\n"
"- command: pair\n"
"  title: Pair\n"
"  arguments:\n"
"    type: object\n"
"    properties:\n"
"      left: {type: string, x-fy-positional: 0, x-fy-complete: left}\n"
"      right: {type: string, x-fy-positional: 1, x-fy-complete: right}\n"
"      how: {type: string, x-fy-short: H, x-fy-complete: how}\n"
"- command: cfg\n"
"  title: Settings\n"
"  default: {cli: show, session: edit}\n"
"  commands:\n"
"  - {command: show, title: Show}\n"
"  - {command: edit, title: Edit}\n"
"- command: quit\n"
"  title: Leave\n"
"  aliases: [bye]\n"
"  surfaces: [session]\n"
"  ends_session: true\n"
"- command: serve\n"
"  title: Serve\n"
"  surfaces: [cli]\n"
"- command: debug\n"
"  title: Debug\n"
"  hidden: true\n";

struct fixture {
	struct fy_generic_builder *gb;
	struct fyai_diag *diag;
	fy_generic reg;
};

static inline void fixture_open_text(struct fixture *f, const char *text)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER,
	};
	fy_generic_sized_string in = {
		.data = text,
		.size = strlen(text),
	};

	f->gb = fy_generic_builder_create(&cfg);
	FYAI_TCHECK(f->gb);
	f->diag = fyai_diag_create();
	FYAI_TCHECK(f->diag);
	f->reg = fy_parse(f->gb, in, FYOPPF_DISABLE_DIRECTORY |
			  FYOPPF_MODE_YAML_1_2 | FYOPPF_INPUT_TYPE_STRING,
			  NULL);
	FYAI_TCHECK(fy_is_mapping(f->reg));
}

static inline void fixture_open(struct fixture *f)
{
	fixture_open_text(f, fixture_defs);
}

static inline void fixture_close(struct fixture *f)
{
	fyai_diag_reset(f->diag);
	fyai_diag_destroy(f->diag);
	fy_generic_builder_destroy(f->gb);
}

/* The string member @key of @map equals @want. */
static inline bool member_is(fy_generic map, const char *key, const char *want)
{
	fy_generic v = fy_get(map, key, fy_invalid);

	return fy_is_string(v) && !strcmp(fy_castp(&v, ""), want);
}

#endif
