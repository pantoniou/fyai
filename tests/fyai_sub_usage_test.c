/*
 * fyai_sub_usage_test.c - subscription usage meter normalization tests
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

/* Diagnostics raised from this file are the test harness's own. */
#define FYAI_MODULE FYAIEM_UNKNOWN

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fyai.h"
#include "fyai_sub.h"
#include "fyai_test.h"

#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(subscription, go_usage_parse, subscription_go_usage_parse)
FYAI_TEST_ENTRY(subscription, claude_usage, subscription_claude_usage)

static struct fy_generic_builder *usage_builder(void)
{
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };

	return fy_generic_builder_create(&cfg);
}

static fy_generic usage_meter(fy_generic meters, const char *window)
{
	fy_generic meter;

	fy_foreach(meter, meters)
		if (fy_equal(fy_get(meter, "window"), window))
			return meter;
	return fy_invalid;
}

int subscription_go_usage_parse(void)
{
	static const char body[] =
		"{\"usage\":{"
		"\"rolling\":{\"status\":\"ok\",\"percent\":30,"
		"\"resetsAt\":\"2026-11-21T15:00:00.000Z\"},"
		"\"weekly\":{\"status\":\"rate-limited\",\"percent\":100,"
		"\"resetsAt\":\"2026-11-23T00:00:00.000Z\"},"
		"\"monthly\":{\"status\":\"ok\",\"percent\":50,"
		"\"resetsAt\":\"2026-12-01T00:00:00.000Z\"},"
		"\"daily\":{\"percent\":12.5}"
		"}}";
	struct fy_generic_builder *gb;
	fy_generic meters = fy_invalid, meter, status;
	long long duration;

	gb = usage_builder();
	FYAI_TCHECK(gb);
	FYAI_TCHECK(fyai_usage_go_parse(gb, "opencode-go", body,
					strlen(body), 1797940000LL, &meters));
	FYAI_TCHECK(fy_is_sequence(meters) && fy_len(meters) == 4);

	/* The 5-hour window keeps its raw key and its known duration. */
	meter = usage_meter(meters, "rolling");
	FYAI_TCHECK(fy_is_valid(meter));
	FYAI_TCHECK(fy_equal(fy_get(meter, "provider"), "opencode-go"));
	FYAI_TCHECK(fy_get(meter, "percent", -1LL) == 30);
	FYAI_TCHECK(fy_equal(fy_get(meter, "status"), "ok"));
	FYAI_TCHECK(fy_equal(fy_get(meter, "resets_at"),
			     "2026-11-21T15:00:00.000Z"));
	FYAI_TCHECK(fy_equal(fy_get(meter, "observed_at"), 1797940000LL));
	duration = fy_get(meter, "duration_s", 0LL);
	FYAI_TCHECK(duration == 18000);

	meter = usage_meter(meters, "weekly");
	FYAI_TCHECK(fy_is_valid(meter));
	FYAI_TCHECK(fy_equal(fy_get(meter, "status"), "rate-limited"));
	FYAI_TCHECK(fy_get(meter, "percent", -1LL) == 100);
	FYAI_TCHECK(fy_get(meter, "duration_s", 0LL) == 604800);

	/* A monthly reset follows the billing cycle, not a fixed duration. */
	meter = usage_meter(meters, "monthly");
	FYAI_TCHECK(fy_is_valid(meter));
	FYAI_TCHECK(fy_is_invalid(fy_get(meter, "duration_s", fy_invalid)));
	FYAI_TCHECK(fy_is_valid(fy_get(meter, "resets_at", fy_invalid)));

	/* An unknown window survives with the fields it supplied. */
	meter = usage_meter(meters, "daily");
	FYAI_TCHECK(fy_is_valid(meter));
	status = fy_get(meter, "status", fy_invalid);
	FYAI_TCHECK(fy_is_invalid(status));
	FYAI_TCHECK(fy_get(meter, "percent", -1.0) == 12.5);
	FYAI_TCHECK(fy_is_invalid(fy_get(meter, "duration_s", fy_invalid)));

	/* Missing data is accepted, but a non-meter entry is not. */
	FYAI_TCHECK(fyai_usage_go_parse(gb, "opencode-go", "{\"usage\":{}}",
					12, 1, &meters));
	FYAI_TCHECK(fy_is_sequence(meters) && fy_len(meters) == 0);
	FYAI_TCHECK(!fyai_usage_go_parse(gb, "opencode-go", "{}", 2, 1,
					 &meters));
	FYAI_TCHECK(!fyai_usage_go_parse(gb, "opencode-go",
					 "{\"usage\":{\"rolling\":\"bad\"}}",
					 28, 1, &meters));
	FYAI_TCHECK(!fyai_usage_go_parse(gb, "opencode-go", "not json", 8, 1,
					 &meters));
	FYAI_TCHECK(!fyai_usage_go_parse(gb, "opencode-go", "", 0, 1,
					 &meters));

	fy_generic_builder_destroy(gb);
	return 0;
}

int subscription_claude_usage(void)
{
	static const char body[] =
		"{\"subscription_type\":\"team\",\"rate_limits_available\":true,"
		"\"rate_limits\":{"
		"\"five_hour\":{\"utilization\":30,"
		"\"resets_at\":\"2026-12-24T16:00:00+00:00\"},"
		"\"seven_day\":{\"utilization\":63,"
		"\"resets_at\":\"2026-12-25T04:00:00.5+00:00\"},"
		"\"seven_day_opus\":null}}";
	static const char other[] =
		"{\"subscription_type\":\"x\",\"rate_limits_available\":true,"
		"\"rate_limits\":{\"five_day\":{\"utilization\":10},"
		"\"seven_day_opus\":{\"utilization\":20},"
		"\"cinder_cove\":{\"utilization\":40},"
		"\"spend\":{\"percent\":0}}}";
	/* 2026-12-24T15:00:00Z */
	const long long now = 1798124400LL;
	struct fy_generic_builder *gb;
	fy_generic rows = fy_invalid, row;
	char text[160];

	gb = usage_builder();
	FYAI_TCHECK(gb);
	FYAI_TCHECK(fyai_usage_claude_parse(gb, body, strlen(body), now,
					    &rows));
	FYAI_TCHECK(fy_len(rows) == 2);
	row = usage_meter(rows, "5h");
	FYAI_TCHECK(fy_equal(fy_get(row, "plan"), "team"));
	FYAI_TCHECK(fy_get(row, "percent", -1LL) == 30);

	/* The reset time is named in the local zone. */
	setenv("TZ", "UTC-2", 1);
	tzset();
	FYAI_TCHECK(fyai_usage_reset_format("2026-12-24T16:00:00+00:00", now,
					    text, sizeof(text)));
	FYAI_TCHECK(!strncmp(text, "18:00 ", 6));
	FYAI_TCHECK(strstr(text, "(in 1h 00m)"));
	FYAI_TCHECK(fyai_usage_reset_format("2026-12-25T04:00:00Z", now,
					    text, sizeof(text)));
	FYAI_TCHECK(strstr(text, "25 Dec 06:00"));
	FYAI_TCHECK(!fyai_usage_reset_format("soon", now, text, sizeof(text)));

	fyai_usage_footer_format("team", rows, text, sizeof(text));
	FYAI_TCHECK(!strcmp(text, " \u00b7 team 5h 30% wk 63%"));

	/* A plan can have other windows; each keeps its length or name. */
	FYAI_TCHECK(fyai_usage_claude_parse(gb, other, strlen(other),
					    now, &rows));
	FYAI_TCHECK(fy_len(rows) == 3);
	row = usage_meter(rows, "5d");
	FYAI_TCHECK(fy_get(row, "duration_s", 0LL) == 5 * 86400);
	fyai_usage_footer_format("x", rows, text, sizeof(text));
	FYAI_TCHECK(strstr(text, " 5d 10%"));
	FYAI_TCHECK(strstr(text, " wk opus 20%"));
	FYAI_TCHECK(strstr(text, " cinder_cove 40%"));

	/* An account without limits has no row; other JSON is refused. */
	FYAI_TCHECK(fyai_usage_claude_parse(gb,
			"{\"rate_limits_available\":false}", 31, now, &rows));
	FYAI_TCHECK(fy_len(rows) == 0);
	FYAI_TCHECK(!fyai_usage_claude_parse(gb, "{}", 2, now, &rows));

	fy_generic_builder_destroy(gb);
	return 0;
}
