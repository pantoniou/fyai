/* SPDX-License-Identifier: MIT */
/*
 * The events of the run for the user. The text is the model's; this file only
 * decides how it is drawn in the transcript.
 */

#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fyai_ask.h"
#include "fyai_event_fmt.h"
#include "utils.h"

/* Default card width and render template field limits. */
#define EVENT_WIDTH		80
#define EVENT_TITLE_MAX		160
#define EVENT_HIDE_MAX		16
#define EVENT_FIELD_MAX		64

/* The characters of a kind: lower case letters, digits and "-_". */
static bool event_kind_char(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
	       c == '-' || c == '_';
}

static bool event_kind_is(const char *kind, size_t klen, const char *want)
{
	return klen == strlen(want) && !strncmp(kind, want, klen);
}

/* The answers of a question event: the text of the tool result in its body. */
static char *event_answers(const char *body)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fy_generic_builder *gb = fy_generic_builder_create(&cfg);
	char *s;

	if (!gb)
		return NULL;
	s = fyai_ask_format(NULL, gb, fy_invalid, body);
	fy_generic_builder_destroy(gb);
	return s;
}

/*
 * The data of a source event, inside its external-data frame: the JSON
 * between the first line and the closing tag, or NULL when @body has no
 * frame. The length goes to @lenp, and what follows the frame, how to
 * answer, to @restp.
 */
static const char *event_external_data(const char *body, size_t *lenp,
				       const char **restp)
{
	static const char close[] = "\n</external-data>";
	const char *start, *end, *rest;

	if (strncmp(body, "<external-data ", 15))
		return NULL;
	start = strchr(body, '\n');
	if (!start)
		return NULL;
	start++;
	end = strstr(start, close);
	if (!end)
		return NULL;
	rest = end + sizeof(close) - 1;
	if (*rest && *rest != '\n')
		return NULL;
	*lenp = (size_t)(end - start);
	*restp = rest + (*rest == '\n');
	return start;
}


/* Columns reserved by the card rail and fence margins. */
#define EVENT_CARD_MARGIN	12

/*
 * Select YAML wrap width for a @width-column card (80 or 132 columns).
 */
static unsigned int event_yaml_width(int width)
{
	return width - EVENT_CARD_MARGIN >= 132 ? FYOPEF_WIDTH_132 :
	       FYOPEF_WIDTH_80;
}

char *fyai_yaml_view(struct fy_generic_builder *gb, fy_generic data, int width)
{
	fy_generic emitted = fy_emit(gb, data, FYOPEF_DISABLE_DIRECTORY |
				     FYOPEF_MODE_YAML_1_2 | FYOPEF_STYLE_PRETTY |
				     event_yaml_width(width), NULL);
	char *s;
	size_t len;

	if (fy_is_invalid(emitted))
		return NULL;
	/* Copy while @emitted is in scope; short strings live inline. */
	s = strdup(fy_castp(&emitted, ""));
	if (!s)
		return NULL;
	/* Strip leading YAML document marker emitted for top-level scalars. */
	if (!strncmp(s, "--- ", 4))
		memmove(s, s + 4, strlen(s + 4) + 1);
	len = strlen(s);
	while (len && s[len - 1] == '\n')
		s[--len] = '\0';
	return s;
}

/* Allocate a temporary generic builder for card rendering; caller destroys. */
static struct fy_generic_builder *event_builder(void)
{
	struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};

	return fy_generic_builder_create(&cfg);
}

char *fyai_event_yaml(const char *text, size_t len, int width)
{
	struct fy_generic_builder *gb = event_builder();
	fy_generic v;
	char *out = NULL;

	if (!gb)
		return NULL;
	v = fyut_parse_json_string_size(gb, text, len);
	if (fy_is_valid(v) && !fy_is_null(v))
		out = fyai_yaml_view(gb, v, width);
	fy_generic_builder_destroy(gb);
	return out;
}

/*
 * Emit @s inside a Markdown code fence using more backticks than any run in
 * @s, preventing untrusted content from closing the fence.
 */
static void event_fence(FILE *mf, const char *lang, const char *s)
{
	size_t run = 0, most = 2, ticks;
	const char *p;

	for (p = s; *p; p++) {
		run = *p == '`' ? run + 1 : 0;
		if (run > most)
			most = run;
	}
	ticks = most + 1;
	fprintf(mf, "%.*s%s\n%s\n%.*s\n", (int)ticks, "````````````````````````",
		lang, s, (int)ticks, "````````````````````````");
}

/* Count UTF-8 code points in the first @n bytes of @s. */
static size_t event_chars(const char *s, size_t n)
{
	size_t i, chars = 0;

	for (i = 0; i < n; i++)
		if (((unsigned char)s[i] & 0xc0) != 0x80)
			chars++;
	return chars;
}

/* Return the byte length of the first @max UTF-8 code points in @s[0..@n). */
static size_t event_cut(const char *s, size_t n, size_t max)
{
	size_t i, chars = 0;

	for (i = 0; i < n; i++) {
		if (((unsigned char)s[i] & 0xc0) != 0x80 && chars++ == max)
			break;
	}
	return i;
}

/* Word-wrap @s[0..@n) to @w code points, hard-breaking overlong words. */
static void event_wrap_line(FILE *out, const char *s, size_t n, size_t w)
{
	size_t col = 0, i = 0, word, gap, len, cut;

	while (i < n) {
		gap = 0;
		while (i + gap < n && s[i + gap] == ' ')
			gap++;
		word = 0;
		while (i + gap + word < n && s[i + gap + word] != ' ')
			word++;
		if (!word) {
			/* Preserve trailing spaces at end of line. */
			fprintf(out, "%.*s", (int)gap, s + i);
			break;
		}
		len = event_chars(s + i + gap, word);
		if (col && col + gap + len > w) {
			/* Drop inter-word spaces at wrap boundary. */
			fputc('\n', out);
			i += gap;
			col = gap = 0;
		}
		/* Hard-break words longer than @w characters. */
		while (len > w) {
			cut = event_cut(s + i + gap, word, w - col);
			fprintf(out, "%.*s\n", (int)(gap + cut), s + i);
			i += gap + cut;
			word -= cut;
			len = event_chars(s + i, word);
			col = gap = 0;
		}
		fprintf(out, "%.*s", (int)(gap + word), s + i);
		col += gap + len;
		i += gap + word;
	}
}

/*
 * Emit source text @s in a code fence, preserving existing line breaks and
 * optionally word-wrapping lines to fit @width when @wrap is true.
 */
static void event_fence_wrapped(FILE *mf, const char *s, int width, bool wrap)
{
	char *buf = NULL;
	size_t size = 0, w = width > EVENT_CARD_MARGIN + 20 ?
			     (size_t)width - EVENT_CARD_MARGIN : 20;
	FILE *out = open_memstream(&buf, &size);
	const char *nl;

	if (!out)
		return;
	for (; *s; s = nl ? nl + 1 : s + strlen(s)) {
		nl = strchr(s, '\n');
		if (wrap)
			event_wrap_line(out, s, nl ? (size_t)(nl - s) : strlen(s), w);
		else
			fprintf(out, "%.*s", nl ? (int)(nl - s) : (int)strlen(s), s);
		if (nl)
			fputc('\n', out);
	}
	fclose(out);
	if (buf) {
		/* Strip trailing newlines to avoid blank fenced rows. */
		while (size && buf[size - 1] == '\n')
			buf[--size] = '\0';
		event_fence(mf, "", buf);
	}
	free(buf);
}

/* Display-only render template parsed from a kind's frame attribute. */
struct event_render {
	const char *title;	/* title template with "{field}" fields */
	const char *text;	/* field name rendered as a fenced text block */
	bool wrap;
	fy_generic hide;	/* sequence of field names omitted from YAML */
};

/* Validate a template field name: [A-Za-z0-9_.-]+, <= EVENT_FIELD_MAX. */
static bool event_field_name(const char *name)
{
	size_t n = strlen(name), i;

	if (!n || n > EVENT_FIELD_MAX)
		return false;
	for (i = 0; i < n; i++)
		if (!isalnum((unsigned char)name[i]) && name[i] != '_' &&
		    name[i] != '-' && name[i] != '.')
			return false;
	return true;
}

/*
 * Parse the optional render='JSON' attribute on the opening frame line of
 * @body into @r (backed by @gb). Returns false if absent or invalid, causing
 * the caller to fall back to default YAML rendering.
 */
static bool event_render_get(struct fy_generic_builder *gb, const char *body,
			     struct event_render *r)
{
	static const char key[] = " render='";
	const char *line_end = strchr(body, '\n'), *start, *end;
	fy_generic v, title, text, wrap, hide, name;
	size_t n = 0;

	memset(r, 0, sizeof(*r));
	r->hide = fy_seq_empty;
	start = strstr(body, key);
	if (!line_end || !start || start > line_end)
		return false;
	start += sizeof(key) - 1;
	end = memchr(start, '\'', (size_t)(line_end - start));
	if (!end)
		return false;
	v = fyut_parse_json_string_size(gb, start, (size_t)(end - start));
	if (!fy_is_mapping(v))
		return false;
	title = fy_get(v, "title", fy_invalid);
	text = fy_get(v, "text", fy_invalid);
	wrap = fy_get(v, "wrap", fy_invalid);
	hide = fy_get(v, "hide", fy_invalid);
	if (fy_is_string(title)) {
		r->title = fy_gb_intern_string(gb, fy_castp(&title, ""));
		if (!r->title || strlen(r->title) > EVENT_TITLE_MAX)
			r->title = NULL;
	}
	if (fy_is_string(text)) {
		r->text = fy_gb_intern_string(gb, fy_castp(&text, ""));
		if (!r->text || !event_field_name(r->text))
			r->text = NULL;
	}
	r->wrap = fy_is_bool(wrap) ? fy_cast(wrap, false) : true;
	if (fy_is_sequence(hide)) {
		fy_foreach(name, hide) {
			if (n++ == EVENT_HIDE_MAX)
				break;
			if (!fy_is_string(name) ||
			    !event_field_name(fy_castp(&name, "")))
				continue;
			r->hide = fy_append(gb, r->hide, name);
		}
	}
	return true;
}

/*
 * Expand "{field}" placeholders in @tmpl from mapping @data into a malloc'd
 * single-line title. Unknown fields expand to empty, control characters map
 * to spaces, and output is truncated cleanly at a UTF-8 boundary within
 * EVENT_TITLE_MAX bytes.
 */
static char *event_title(const char *tmpl, fy_generic data)
{
	char *out = NULL, *p;
	size_t len = 0;
	FILE *mf = open_memstream(&out, &len);
	const char *brace, *close;
	char name[EVENT_FIELD_MAX + 1], num[32];
	fy_generic v;

	if (!mf)
		return NULL;
	while (*tmpl) {
		brace = strchr(tmpl, '{');
		close = brace ? strchr(brace, '}') : NULL;
		if (!close || (size_t)(close - brace) > EVENT_FIELD_MAX + 1) {
			fputs(tmpl, mf);
			break;
		}
		fprintf(mf, "%.*s", (int)(brace - tmpl), tmpl);
		snprintf(name, sizeof(name), "%.*s", (int)(close - brace - 1),
			 brace + 1);
		tmpl = close + 1;
		if (!event_field_name(name))
			continue;
		v = fy_get(data, name, fy_invalid);
		if (fy_is_string(v))
			fputs(fy_castp(&v, ""), mf);
		else if (fy_is_int(v)) {
			snprintf(num, sizeof(num), "%lld", fy_cast(v, 0LL));
			fputs(num, mf);
		} else if (fy_is_bool(v))
			fputs(fy_cast(v, false) ? "true" : "false", mf);
	}
	fclose(mf);
	if (!out)
		return NULL;
	for (p = out; *p; p++)
		if ((unsigned char)*p < 0x20 || *p == 0x7f)
		*p = ' ';
	if (strlen(out) > EVENT_TITLE_MAX) {
		len = EVENT_TITLE_MAX;
		/* Back up to avoid splitting a multi-byte UTF-8 sequence. */
		while (len && ((unsigned char)out[len] & 0xc0) == 0x80)
			len--;
		out[len] = '\0';
	}
	return out;
}

/* Escape Markdown metacharacters in @s so untrusted text renders literally. */
static void event_plain(FILE *mf, const char *s)
{
	for (; *s; s++) {
		if (strchr("\\`*_[]()<>#~|!&", *s))
			fputc('\\', mf);
		fputc(*s, mf);
	}
}

/*
 * Render JSON payload @json[0..@jlen) to @mf using any render template in
 * @body (title, text block, remaining fields as YAML) or full YAML when
 * untemplated. Returns false if @json fails to parse so the caller can emit
 * raw JSON.
 */
static bool event_data_draw(FILE *mf, const char *body, const char *json,
			    size_t jlen, int width)
{
	struct fy_generic_builder *gb = event_builder();
	struct event_render r;
	fy_generic data, rest, key, text, name;
	bool templated, drawn = false, skip;
	char *title, *yaml;
	const char *field;

	if (!gb)
		return false;
	data = fyut_parse_json_string_size(gb, json, jlen);
	if (fy_is_invalid(data)) {
		fy_generic_builder_destroy(gb);
		return false;
	}
	templated = fy_is_mapping(data) && event_render_get(gb, body, &r);
	if (templated && r.title) {
		title = event_title(r.title, data);
		if (title && *title) {
			fputs("**", mf);
			event_plain(mf, title);
			fputs("**\n", mf);
			drawn = true;
		}
		free(title);
	}
	if (templated && r.text) {
		text = fy_get(data, r.text, fy_invalid);
		if (fy_is_string(text)) {
			if (drawn)
				fputc('\n', mf);
			event_fence_wrapped(mf, fy_castp(&text, ""), width, r.wrap);
			drawn = true;
		} else {
			r.text = NULL;
		}
	}
	rest = data;
	if (templated && fy_is_mapping(data)) {
		rest = fy_map_empty;
		fy_foreach_key_value(key, text, data) {
			field = fy_is_string(key) ? fy_castp(&key, "") : "";
			skip = r.text && !strcmp(field, r.text);
			fy_foreach(name, r.hide)
				if (fy_equal(name, key))
					skip = true;
			if (!skip)
				rest = fy_assoc(gb, rest, key, text);
		}
	}
	if (!fy_is_mapping(rest) || !fy_empty(rest) || !drawn) {
		yaml = fyai_yaml_view(gb, rest, width);
		if (yaml) {
			if (drawn)
				fputc('\n', mf);
			/*
			 * Render scalars inline and collections in an unlabeled
			 * code fence.
			 */
			if (fy_is_mapping(rest) || fy_is_sequence(rest)) {
				event_fence(mf, "", yaml);
			} else {
				if (fy_is_string(rest))
					event_plain(mf, fy_castp(&rest, ""));
				else
					event_plain(mf, yaml);
				fputc('\n', mf);
			}
		}
		free(yaml);
	}
	fy_generic_builder_destroy(gb);
	return true;
}

/*
 * Match a leading "(received <N> <unit> ago)" age annotation produced by
 * fyai_event_age_words() at @s. Returns its byte length on a strict match, or
 * 0 otherwise.
 */
static size_t event_age_note(const char *s)
{
	static const char * const unit[] = { "s", "min", "h", "day", "days" };
	const char *p = s;
	size_t i, n;

	if (strncmp(p, "(received ", 10))
		return 0;
	p += 10;
	if (!isdigit((unsigned char)*p))
		return 0;
	while (isdigit((unsigned char)*p))
		p++;
	if (*p++ != ' ')
		return 0;
	for (i = 0; i < sizeof(unit) / sizeof(unit[0]); i++) {
		n = strlen(unit[i]);
		if (!strncmp(p, unit[i], n) && !strncmp(p + n, " ago)", 5)) {
			p += n + 5;
			return p[0] == '\0' || p[0] == '\n' || p[0] == ' ' ?
			       (size_t)(p - s) : 0;
		}
	}
	return 0;
}

char *fyai_event_age_words(long long age, char *buf, size_t size)
{
	if (age < 0)
		age = 0;
	if (age < 60)
		snprintf(buf, size, "%lld s", age);
	else if (age < 3600)
		snprintf(buf, size, "%lld min", age / 60);
	else if (age < 86400)
		snprintf(buf, size, "%lld h", age / 3600);
	else
		snprintf(buf, size, "%lld day%s", age / 86400,
			 age / 86400 == 1 ? "" : "s");
	return buf;
}

char *fyai_event_aged_text(const char *text, long long age)
{
	char words[32], *out = NULL;
	const char *eol;
	size_t head;

	fyai_event_age_words(age, words, sizeof(words));
	if (*text != '[') {
		if (asprintf(&out, "[received %s ago]\n%s", words, text) < 0)
			return NULL;
		return out;
	}
	eol = strchr(text, '\n');
	head = eol ? (size_t)(eol - text) : strlen(text);
	if (asprintf(&out, "%.*s (received %s ago)%s", (int)head, text, words,
		     text + head) < 0)
		return NULL;
	return out;
}

char *fyai_event_pretty(const char *text, int width)
{
	const char *kind, *name, *tail, *body, *close, *p, *data, *rest = "";
	const char *id = NULL;
	const char *aged;
	size_t klen, nlen, tlen, dlen, idlen, alen;
	char *out = NULL, *answers;
	size_t len = 0;
	FILE *mf;

	if (!text || *text != '[')
		return NULL;
	kind = text + 1;
	for (p = kind; event_kind_char(*p); p++)
		;
	klen = (size_t)(p - kind);
	if (!klen || p[0] != ' ' || p[1] != '\'')
		return NULL;
	name = p + 2;
	close = strchr(name, '\'');
	if (!close)
		return NULL;
	nlen = (size_t)(close - name);
	/* The tail runs to the bracket that ends the header. */
	tail = close + 1;
	p = strchr(tail, ']');
	if (!p)
		return NULL;
	tlen = (size_t)(p - tail);
	body = p + 1;
	while (*body == ' ')
		body++;
	if (*body == '\n')
		body++;
	while (tlen && *tail == ' ') {
		tail++;
		tlen--;
	}
	/* Keep any trailing "(received ... ago)" annotation in the header. */
	aged = NULL;
	alen = event_age_note(body);
	if (alen) {
		aged = body;
		body += alen;
		while (*body == ' ')
			body++;
		if (*body == '\n')
			body++;
	}

	/* A source event has its id after the header: it is the header too. */
	idlen = 0;
	if (event_kind_is(kind, klen, "event") && *body != '<') {
		id = body;
		idlen = strcspn(body, "\n");
		body += idlen;
		if (*body == '\n')
			body++;
	}

	mf = open_memstream(&out, &len);
	if (!mf)
		return NULL;
	fprintf(mf, "**%.*s** `%.*s`", (int)klen, kind, (int)nlen, name);
	if (tlen)
		fprintf(mf, " %.*s", (int)tlen, tail);
	if (idlen)
		fprintf(mf, " %.*s", (int)idlen, id);
	if (aged)
		fprintf(mf, " %.*s", (int)alen, aged);
	fprintf(mf, "\n");
	if (*body) {
		fprintf(mf, "\n");
		answers = event_kind_is(kind, klen, "question") ?
			  event_answers(body) : NULL;
		data = event_kind_is(kind, klen, "event") ?
		       event_external_data(body, &dlen, &rest) : NULL;
		if (answers) {
			fprintf(mf, "%s", answers);
			free(answers);
		} else if (data) {
			/* Render payload as YAML; fall back to raw JSON. */
			if (!event_data_draw(mf, body, data, dlen,
					     width > 0 ? width : EVENT_WIDTH))
				fprintf(mf, "```json\n%.*s\n```\n", (int)dlen, data);
			if (*rest)
				fprintf(mf, "\n%s\n", rest);
		} else if (event_kind_is(kind, klen, "monitor")) {
			/* The lines that a monitor reports keep their breaks. */
			fprintf(mf, "```\n%s\n```\n", body);
		} else {
			fprintf(mf, "%s\n", body);
		}
	}
	fclose(mf);
	return out;
}
