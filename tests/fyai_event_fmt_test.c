/*
 * fyai_event_fmt_test.c - tests for the events as the user reads them
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_UNKNOWN

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai.h"
#include "fyai_event_fmt.h"
#include "fyai_test.h"

#include "fyai_test_registry.h"

FYAI_TEST_ENTRY(event_fmt, headers, event_fmt_headers)
FYAI_TEST_ENTRY(event_fmt, bodies, event_fmt_bodies)
FYAI_TEST_ENTRY(event_fmt, not_events, event_fmt_not_events)
FYAI_TEST_ENTRY(event_fmt, yaml, event_fmt_yaml)
FYAI_TEST_ENTRY(event_fmt, render, event_fmt_render)
FYAI_TEST_ENTRY(event_fmt, age, event_fmt_age)

/* The event as the user reads it equals @want. */
static int event_reads(const char *text, const char *want)
{
	char *s = fyai_event_pretty(text, 80);
	int same = s && !strcmp(s, want);

	if (!same)
		fprintf(stderr, "event %s: got %s\n", text, s ? s : "(null)");
	free(s);
	return same;
}

int event_fmt_headers(void)
{
	FYAI_TCHECK(event_reads("[wait 'w1' fired: timer]",
				"**wait** `w1` fired: timer\n"));
	FYAI_TCHECK(event_reads("[wait 'w1' fired]",
				"**wait** `w1` fired\n"));
	FYAI_TCHECK(event_reads("[agent 'a-1' failed: no key]",
				"**agent** `a-1` failed: no key\n"));
	FYAI_TCHECK(event_reads("[shell 'sh' is waiting for input: Password:]",
				"**shell** `sh` is waiting for input: Password:\n"));
	printf("ok - an event is drawn as its kind, its name and what happened\n");
	return 0;
}

int event_fmt_bodies(void)
{
	/* The result of an agent is Markdown for the user. */
	FYAI_TCHECK(event_reads("[agent 'a' finished]\nDone *it*",
				"**agent** `a` finished\n\nDone *it*\n"));
	/* The lines of a monitor keep their breaks. */
	FYAI_TCHECK(event_reads("[monitor 'm'] one\ntwo",
				"**monitor** `m`\n\n```\none\ntwo\n```\n"));
	FYAI_TCHECK(event_reads("[monitor 'm' ended]",
				"**monitor** `m` ended\n"));
	/* The answers of a question are listed as the tool lists them. */
	FYAI_TCHECK(event_reads("[question 'bg' answered]\n"
		"{\"status\":\"answered\",\"answers\":[{\"id\":\"q1\","
		"\"header\":\"Scope\",\"question\":\"How wide?\","
		"\"selected\":[\"o2\"],\"labels\":[\"medium\"]}]}",
		"**question** `bg` answered\n\n"
		"- **Scope** How wide?  \n  → medium\n"));
	FYAI_TCHECK(event_reads("[question 'bg' declined]\n"
		"the user did not provide an answer",
		"**question** `bg` declined\n\n"
		"the user did not provide an answer\n"));
	FYAI_TCHECK(event_reads(
		"[event 'src/note'] n1\n"
		"<external-data source=\"src\" kind=\"note\" id=\"n1\">\n"
		"\"x\"\n</external-data>",
		"**event** `src/note` n1\n\nx\n"));
	printf("ok - the body of an event is drawn under its header\n");
	/* The data of a source as JSON, and how to answer it after. */
	FYAI_TCHECK(event_reads(
		"[event 'src/message'] C1/1.1\n"
		"<external-data source=\"src\" kind=\"message\" id=\"C1/1.1\">\n"
		"{\"text\": \"hi\"}\n</external-data>\n"
		"Answer with mcp__src__reply and event \"C1/1.1\".",
		"**event** `src/message` C1/1.1\n\n```\ntext: hi\n```\n"
		"\nAnswer with mcp__src__reply and event \"C1/1.1\".\n"));
	/* A frame with text glued to its end is not a frame. */
	FYAI_TCHECK(event_reads(
		"[event 'src/note'] n1\n"
		"<external-data source=\"src\" kind=\"note\" id=\"n1\">\n"
		"\"x\"\n</external-data>tail",
		"**event** `src/note` n1\n\n"
		"<external-data source=\"src\" kind=\"note\" id=\"n1\">\n"
		"\"x\"\n</external-data>tail\n"));
	return 0;
}

int event_fmt_not_events(void)
{
	FYAI_TCHECK(fyai_event_pretty("hello", 80) == NULL);
	FYAI_TCHECK(fyai_event_pretty("", 80) == NULL);
	FYAI_TCHECK(fyai_event_pretty(NULL, 80) == NULL);
	FYAI_TCHECK(fyai_event_pretty("[not an event]", 80) == NULL);
	FYAI_TCHECK(fyai_event_pretty("[Upper 'x' ok]", 80) == NULL);
	FYAI_TCHECK(fyai_event_pretty("[wait 'unclosed", 80) == NULL);
	FYAI_TCHECK(fyai_event_pretty("[wait 'x' no bracket", 80) == NULL);
	printf("ok - a line that is not an event is shown as it is\n");
	return 0;
}

/* The event as the user reads it at @width columns equals @want. */
static int event_reads_at(const char *text, int width, const char *want)
{
	char *s = fyai_event_pretty(text, width);
	int same = s && !strcmp(s, want);

	if (!same)
		fprintf(stderr, "event %s: got\n%s\n", text, s ? s : "(null)");
	free(s);
	return same;
}

/* An event of a source whose frame has @attrs and holds @json. */
static const char *framed(const char *attrs, const char *json)
{
	static char buf[4096];

	snprintf(buf, sizeof(buf), "[event 'src/message'] C1/1.1 from U1 (owner)\n"
		 "<external-data source=\"src\" kind=\"message\" id=\"C1/1.1\"%s>\n"
		 "%s\n</external-data>", attrs, json);
	return buf;
}
#define FRAME(attrs, json) framed(attrs, json)

int event_fmt_yaml(void)
{
	/* A mapping is a mapping of YAML, key by key. */
	FYAI_TCHECK(event_reads(FRAME("", "{\"user\":\"U1\",\"n\":2,\"l\":[1,2]}"),
		"**event** `src/message` C1/1.1 from U1 (owner)\n\n"
		"```\nuser: U1\nn: 2\nl:\n- 1\n- 2\n```\n"));
	/* A long string is folded to the card, and keeps its value. */
	FYAI_TCHECK(event_reads_at(FRAME("", "{\"t\":\"aaa bbb ccc ddd eee fff "
		"ggg hhh iii jjj kkk lll mmm nnn ooo ppp qqq rrr sss ttt uuu vvv "
		"www xxx yyy zzz\"}"), 80,
		"**event** `src/message` C1/1.1 from U1 (owner)\n\n"
		"```\nt: aaa bbb ccc ddd eee fff ggg hhh iii jjj kkk lll mmm "
		"nnn ooo ppp qqq rrr sss ttt\n  uuu vvv www xxx yyy zzz\n```\n"));
	/* Multi-line strings emit as YAML block scalars. */
	FYAI_TCHECK(event_reads(FRAME("", "{\"t\":\"one\\ntwo\"}"),
		"**event** `src/message` C1/1.1 from U1 (owner)\n\n"
		"```\nt: |-\n  one\n  two\n```\n"));
	/* Invalid JSON falls back to raw json-fenced text. */
	FYAI_TCHECK(event_reads(FRAME("", "{not json"),
		"**event** `src/message` C1/1.1 from U1 (owner)\n\n"
		"```json\n{not json\n```\n"));
	/* Payload backticks must not terminate the surrounding fence. */
	FYAI_TCHECK(event_reads(FRAME("", "{\"t\":\"```x\"}"),
		"**event** `src/message` C1/1.1 from U1 (owner)\n\n"
		"````\nt: '```x'\n````\n"));
	printf("ok - the data of an event is drawn as YAML\n");
	return 0;
}

int event_fmt_render(void)
{
	const char *tmpl = " render='{\"title\":\"{user} in {channel}\","
			   "\"text\":\"text\",\"hide\":[\"ts\"]}'";
	const char *data = "{\"user\":\"U1\",\"channel\":\"C1\",\"ts\":\"1.1\","
			   "\"text\":\"hello there, a line that wraps at the card\\n"
			   "second line\",\"x\":1}";

	/* Render title, wrapped text block, and remaining fields as YAML. */
	FYAI_TCHECK(event_reads_at(FRAME("", data), 80,
		"**event** `src/message` C1/1.1 from U1 (owner)\n\n"
		"```\nuser: U1\nchannel: C1\nts: 1.1\n"
		"text: |-\n  hello there, a line that wraps at the card\n"
		"  second line\nx: 1\n```\n"));
	FYAI_TCHECK(event_reads_at(FRAME(tmpl, data), 44,
		"**event** `src/message` C1/1.1 from U1 (owner)\n\n"
		"**U1 in C1**\n\n"
		"```\nhello there, a line that wraps\nat the card\nsecond line\n```\n\n"
		"```\nuser: U1\nchannel: C1\nx: 1\n```\n"));
	/* Respect wrap=false without splitting long lines. */
	FYAI_TCHECK(event_reads_at(FRAME(" render='{\"text\":\"text\","
		"\"wrap\":false}'", "{\"text\":\"aaa bbb ccc ddd\"}"), 20,
		"**event** `src/message` C1/1.1 from U1 (owner)\n\n"
		"```\naaa bbb ccc ddd\n```\n"));
	/* Flatten newlines and escape Markdown metacharacters in titles. */
	FYAI_TCHECK(event_reads(FRAME(" render='{\"title\":\"*{a}*\"}'",
		"{\"a\":\"x\\ny\"}"),
		"**event** `src/message` C1/1.1 from U1 (owner)\n\n"
		"**\\*x y\\***\n\n```\na: |-\n  x\n  y\n```\n"));
	/* Ignore malformed render templates and fall back to plain YAML. */
	FYAI_TCHECK(event_reads(FRAME(" render='[1]'", "{\"a\":1}"),
		"**event** `src/message` C1/1.1 from U1 (owner)\n\n"
		"```\na: 1\n```\n"));
	FYAI_TCHECK(event_reads(FRAME(" render='{\"text\":\"a b\"}'",
		"{\"a\":1}"),
		"**event** `src/message` C1/1.1 from U1 (owner)\n\n"
		"```\na: 1\n```\n"));
	/* Skip text-block rendering when the target field is not a string. */
	FYAI_TCHECK(event_reads(FRAME(" render='{\"text\":\"a\"}'", "{\"a\":1}"),
		"**event** `src/message` C1/1.1 from U1 (owner)\n\n"
		"```\na: 1\n```\n"));
	printf("ok - a render template of a kind draws its events\n");
	return 0;
}

/* Assert that fyai_event_age_words(@age) equals @want. */
static int age_reads(long long age, const char *want)
{
	char buf[32];

	if (strcmp(fyai_event_age_words(age, buf, sizeof(buf)), want)) {
		fprintf(stderr, "age %lld: got '%s', want '%s'\n", age, buf, want);
		return 0;
	}
	return 1;
}

/* Assert that fyai_event_aged_text(@text, @age) equals @want. */
static int aged_reads(const char *text, long long age, const char *want)
{
	char *s = fyai_event_aged_text(text, age);
	int same = s && !strcmp(s, want);

	if (!same)
		fprintf(stderr, "aged %s: got %s\n", text, s ? s : "(null)");
	free(s);
	return same;
}

int event_fmt_age(void)
{
	/* Truncate partial units; cap scaling at days. */
	FYAI_TCHECK(age_reads(0, "0 s"));
	FYAI_TCHECK(age_reads(59, "59 s"));
	FYAI_TCHECK(age_reads(60, "1 min"));
	FYAI_TCHECK(age_reads(3599, "59 min"));
	FYAI_TCHECK(age_reads(3600, "1 h"));
	FYAI_TCHECK(age_reads(3 * 3600 + 1800, "3 h"));
	FYAI_TCHECK(age_reads(86400, "1 day"));
	FYAI_TCHECK(age_reads(5 * 86400, "5 days"));
	FYAI_TCHECK(age_reads(-5, "0 s"));
	/* Append age annotation to bracketed event headers. */
	FYAI_TCHECK(aged_reads("[message 'a']\nhi", 10800,
			       "[message 'a'] (received 3 h ago)\nhi"));
	FYAI_TCHECK(aged_reads("[event 'src/k'] e1 from u (anyone)\n"
			       "<external-data source=\"src\" kind=\"k\" id=\"e1\">\n"
			       "{}\n</external-data>", 90,
			       "[event 'src/k'] e1 from u (anyone) (received 1 min ago)\n"
			       "<external-data source=\"src\" kind=\"k\" id=\"e1\">\n"
			       "{}\n</external-data>"));
	FYAI_TCHECK(aged_reads("[wait 'w']", 100, "[wait 'w'] (received 1 min ago)"));
	/* Prepend standalone bracketed line for non-header text. */
	FYAI_TCHECK(aged_reads("plain", 7200, "[received 2 h ago]\nplain"));
	printf("ok - the age of an event is told in words, outside its data\n");
	/* Preserve age annotation in rendered card headers. */
	FYAI_TCHECK(event_reads("[message 'a'] (received 3 h ago)\nhi",
				"**message** `a` (received 3 h ago)\n\nhi\n"));
	FYAI_TCHECK(event_reads("[event 'src/note'] n1 (received 2 days ago)\n"
		"<external-data source=\"src\" kind=\"note\" id=\"n1\">\n"
		"\"x\"\n</external-data>",
		"**event** `src/note` n1 (received 2 days ago)\n\nx\n"));
	/* Ignore "(received ...)" lines inside the event body. */
	FYAI_TCHECK(event_reads("[agent 'a' finished]\n(received it)\nok",
				"**agent** `a` finished\n\n(received it)\nok\n"));
	printf("ok - the card shows when the event was received\n");
	return 0;
}
