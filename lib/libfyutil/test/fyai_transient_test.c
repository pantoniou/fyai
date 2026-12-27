/*
 * fyai_transient_test.c - tests of the transient builder
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#include <stdio.h>

#include <libfyaml.h>
#include <libfyaml/libfyaml-generic.h>

#include "fyai_test.h"
#include "fyai_test_registry.h"
#include "fyai_transient.h"

FYAI_TEST_ENTRY(transient, stacks_on_slot, transient_stacks_on_slot)
FYAI_TEST_ENTRY(transient, tells_its_release, transient_tells_its_release)

static void note_release(void *data)
{
	(*(int *)data)++;
}

/* The transient builder stacks on the builder that its slot holds now. */
int transient_stacks_on_slot(void)
{
	struct fy_generic_builder_cfg gbcfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *first, *second;
	struct fyai_transient t;
	fy_generic stored;

	fyai_transient_init(&t);
	first = fy_generic_builder_create(&gbcfg);
	FYAI_TCHECK(first);
	t.parent_gb = &first;
	stored = fy_value(first, "kept in the parent");
	FYAI_TCHECK(fy_is_valid(stored));

	FYAI_TCHECK(!fyai_transient_setup(&t));
	FYAI_TCHECK(t.gb && t.allocator && !t.autorelease);
	/* A second setup keeps the builder, as an owner adopts it. */
	FYAI_TCHECK(!fyai_transient_setup(&t));
	FYAI_TCHECK(fyai_transient_get(&t) == t.gb);
	fyai_transient_cleanup(&t);
	FYAI_TCHECK(!t.gb && !t.allocator);

	/* The arena replaces its builder: the slot gives the new one. */
	second = fy_generic_builder_create(&gbcfg);
	FYAI_TCHECK(second);
	fy_generic_builder_destroy(first);
	first = second;
	FYAI_TCHECK(!fyai_transient_setup(&t));
	FYAI_TCHECK(t.gb);
	fyai_transient_cleanup(&t);
	fy_generic_builder_destroy(first);
	printf("ok - the transient builder reads its parent from the slot\n");
	return 0;
}

/* The owner is told when a builder goes, and not when there is none. */
int transient_tells_its_release(void)
{
	struct fyai_transient t;
	int released = 0;

	fyai_transient_init(&t);
	t.on_release = note_release;
	t.on_release_data = &released;

	fyai_transient_cleanup(&t);
	FYAI_TCHECK(released == 0);

	/* A builder that an idle operation made is released by the idle loop. */
	FYAI_TCHECK(fyai_transient_get(&t));
	FYAI_TCHECK(t.autorelease);
	fyai_transient_cleanup(&t);
	FYAI_TCHECK(released == 1);
	FYAI_TCHECK(!t.autorelease);
	printf("ok - the owner is told when the transient builder goes\n");
	return 0;
}
