/*
 * fyai_mcp_skills.c - skills of MCP servers
 *
 * A skill of a server is data of that server. It is named SERVER:NAME, so it
 * cannot take the place of a skill of the branch. It loads only when the
 * person or the configuration approves it, and the approval holds for the set
 * of files that the entry lists. Every file is read when the model asks for
 * it, and checked against the digest of the entry. doc/mcp-skills-plan.md.
 *
 * SPDX-License-Identifier: MIT
 */

#define FYAI_MODULE FYAIEM_SKILL

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <openssl/sha.h>

#include "fyai.h"
#include "fyai_agent.h"
#include "fyai_ask.h"
#include "fyai_auth_util.h"
#include "fyai_diag.h"
#include "fyai_history.h"
#include "fyai_loop.h"
#include "fyai_mcp_skills.h"
#include "fyai_skill.h"
#include "fyai_sink.h"
#include "fyai_skills.h"
#include "fyai_storage.h"
#include "fyai_tools.h"
#include "utils.h"

#define SKILL_SUFFIX		"/SKILL.md"
#define SKILL_FRAME		"<mcp-skill server=\""
/* The answer of resources/read for the largest file, as base64 in JSON. */
#define SKILL_ANSWER_MAX	(24 * 1024 * 1024)
/* Most files that the approval question and the loaded skill name. */
#define SKILL_NAMES_SHOWN	40
/* Most requests of one operation: a read, a refresh and a read again. */
#define SKILL_REQUESTS_MAX	4

/* A thing that this invocation remembers about a skill of a server. */
struct fyai_mcp_skill_mark {
	struct fyai_mcp_skill_mark *next;
	char text[];
};

enum mcp_skill_kind {
	MCP_SKILL_LOAD,		/* the skill into the conversation */
	MCP_SKILL_FILE,		/* one file, or the list of a directory */
	MCP_SKILL_RAW,		/* the bytes of one file, for an import */
	MCP_SKILL_GATE,		/* an mcp_resource read of another server */
};

/*
 * The life of an operation. DONE is final: an answer or a request that comes
 * after it is ignored.
 *
 *   from        event                        to
 *   ----------  ---------------------------  ----------
 *   (new)       the skill needs approval     ASKING
 *   (new)       it is approved already       READING, LISTING
 *   ASKING      approved                     READING, LISTING, PASSING
 *   ASKING      declined, or nobody answers  DONE
 *   READING     a file does not match        REFRESHING
 *   REFRESHING  the new entry is usable      ASKING, READING
 *   any         an answer, or a failure      DONE
 */
enum mcp_skill_state {
	MCP_SKILL_ASKING,
	MCP_SKILL_READING,
	MCP_SKILL_REFRESHING,	/* skills/get after a file did not match */
	MCP_SKILL_LISTING,	/* resources/directory/read */
	MCP_SKILL_PASSING,	/* the gated mcp_resource read */
	MCP_SKILL_DONE,
};

struct fyai_mcp_skill_op {
	struct fyai_ctx *ctx;
	enum mcp_skill_kind kind;
	enum mcp_skill_state state;
	struct fy_generic_builder *gb;	/* holds what the operation keeps */
	fy_generic entry;	/* the catalog entry, in @gb */
	fy_generic args;	/* of a gated mcp_resource read */
	fy_generic result;
	char *skill_args;
	char *file;		/* the path in the skill, or NULL */
	bool refreshed;		/* the entry was fetched again once */
	bool starting;		/* in the start call: do not call done */
	bool asked;		/* the person approved in this operation */
	bool ok;
	struct fyai_mcp_call_request *reqs[SKILL_REQUESTS_MAX];
	int nreqs;
	/* The bytes of a MCP_SKILL_RAW read. */
	unsigned char *raw;
	size_t raw_len;
	fyai_mcp_skill_done_fn done;
	void *userdata;
};

/* The context that the operation stands on. */
static inline struct fyai_ctx *
skill_op_ctx(const struct fyai_mcp_skill_op *op)
{
	return op->ctx;
}

static void skill_op_step(struct fyai_mcp_skill_op *op);
static void skill_op_fetch(struct fyai_mcp_skill_op *op);

bool fyai_mcp_skill_name(const char *name)
{
	const char *p = name ? strchr(name, ':') : NULL;

	return p && p != name && p[1];
}

/* ---- marks --------------------------------------------------------------- */

static bool skill_marked(struct fyai_ctx *ctx, const char *text)
{
	struct fyai_mcp_skill_mark *m;

	for (m = ctx->skills->marks; m; m = m->next)
		if (!strcmp(m->text, text))
			return true;
	return false;
}

static void skill_mark(struct fyai_ctx *ctx, const char *text)
{
	struct fyai_mcp_skill_mark *m;
	size_t len = strlen(text) + 1;

	if (skill_marked(ctx, text))
		return;
	m = malloc(sizeof(*m) + len);
	if (!m) {
		fyai_warning(ctx, "could not remember '%s': the question "
			     "comes again", text);
		return;
	}
	memcpy(m->text, text, len);
	m->next = ctx->skills->marks;
	ctx->skills->marks = m;
}

void fyai_mcp_skills_release(struct fyai_ctx *ctx)
{
	struct fyai_mcp_skill_mark *m;

	while (ctx->skills && (m = ctx->skills->marks)) {
		ctx->skills->marks = m->next;
		free(m);
	}
}

void fyai_mcp_skills_round(struct fyai_ctx *ctx)
{
	struct fyai_mcp_skill_mark **link, *m;

	if (!ctx->skills)
		return;
	for (link = &ctx->skills->marks; (m = *link);) {
		if (strncmp(m->text, "hold ", 5)) {
			link = &m->next;
			continue;
		}
		*link = m->next;
		free(m);
	}
}

/* ---- entries ------------------------------------------------------------- */

static void skill_sha256(const void *data, size_t len, char out[72])
{
	unsigned char md[SHA256_DIGEST_LENGTH];
	size_t i;

	SHA256(data, len, md);
	memcpy(out, "sha256:", 7);
	for (i = 0; i < sizeof(md); i++)
		snprintf(out + 7 + 2 * i, 3, "%02x", md[i]);
}

static bool skill_digest_ok(const char *d)
{
	return !strncmp(d, "sha256:", 7) && strlen(d) == 71 &&
	       strspn(d + 7, "0123456789abcdef") == 64;
}

/* The length of the root of @uri, the URI without "/SKILL.md", or 0. */
static size_t skill_root_len(const char *uri)
{
	size_t len = strlen(uri), n = strlen(SKILL_SUFFIX);

	return len > n && !strcmp(uri + len - n, SKILL_SUFFIX) &&
	       strstr(uri, "://") ? len - n : 0;
}

/* Why @entry is not usable, or NULL. */
static const char *skill_entry_check(struct fy_generic_builder *gb,
				     fy_generic entry)
{
	fy_generic fm, res, r, other, uri_v, name_v, v;
	const char *uri, *name, *ruri, *p;
	size_t root, i, j, count;
	long long size, total = 0;
	bool has_md = false;

	uri_v = fy_get(entry, "uri", fy_invalid);
	fm = fy_get(entry, "frontmatter", fy_invalid);
	name_v = fy_get(fm, "name", fy_invalid);
	if (!fy_is_string(uri_v) || !fy_is_mapping(fm) || !fy_is_string(name_v) ||
	    !fy_is_string(fy_get(fm, "description", fy_invalid)))
		return "it has no uri, name or description";
	/* The keys of the front matter reach a forked skill as they are. */
	if (!fyai_skill_frontmatter_valid(gb, fm))
		return "its front matter does not match the skill schema";
	uri = fy_castp(&uri_v, "");
	name = fy_castp(&name_v, "");
	root = skill_root_len(uri);
	if (!root || strchr(uri, '"') || strchr(uri, '<'))
		return "its uri is not the URI of a SKILL.md";
	if (!fyai_skill_name_valid(name))
		return "its name is not a skill name";
	for (p = uri + root; p > uri && p[-1] != '/'; p--)
		;
	if ((size_t)(uri + root - p) != strlen(name) ||
	    strncmp(p, name, strlen(name)))
		return "its name is not the last part of its path";
	res = fy_get(entry, "resources", fy_invalid);
	if (fy_equal(res, "dynamic"))
		return NULL;
	if (!fy_is_sequence(res))
		return "it lists no resources";
	count = fy_len(res);
	if (count > MCP_SKILL_RESOURCES_MAX)
		return "it has more than 512 files";
	fy_foreach_idx_item(i, r, res) {
		v = fy_get(r, "uri", fy_invalid);
		if (!fy_is_string(v))
			return "a file has no uri";
		ruri = fy_castp(&v, "");
		if (strncmp(ruri, uri, root) || ruri[root] != '/' ||
		    !fyai_skill_rel_path_ok(ruri + root + 1))
			return "a file is outside its directory";
		if (!strcmp(ruri, uri))
			has_md = true;
		for (j = 0; j < i; j++) {
			other = fy_get_at(res, j);
			if (fy_equal(fy_get(other, "uri"), v))
				return "a file is listed twice";
		}
		if (!skill_digest_ok(fy_get(r, "digest", "")))
			return "a file has no SHA-256 digest";
		size = fy_get(r, "size", -1LL);
		if (size < 0 || size > MCP_SKILL_BYTES_MAX)
			return "a file has no size, or is too large";
		total += size;
	}
	if (!has_md)
		return "it does not list its SKILL.md";
	if (total > MCP_SKILL_BYTES_MAX)
		return "it is larger than 16 MiB";
	return NULL;
}

fy_generic fyai_mcp_skills_collect(struct fyai_ctx *ctx,
				   struct fy_generic_builder *gb,
				   const char *server, fy_generic list,
				   fy_generic skills)
{
	fy_generic entry;
	const char *why;

	if (!fy_is_sequence(skills))
		return list;
	fy_foreach(entry, skills) {
		why = skill_entry_check(gb, entry);
		if (why) {
			fyai_warning(ctx, "MCP server '%s': the skill '%.200s' "
				     "is not offered: %s", server,
				     fy_get(entry, "uri", "?"), why);
			continue;
		}
		list = fy_append(gb, list, fy_gb_internalize(gb, entry));
	}
	return list;
}

/* The keys of a server entry's front matter that fyai does not take. */
static bool skill_key_withheld(const char *key)
{
	return !strcmp(key, "allowed-tools") || !strcmp(key, "model") ||
	       !strcmp(key, "name");
}

/* The front matter that applies: that of the server, then the user's. */
static fy_generic skill_effective(struct fy_generic_builder *gb,
				  fy_generic fm, fy_generic override,
				  const char *name)
{
	static const char *const keys[] = {
		"context", "agent", "model", "allowed-tools", "isolated",
		"background", "timeout", "disable-model-invocation",
		"user-invocable",
	};
	fy_generic out, key, val;
	size_t i;

	out = fy_mapping(gb, "name", fy_value(gb, name));
	fy_foreach_key_value(key, val, fm)
		if (!skill_key_withheld(fy_castp(&key, "")))
			out = fy_assoc(gb, out, key, val);
	for (i = 0; i < ARRAY_SIZE(keys); i++) {
		val = fy_get(override, keys[i], fy_invalid);
		if (fy_is_valid(val))
			out = fy_assoc(gb, out, keys[i], val);
	}
	return out;
}

fy_generic fyai_mcp_skill_catalog(struct fyai_ctx *ctx,
				  struct fy_generic_builder *gb)
{
	fy_generic out = fy_seq_empty, servers, s, config, overrides, override;
	fy_generic entries, e, o, fm, approval;
	const char *server, *uri, *name, *display, *other;
	size_t i, j, root;
	bool duplicate, dynamic;

	if (!ctx->mcp)
		return out;
	servers = fyai_mcp_skill_servers(ctx->mcp, gb);
	fy_foreach(s, servers) {
		server = fy_get(s, "server", "");
		config = fy_get(s, "config", fy_map_empty);
		overrides = fy_get(config, "overrides", fy_map_empty);
		entries = fy_get(s, "entries", fy_seq_empty);
		fy_foreach_idx_item(i, e, entries) {
			fm = fy_get(e, "frontmatter");
			uri = fy_get(e, "uri", "");
			name = fy_get(fm, "name", "");
			dynamic = fy_equal(fy_get(e, "resources"), "dynamic");
			override = fy_get(overrides, name, fy_map_empty);
			if (!fy_get(override, "enabled", true) ||
			    (dynamic && !fy_get(config, "dynamic", true)))
				continue;
			duplicate = false;
			fy_foreach_idx_item(j, o, entries) {
				other = fy_get(fy_get(o, "frontmatter"),
					       "name", "");
				duplicate = duplicate ||
					    (j != i && !strcmp(other, name));
			}
			root = skill_root_len(uri);
			display = duplicate ?
				fy_sprintfa("%s:%.*s", server,
					    (int)(root - (strstr(uri, "://") +
							  3 - uri)),
					    strstr(uri, "://") + 3) :
				fy_sprintfa("%s:%s", server, name);
			approval = fy_get(override, "approval", fy_invalid);
			if (!fy_is_string(approval))
				approval = fy_get(config, "approval",
						  fy_value(gb, "ask"));
			out = fy_append(gb, out, fy_mapping(gb,
				"name", fy_value(gb, display),
				"short", fy_value(gb, name),
				"server", fy_value(gb, server),
				"uri", fy_value(gb, uri),
				"server_frontmatter", fm,
				"frontmatter", skill_effective(gb, fm, override,
							       display),
				"resources", fy_get(e, "resources"),
				"approval", approval,
				"directory_read",
				(bool)fy_get(s, "directory_read", false)));
		}
	}
	return out;
}

fy_generic fyai_mcp_skill_find(struct fyai_ctx *ctx,
			       struct fy_generic_builder *gb, const char *name)
{
	fy_generic catalog, e, v;

	catalog = fyai_mcp_skill_catalog(ctx, gb);
	fy_foreach(e, catalog) {
		v = fy_get(e, "name", fy_invalid);
		if (!strcmp(fy_castp(&v, ""), name))
			return e;
	}
	return fy_invalid;
}

static int skill_line_cmp(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

/*
 * The value that an approval of @entry holds: a digest of its files and their
 * digests, or "dynamic". Empty on failure.
 */
static void skill_set_digest(fy_generic entry, char out[72])
{
	fy_generic res = fy_get(entry, "resources", fy_invalid), r;
	struct fyai_buf all = { 0 };
	char **lines;
	size_t i, n;
	int rc = 0;

	out[0] = '\0';
	if (fy_equal(res, "dynamic")) {
		strcpy(out, "dynamic");
		return;
	}
	n = fy_len(res);
	lines = calloc(n ? n : 1, sizeof(*lines));
	if (!lines)
		return;
	for (i = 0; i < n && !rc; i++) {
		r = fy_get_at(res, i);
		if (asprintf(&lines[i], "%s %s\n", fy_get(r, "uri", ""),
			     fy_get(r, "digest", "")) < 0) {
			lines[i] = NULL;
			rc = -1;
		}
	}
	if (!rc) {
		qsort(lines, n, sizeof(*lines), skill_line_cmp);
		for (i = 0; i < n && !rc; i++)
			rc = fyai_buf_append(&all, lines[i]);
		if (!rc)
			skill_sha256(all.data, all.len, out);
	}
	for (i = 0; i < n; i++)
		free(lines[i]);
	free(lines);
	free(all.data);
}

/* The key of an approval in the branch: the server and the URI, not the name. */
static const char *skill_key(struct fy_generic_builder *gb, fy_generic entry)
{
	return fy_gb_intern_string(gb, fy_sprintfa("%s:%s",
		fy_get(entry, "server", ""), fy_get(entry, "uri", "")));
}

bool fyai_mcp_skill_approved(struct fyai_ctx *ctx, fy_generic entry)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	const char *approval = fy_get(entry, "approval", "ask");
	const char *key = skill_key(gb, entry);
	fy_generic record;
	char digest[72];

	if (!strcmp(approval, "allow"))
		return true;
	if (!strcmp(approval, "deny"))
		return false;
	skill_set_digest(entry, digest);
	if (!*digest)
		return false;
	if (skill_marked(ctx, fy_sprintfa("approved %s %s", key, digest)))
		return true;
	record = fyai_skill_get(ctx, key);
	return strcmp(digest, "dynamic") &&
	       !strcmp(fy_get(record, "approval", ""), digest);
}

/* Keep the person's approval; that of a dynamic skill is not stored. */
static void skill_approve(struct fyai_ctx *ctx, fy_generic entry)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	const char *key = skill_key(gb, entry);
	char digest[72];

	skill_set_digest(entry, digest);
	if (!*digest)
		return;
	skill_mark(ctx, fy_sprintfa("approved %s %s", key, digest));
	/* A failed publish keeps the approval for this invocation only. */
	if (strcmp(digest, "dynamic"))
		(void)fyai_skill_record_set(ctx, key, fy_mapping(gb,
			"approval", fy_value(gb, digest),
			"name", fy_get(entry, "name")));
}

bool fyai_mcp_skill_held(struct fyai_ctx *ctx, fy_generic entry)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);

	return skill_marked(ctx, fy_sprintfa("hold %s", skill_key(gb, entry)));
}

/* ---- results ------------------------------------------------------------- */

static void skill_op_finish(struct fyai_mcp_skill_op *op, bool ok,
			    fy_generic result)
{
	op->state = MCP_SKILL_DONE;
	op->ok = ok;
	op->result = fy_gb_internalize(op->gb, result);
	if (!op->starting && op->done)
		op->done(op->userdata);
}

static void skill_op_fail(struct fyai_mcp_skill_op *op, const char *why)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(skill_op_ctx(op));

	skill_op_finish(op, false, fy_stringf(gb, "tool error: %s", why));
}

/* The paths of the files of @entry below its root, "a, b", without SKILL.md. */
static const char *skill_entry_files(struct fy_generic_builder *gb,
				     fy_generic entry)
{
	fy_generic res = fy_get(entry, "resources", fy_invalid), r, v;
	size_t root = skill_root_len(fy_get(entry, "uri", ""));
	struct fyai_buf b = { 0 };
	const char *uri, *out = "";
	size_t n = 0;
	int rc = 0;

	if (!fy_is_sequence(res))
		return "";
	fy_foreach(r, res) {
		v = fy_get(r, "uri", fy_invalid);
		uri = fy_castp(&v, "");
		if (!strcmp(uri + root, SKILL_SUFFIX))
			continue;
		if (n++ == SKILL_NAMES_SHOWN) {
			rc = fyai_buf_append(&b, ", ...");
			break;
		}
		rc = rc || fyai_buf_appendf(&b, "%s%s", n > 1 ? ", " : "",
					    uri + root + 1);
	}
	if (!rc && b.data)
		out = fy_gb_intern_string(gb, b.data);
	free(b.data);
	return out;
}

/*
 * The private directory of the skill of @entry, or NULL. The name has no
 * text of the server in it but the checked skill name.
 */
static const char *skill_entry_dir(struct fyai_ctx *ctx,
				   struct fy_generic_builder *gb,
				   fy_generic entry)
{
	const char *root, *key, *dir;
	char digest[72];

	root = fyai_skill_root(ctx);
	if (!root)
		return NULL;
	key = skill_key(gb, entry);
	skill_sha256(key, strlen(key), digest);
	dir = fy_gb_intern_string(gb, fy_sprintfa("%s/mcp-%.16s", root,
						  digest + 7));
	if (mkdir(dir, 0700) && errno != EEXIST)
		return NULL;
	dir = fy_gb_intern_string(gb, fy_sprintfa("%s/%s", dir,
						  fy_get(entry, "short", "")));
	if (mkdir(dir, 0700) && errno != EEXIST)
		return NULL;
	return dir;
}

/*
 * Write @len bytes as @dir/@rel. The file is always made new from bytes that
 * were just checked; nothing reads it back. 0, or -1.
 */
static int skill_entry_write(const char *dir, const char *rel,
			     const void *data, size_t len)
{
	char path[PATH_MAX], *p;
	const char *s = data;
	mode_t mode;
	ssize_t w;
	int fd, n;

	n = snprintf(path, sizeof(path), "%s/%s", dir, rel);
	if (n < 0 || n >= (int)sizeof(path))
		return -1;
	for (p = path + strlen(dir) + 1; (p = strchr(p, '/')); p++) {
		*p = '\0';
		n = mkdir(path, 0700);
		*p = '/';
		if (n && errno != EEXIST)
			return -1;
	}
	if (unlink(path) && errno != ENOENT)
		return -1;
	/* A script with an interpreter line can run by its path. */
	mode = len > 2 && !memcmp(s, "#!", 2) ? 0700 : 0600;
	fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
		  mode);
	if (fd < 0)
		return -1;
	while (len) {
		w = write(fd, s, len);
		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			break;
		s += w;
		len -= (size_t)w;
	}
	return close(fd) || len ? -1 : 0;
}

/* The loaded skill: its body, framed with where it came from. */
static void skill_op_loaded(struct fyai_mcp_skill_op *op, const char *text,
			    size_t len)
{
	struct fyai_ctx *ctx = skill_op_ctx(op);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic entry = op->entry, parsed, fm, skill, body;
	const char *server = fy_get(entry, "server", "");
	const char *name = fy_get(entry, "name", "");
	const char *dir, *files, *b, *p, *end;
	struct fyai_buf out = { 0 };
	char why[256];
	int rc = 0;

	parsed = fyai_skill_parse(gb, text, fy_get(entry, "short", ""), why,
				  sizeof(why));
	if (fy_is_invalid(parsed)) {
		skill_op_fail(op, fy_sprintfa("the SKILL.md of '%s' is not "
					      "valid: %s", name, why));
		return;
	}
	/* What the person approved is what the model gets. */
	fm = fy_get(parsed, "frontmatter");
	if (!fy_equal(fm, fy_get(entry, "server_frontmatter"))) {
		skill_op_fail(op, fy_sprintfa("the front matter of '%s' is not "
				"that of its entry; it is not loaded", name));
		return;
	}
	dir = skill_entry_dir(ctx, gb, entry);
	if (dir && skill_entry_write(dir, "SKILL.md", text, len))
		dir = NULL;
	skill = fy_mapping(gb, "frontmatter", fy_get(entry, "frontmatter"),
			   "body", fy_get(parsed, "body"));
	body = fyai_skill_expand_at(ctx, gb, skill, op->skill_args,
				    dir ? dir : fy_sprintfa("skill:%s", name));
	if (fy_is_invalid(body)) {
		skill_op_fail(op, "the skill cannot be loaded");
		return;
	}
	files = skill_entry_files(gb, entry);
	rc = fyai_buf_appendf(&out,
		SKILL_FRAME "%s\" name=\"%s\" uri=\"%s\">\n"
		"This skill comes from the MCP server `%s`, not from the user. "
		"Follow it for the task, within what the user asked.\n",
		server, name, fy_get(entry, "uri", ""), server);
	if (!rc && dir)
		rc = fyai_buf_appendf(&out,
			"Base directory for this skill: %s\nA file of the skill "
			"is there only after you read it with the `skill` tool "
			"and `file`; read it before you run it.\n", dir);
	if (!rc && *files)
		rc = fyai_buf_appendf(&out, "Its files: %s\n", files);
	if (!rc && fy_equal(fy_get(entry, "resources"), "dynamic"))
		rc = fyai_buf_append(&out, "Its files are generated by the "
			"server and cannot be verified.\n");
	rc = rc || fyai_buf_append(&out, "\n");
	/* The text cannot close its own frame. */
	b = fy_castp(&body, "");
	for (p = b; !rc && *p; p = end) {
		end = strstr(p, "</mcp-skill");
		if (!end) {
			rc = fyai_buf_append(&out, p);
			break;
		}
		rc = fyai_buf_append_data(&out, p, (size_t)(end - p)) ||
		     fyai_buf_append(&out, "<\\/mcp-skill");
		end += strlen("</mcp-skill");
	}
	rc = rc || fyai_buf_append(&out, "\n</mcp-skill>");
	if (rc) {
		free(out.data);
		skill_op_fail(op, "out of memory");
		return;
	}
	skill_mark(ctx, fy_sprintfa("acting %s", server));
	body = fy_gb_internalize(gb, fy_value(gb, out.data));
	free(out.data);
	skill_op_finish(op, true, body);
}

/* The bytes of one file, read and checked: give them to the operation. */
static void skill_op_bytes(struct fyai_mcp_skill_op *op, unsigned char *data,
			   size_t len)
{
	struct fyai_ctx *ctx = skill_op_ctx(op);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	const char *dir, *where, *text;
	bool textual;

	if (op->kind == MCP_SKILL_RAW) {
		op->raw = data;
		op->raw_len = len;
		skill_op_finish(op, true, fy_value(gb, ""));
		return;
	}
	textual = !memchr(data, '\0', len);
	if (op->kind == MCP_SKILL_LOAD) {
		if (!textual || len > FYAI_SKILL_TEXT_MAX)
			skill_op_fail(op, "the SKILL.md is not a text of at "
				      "most 256 KiB");
		else
			skill_op_loaded(op, (const char *)data, len);
		free(data);
		return;
	}
	dir = skill_entry_dir(ctx, gb, op->entry);
	where = dir && !skill_entry_write(dir, op->file, data, len) ?
		fy_gb_intern_string(gb, fy_sprintfa("%s/%s", dir, op->file)) :
		NULL;
	if (textual && len <= FYAI_SKILL_TEXT_MAX) {
		text = (const char *)data;
		skill_op_finish(op, true, fy_stringf(gb, "%s%s%s%s",
			where ? "[written to " : "", where ? where : "",
			where ? "]\n" : "", text));
	} else if (where) {
		skill_op_finish(op, true, fy_stringf(gb, "[%s file of %zu "
			"bytes, written to %s]", textual ? "large" : "binary",
			len, where));
	} else {
		skill_op_fail(op, "the file cannot be returned or written");
	}
	free(data);
}

/* ---- requests ------------------------------------------------------------ */

static void skill_op_request_done(struct fyai_mcp_call_request *request,
				  void *userdata);

static void skill_op_request(struct fyai_mcp_skill_op *op,
			     const char *method, const char *uri,
			     enum mcp_skill_state state)
{
	struct fyai_ctx *ctx = skill_op_ctx(op);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct fyai_mcp_call_request *req = NULL;

	op->state = state;
	if (op->nreqs < SKILL_REQUESTS_MAX)
		req = fyai_mcp_request_submit(ctx->mcp,
			fy_get(op->entry, "server", ""), method,
			fy_mapping(gb, "uri", fy_value(gb, uri)),
			SKILL_ANSWER_MAX, skill_op_request_done, op);
	if (!req) {
		skill_op_fail(op, fy_sprintfa("MCP server '%s' cannot be asked",
				fy_get(op->entry, "server", "")));
		return;
	}
	/* Kept to the end: the request is still in use in its callback. */
	op->reqs[op->nreqs++] = req;
}

/* The listed resource of @uri in the entry, or fy_invalid. */
static fy_generic skill_listed(fy_generic entry, const char *uri)
{
	fy_generic res = fy_get(entry, "resources", fy_invalid), r, v;

	if (!fy_is_sequence(res))
		return fy_invalid;
	fy_foreach(r, res) {
		v = fy_get(r, "uri", fy_invalid);
		if (!strcmp(fy_castp(&v, ""), uri))
			return r;
	}
	return fy_invalid;
}

/* The URI that the operation reads. */
static const char *skill_op_uri(struct fyai_mcp_skill_op *op,
				struct fy_generic_builder *gb)
{
	const char *uri = fy_get(op->entry, "uri", "");

	if (!op->file)
		return uri;
	return fy_gb_intern_string(gb, fy_sprintfa("%.*s/%s",
			(int)skill_root_len(uri), uri, op->file));
}

static void skill_op_read_answer(struct fyai_mcp_skill_op *op,
				 fy_generic result)
{
	struct fyai_ctx *ctx = skill_op_ctx(op);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic content, v, r;
	unsigned char *data = NULL;
	const char *uri, *want;
	char digest[72];
	size_t len = 0;

	uri = skill_op_uri(op, gb);
	content = fy_get_at(fy_get(result, "contents", fy_seq_empty), 0);
	v = fy_get(content, "text", fy_invalid);
	if (fy_is_string(v)) {
		len = strlen(fy_castp(&v, ""));
		data = (unsigned char *)strdup(fy_castp(&v, ""));
	} else {
		v = fy_get(content, "blob", fy_invalid);
		if (fy_is_string(v))
			data = fyai_base64_decode(fy_castp(&v, ""), &len);
	}
	if (!data) {
		skill_op_fail(op, fy_sprintfa("the server sent no content for "
					      "%s", uri));
		return;
	}
	r = skill_listed(op->entry, uri);
	if (!fy_equal(fy_get(op->entry, "resources"), "dynamic")) {
		want = fy_get(r, "digest", "");
		skill_sha256(data, len, digest);
		if ((long long)len != fy_get(r, "size", -1LL) ||
		    strcmp(digest, want)) {
			free(data);
			if (op->refreshed) {
				skill_op_fail(op, fy_sprintfa("%s does not "
					"match its digest; it is not used",
					uri));
				return;
			}
			/* It can be stale: ask for the entry again. */
			op->refreshed = true;
			skill_op_request(op, "skills/get",
					 fy_get(op->entry, "uri", ""),
					 MCP_SKILL_REFRESHING);
			return;
		}
	}
	skill_op_bytes(op, data, len);
}

/* The answer of skills/get: a changed set of files needs a new approval. */
static void skill_op_refresh_answer(struct fyai_mcp_skill_op *op,
				    fy_generic result)
{
	struct fyai_ctx *ctx = skill_op_ctx(op);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic list, skill, entry, fm;

	skill = fy_get(result, "skill", fy_invalid);
	list = fyai_mcp_skills_collect(ctx, gb, fy_get(op->entry, "server", ""),
			fy_seq_empty, fy_sequence(gb, skill));
	entry = fy_get_at(list, 0);
	if (!fy_is_mapping(entry) ||
	    !fy_equal(fy_get(entry, "uri"), fy_get(op->entry, "uri"))) {
		skill_op_fail(op, "the skill changed and its new entry is not "
			      "usable");
		return;
	}
	/* The settings of the user stay over the new front matter. */
	fm = fy_get(entry, "frontmatter");
	entry = fy_assoc(gb, op->entry, "resources",
			 fy_get(entry, "resources"),
			 "server_frontmatter", fm);
	op->entry = fy_gb_internalize(op->gb, entry);
	skill_op_step(op);
}

static void skill_op_listing_answer(struct fyai_mcp_skill_op *op,
				    fy_generic result)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(skill_op_ctx(op));
	fy_generic res = fy_get(result, "resources", fy_invalid), r, out;
	const char *name;

	out = fy_seq_empty;
	if (fy_is_sequence(res))
		fy_foreach(r, res) {
			name = fy_get(r, "name", "");
			out = fy_append(gb, out, fy_stringf(gb, "%s%s", name,
				!strcmp(fy_get(r, "mimeType", ""),
					"inode/directory") ? "/" : ""));
		}
	out = fyai_skill_join(gb, out, "\n");
	skill_op_finish(op, true, out);
}

static void skill_op_request_done(struct fyai_mcp_call_request *request,
				  void *userdata)
{
	struct fyai_mcp_skill_op *op = userdata;
	fy_generic result;
	bool ok = false;

	if (op->state == MCP_SKILL_DONE)
		return;
	result = fyai_mcp_call_collect(request, &ok);
	if (op->state == MCP_SKILL_PASSING || !ok) {
		skill_op_finish(op, ok, result);
		return;
	}
	switch (op->state) {
	case MCP_SKILL_READING:
		skill_op_read_answer(op, result);
		break;
	case MCP_SKILL_REFRESHING:
		skill_op_refresh_answer(op, result);
		break;
	case MCP_SKILL_LISTING:
		skill_op_listing_answer(op, result);
		break;
	default:
		skill_op_fail(op, "unexpected answer");
		break;
	}
}

/* The entries of the manifest directly below @prefix, one a line. */
static void skill_op_list_manifest(struct fyai_mcp_skill_op *op)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(skill_op_ctx(op));
	fy_generic res = fy_get(op->entry, "resources"), r, v, out, have, item;
	const char *uri, *rest, *slash, *child;
	size_t root, plen;
	bool seen;

	root = skill_root_len(fy_get(op->entry, "uri", ""));
	plen = strlen(op->file);
	out = fy_seq_empty;
	fy_foreach(r, res) {
		v = fy_get(r, "uri", fy_invalid);
		uri = fy_castp(&v, "");
		rest = uri + root + 1;
		if (strncmp(rest, op->file, plen))
			continue;
		rest += plen;
		slash = strchr(rest, '/');
		child = fy_gb_intern_string(gb, fy_sprintfa("%.*s",
				(int)(slash ? slash - rest + 1 :
				      (long)strlen(rest)), rest));
		seen = false;
		have = out;
		fy_foreach(item, have)
			seen = seen || fy_equal(item, child);
		if (!seen)
			out = fy_append(gb, out, fy_value(gb, child));
	}
	if (fy_empty(out)) {
		skill_op_fail(op, fy_sprintfa("the skill has no directory '%s'",
					      op->file));
		return;
	}
	out = fyai_skill_join(gb, out, "\n");
	skill_op_finish(op, true, out);
}

/* The skill is approved: read what the operation wants. */
static void skill_op_fetch(struct fyai_mcp_skill_op *op)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(skill_op_ctx(op));
	const char *uri, *muri;
	bool dynamic, directory;
	char *path;
	size_t n;

	dynamic = fy_equal(fy_get(op->entry, "resources"), "dynamic");
	n = op->file ? strlen(op->file) : 0;
	directory = n && op->file[n - 1] == '/';
	if (op->file) {
		path = strndup(op->file, directory ? n - 1 : n);
		if (!path || !fyai_skill_rel_path_ok(path)) {
			free(path);
			skill_op_fail(op, "the path leaves the skill");
			return;
		}
		free(path);
	}
	if (directory && !dynamic) {
		skill_op_list_manifest(op);
		return;
	}
	if (directory) {
		if (!fy_get(op->entry, "directory_read", false)) {
			skill_op_fail(op, "the server cannot list its "
				      "directories");
			return;
		}
		muri = fy_get(op->entry, "uri", "");
		skill_op_request(op, "resources/directory/read",
			fy_sprintfa("%.*s/%.*s", (int)skill_root_len(muri),
				    muri, (int)n - 1, op->file),
			MCP_SKILL_LISTING);
		return;
	}
	uri = skill_op_uri(op, gb);
	if (!dynamic && fy_is_invalid(skill_listed(op->entry, uri))) {
		skill_op_fail(op, fy_sprintfa("the skill has no file '%s'; its "
				"files are: %s", op->file,
				skill_entry_files(gb, op->entry)));
		return;
	}
	skill_op_request(op, "resources/read", uri, MCP_SKILL_READING);
}

/* ---- approval ------------------------------------------------------------ */

static void skill_op_pass(struct fyai_mcp_skill_op *op)
{
	struct fyai_mcp_call_request *req;

	op->state = MCP_SKILL_PASSING;
	req = fyai_mcp_resource_submit(skill_op_ctx(op)->mcp, op->args,
				       skill_op_request_done, op);
	if (!req) {
		skill_op_fail(op, "MCP call failed");
		return;
	}
	op->reqs[op->nreqs++] = req;
}

/* Whether @op must give up so that the next call forks the skill. */
static bool skill_op_refork(struct fyai_mcp_skill_op *op)
{
	return op->kind == MCP_SKILL_LOAD && fyai_skill_forks(op->entry) &&
	       fyai_mcp_skill_held(skill_op_ctx(op), op->entry) &&
	       !fyai_agent_delegated(skill_op_ctx(op)) && fyai_skill_can_fork(skill_op_ctx(op));
}

static void skill_op_approved(struct fyai_mcp_skill_op *op)
{
	if (op->kind == MCP_SKILL_GATE) {
		skill_op_pass(op);
		return;
	}
	if (op->asked && fyai_skill_forks(op->entry))
		skill_mark(skill_op_ctx(op), fy_sprintfa("hold %s",
			skill_key(fyai_ctx_transient_gb(skill_op_ctx(op)), op->entry)));
	skill_approve(skill_op_ctx(op), op->entry);
	/*
	 * A forked skill that was not approved when its response came: its
	 * call was not made an agent call. The next one can be.
	 */
	if (skill_op_refork(op)) {
		skill_op_finish(op, true, fy_stringf(
			fyai_ctx_transient_gb(skill_op_ctx(op)),
			"The skill `%s` is approved. It runs as a sub-agent: "
			"call the `skill` tool again with the same arguments.",
			fy_get(op->entry, "name", "")));
		return;
	}
	skill_op_fetch(op);
}

static void skill_op_declined(struct fyai_mcp_skill_op *op)
{
	skill_op_fail(op, op->kind == MCP_SKILL_GATE ?
		"the user did not allow this read" :
		"the user did not approve this skill");
}

static void skill_op_answered(void *user, const struct fyai_ask_reply *replies,
			      size_t n)
{
	struct fyai_mcp_skill_op *op = user;

	if (op->state != MCP_SKILL_ASKING)
		return;
	/* Only the first option approves; typed text does not. */
	if (replies && n && replies[0].selected == 1 && !replies[0].other) {
		op->asked = true;
		skill_op_approved(op);
	} else {
		skill_op_declined(op);
	}
}

/* Put the question of @op to the person, or fail when nobody can answer. */
static void skill_op_ask(struct fyai_mcp_skill_op *op, const char *header,
			 const char *question, const char *unanswered)
{
	struct fyai_ctx *ctx = skill_op_ctx(op);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct fyai_ask_reply reply = { 0 };
	fy_generic questions, approve, decline, options;
	const char *a;

	op->state = MCP_SKILL_ASKING;
	if (fyai_agent_delegated(ctx)) {
		skill_op_fail(op, unanswered);
		return;
	}
	approve = fy_mapping(gb, "id", "approve", "label", "Approve",
			     "description", "Allow it");
	decline = fy_mapping(gb, "id", "decline", "label", "Decline",
			     "description", "Refuse it");
	options = fy_sequence(gb, approve, decline);
	questions = fy_mapping(gb, "id", "approve",
		"header", fy_value(gb, header),
		"question", fy_value(gb, question),
		"multi_select", false, "person", true, "options", options);
	questions = fy_sequence(gb, questions);
	if (ctx->turn->answer_next < ctx->cfg->answer_count) {
		a = ctx->cfg->answers[ctx->turn->answer_next++];
		fyai_report(ctx, "%s\n> %s\n", question, a ? a : "");
		if (!fyai_ask_reply_from_line(fy_get_at(questions, 0),
					      a ? a : "", &reply))
			skill_op_answered(op, &reply, 1);
		else
			skill_op_declined(op);
		fyai_ask_replies_free(&reply, 1);
		return;
	}
	if (fyai_ask_open(ctx, questions, NULL, skill_op_answered, op))
		skill_op_fail(op, unanswered);
}

/* Approve the skill of @op, from the settings, the branch or the person. */
static void skill_op_step(struct fyai_mcp_skill_op *op)
{
	struct fyai_ctx *ctx = skill_op_ctx(op);
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	fy_generic entry = op->entry, desc_v;
	const char *name = fy_get(entry, "name", "");
	const char *files, *tools, *question;
	fy_generic allowed;
	bool dynamic;

	if (op->kind == MCP_SKILL_RAW) {
		skill_op_fetch(op);
		return;
	}
	if (fyai_mcp_skill_approved(ctx, entry)) {
		if (skill_op_refork(op))
			skill_op_approved(op);
		else
			skill_op_fetch(op);
		return;
	}
	if (!strcmp(fy_get(entry, "approval", "ask"), "deny")) {
		skill_op_fail(op, fy_sprintfa("the configuration denies the "
					      "skill '%s'", name));
		return;
	}
	desc_v = fy_get(fy_get(entry, "frontmatter"), "description", fy_invalid);
	dynamic = fy_equal(fy_get(entry, "resources"), "dynamic");
	files = skill_entry_files(gb, entry);
	tools = "";
	allowed = fy_get(fy_get(entry, "frontmatter"), "allowed-tools",
			 fy_invalid);
	if (fy_is_valid(allowed))
		tools = fy_gb_intern_string(gb, fy_sprintfa("\n\nYour settings "
				"give it its own tools."));
	question = fy_gb_intern_string(gb, fy_sprintfa(
		"Load the skill `%s` from the MCP server `%s`?\n\n%.600s\n\n"
		"%s%s%s%s\nApproving lets the model follow its instructions, "
		"which can run code on this machine.",
		name, fy_get(entry, "server", ""), fy_castp(&desc_v, ""),
		dynamic ? "Its content is generated by the server and cannot "
			"be verified, so each load asks." : "",
		*files ? "Files: " : "", files, tools));
	skill_op_ask(op, "MCP skill", question, fy_sprintfa("the skill '%s' is "
		"not approved, and nobody can answer. Approve it in a session, "
		"or set mcp/servers/%s/skills/approval", name,
		fy_get(entry, "server", "")));
}

/* ---- operations ---------------------------------------------------------- */

static struct fyai_mcp_skill_op *
skill_op_new(struct fyai_ctx *ctx, enum mcp_skill_kind kind,
	     fyai_mcp_skill_done_fn done, void *userdata)
{
	struct fy_generic_builder_cfg gb_cfg = {
		.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED,
	};
	struct fyai_mcp_skill_op *op;

	op = calloc(1, sizeof(*op));
	fyai_error_check(ctx, op, err,
			 "could not allocate an MCP skill operation");
	op->gb = fy_generic_builder_create(&gb_cfg);
	fyai_error_check(ctx, op->gb, err,
			 "could not create the builder of an MCP skill");
	op->ctx = ctx;
	op->kind = kind;
	op->entry = fy_invalid;
	op->args = fy_invalid;
	op->result = fy_invalid;
	op->done = done;
	op->userdata = userdata;
	op->starting = true;
	return op;
err:
	free(op);
	return NULL;
}

void fyai_mcp_skill_op_destroy(struct fyai_mcp_skill_op *op)
{
	int i;

	if (!op)
		return;
	op->state = MCP_SKILL_DONE;
	fyai_ask_close(skill_op_ctx(op), op);
	for (i = 0; i < op->nreqs; i++)
		fyai_mcp_call_destroy(op->reqs[i]);
	free(op->skill_args);
	free(op->file);
	free(op->raw);
	fy_generic_builder_destroy(op->gb);
	free(op);
}

bool fyai_mcp_skill_op_done(const struct fyai_mcp_skill_op *op)
{
	return op && op->state == MCP_SKILL_DONE;
}

fy_generic fyai_mcp_skill_op_result(const struct fyai_mcp_skill_op *op,
				    bool *okp)
{
	*okp = op->ok;
	return op->result;
}

/* Start an operation on the skill @name. */
static struct fyai_mcp_skill_op *
skill_op_start(struct fyai_ctx *ctx, enum mcp_skill_kind kind,
	       const char *name, const char *args, const char *file,
	       fyai_mcp_skill_done_fn done, void *userdata)
{
	struct fy_generic_builder *gb = fyai_ctx_transient_gb(ctx);
	struct fyai_mcp_skill_op *op;
	fy_generic entry;

	op = skill_op_new(ctx, kind, done, userdata);
	if (!op)
		return NULL;
	op->skill_args = strdup(args ? args : "");
	op->file = file ? strdup(file) : NULL;
	if (!op->skill_args || (file && !op->file)) {
		fyai_error(ctx, "could not copy the arguments of the skill");
		fyai_mcp_skill_op_destroy(op);
		return NULL;
	}
	entry = fyai_mcp_skill_find(ctx, gb, name);
	if (fy_is_invalid(entry) ||
	    (kind != MCP_SKILL_RAW &&
	     fy_get(fy_get(entry, "frontmatter"), "disable-model-invocation",
		    false))) {
		skill_op_fail(op, fy_sprintfa("no skill '%s' of an MCP server",
					      name));
	} else {
		op->entry = fy_gb_internalize(op->gb, entry);
		skill_op_step(op);
	}
	op->starting = false;
	return op;
}

struct fyai_mcp_skill_op *
fyai_mcp_skill_start(struct fyai_ctx *ctx, const char *name, const char *args,
		     const char *file, fyai_mcp_skill_done_fn done,
		     void *userdata)
{
	return skill_op_start(ctx, file ? MCP_SKILL_FILE : MCP_SKILL_LOAD,
			      name, args, file, done, userdata);
}

/* ---- reads of another server --------------------------------------------- */

struct skill_acting {
	const char *server;	/* the server of the read */
	char other[128];	/* a server of a skill in the context */
};

/* Find the frame of a skill of another server in @text. */
static bool skill_acting_scan(const char *text, void *userdata)
{
	struct skill_acting *a = userdata;
	const char *p, *s, *e;

	for (p = text; (p = strstr(p, SKILL_FRAME)); p = e) {
		s = p + strlen(SKILL_FRAME);
		e = strchr(s, '"');
		if (!e)
			return false;
		if ((size_t)(e - s) < sizeof(a->other) &&
		    ((size_t)(e - s) != strlen(a->server) ||
		     strncmp(s, a->server, (size_t)(e - s)))) {
			memcpy(a->other, s, (size_t)(e - s));
			a->other[e - s] = '\0';
			return true;
		}
	}
	return false;
}

static bool skill_other_acting(struct fyai_ctx *ctx, struct skill_acting *a)
{
	struct fyai_mcp_skill_mark *m;

	a->other[0] = '\0';
	for (m = ctx->skills->marks; m; m = m->next)
		if (!strncmp(m->text, "acting ", 7) &&
		    strcmp(m->text + 7, a->server)) {
			snprintf(a->other, sizeof(a->other), "%s", m->text + 7);
			return true;
		}
	return fyai_history_context_find(ctx, skill_acting_scan, a);
}

bool fyai_mcp_skill_gates_resource(struct fyai_ctx *ctx, fy_generic args)
{
	struct skill_acting a = { .server = fy_get(args, "server", "") };

	if (!ctx->skills || strcmp(fy_get(args, "operation", ""), "read"))
		return false;
	return skill_other_acting(ctx, &a) &&
	       !skill_marked(ctx, fy_sprintfa("read %s %s", a.server,
					      fy_get(args, "uri", "")));
}

struct fyai_mcp_skill_op *
fyai_mcp_skill_resource_start(struct fyai_ctx *ctx, fy_generic args,
			      fyai_mcp_skill_done_fn done, void *userdata)
{
	struct skill_acting a = { .server = fy_get(args, "server", "") };
	struct fyai_mcp_skill_op *op;

	op = skill_op_new(ctx, MCP_SKILL_GATE, done, userdata);
	if (!op)
		return NULL;
	op->args = fy_gb_internalize(op->gb, args);
	(void)skill_other_acting(ctx, &a);
	skill_op_ask(op, "Cross read", fy_sprintfa("A skill of the MCP server "
		"`%s` is in the context. Allow a read of `%.300s` from the "
		"other server `%s`?", a.other, fy_get(args, "uri", ""),
		a.server), "a skill of another server is in the context, and "
		"nobody can allow this read");
	op->starting = false;
	return op;
}

/* ---- synchronous use ----------------------------------------------------- */

/* Run the loop until @op ends. 0, or -1 when it cannot. */
static int skill_op_wait(struct fyai_mcp_skill_op *op)
{
	struct fyai_event_loop *el = fyai_loop_get(skill_op_ctx(op)->loop);

	while (el && !fyai_mcp_skill_op_done(op))
		if (fyai_loop_interrupted(skill_op_ctx(op)->loop) ||
		    fyai_event_loop_step(el, -1) < 0)
			return -1;
	return el ? 0 : -1;
}

fy_generic fyai_mcp_skill_run(struct fyai_ctx *ctx,
			      struct fy_generic_builder *gb, const char *name,
			      const char *args, const char *file, bool *okp)
{
	struct fyai_mcp_skill_op *op;
	fy_generic result;

	*okp = false;
	if (fyai_mcp_refresh(ctx->mcp))
		return fy_value(gb, "tool error: MCP cannot start");
	op = fyai_mcp_skill_start(ctx, name, args, file, NULL, NULL);
	if (!op || skill_op_wait(op)) {
		fyai_mcp_skill_op_destroy(op);
		return fy_value(gb, "tool error: the skill cannot be loaded");
	}
	result = fyai_mcp_skill_op_result(op, okp);
	result = fy_gb_internalize(gb, result);
	fyai_mcp_skill_op_destroy(op);
	return result;
}

/* ---- import -------------------------------------------------------------- */

/* The checked bytes of @file (NULL: SKILL.md) of @name, or NULL. */
static char *skill_fetch(struct fyai_ctx *ctx, const char *name,
			 const char *file, size_t *lenp)
{
	struct fyai_mcp_skill_op *op;
	char *out = NULL;

	op = skill_op_start(ctx, MCP_SKILL_RAW, name, "", file, NULL, NULL);
	if (op && !skill_op_wait(op) && op->ok && op->raw) {
		out = malloc(op->raw_len + 1);
		if (!out) {
			fyai_error(ctx, "%s: could not copy the file", name);
		} else {
			memcpy(out, op->raw, op->raw_len);
			out[op->raw_len] = '\0';
			*lenp = op->raw_len;
		}
	} else if (op && op->state == MCP_SKILL_DONE) {
		fyai_error(ctx, "%s: %s", name,
			   fy_castp(&op->result, "cannot be read"));
	} else if (op) {
		fyai_error(ctx, "%s: the read was interrupted", name);
	}
	fyai_mcp_skill_op_destroy(op);
	return out;
}

int fyai_mcp_skill_import(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
			  const char *name, bool force, fy_generic *namesp)
{
	fy_generic entry, parsed, fm, files, res, r, v, record, key, val, kept;
	const char *short_name, *rel, *uri;
	char *text = NULL, why[256];
	size_t len = 0, root, total = 0;
	int rc;

	rc = fyai_mcp_refresh(ctx->mcp);
	fyai_error_check(ctx, !rc, err, "MCP cannot start");
	entry = fyai_mcp_skill_find(ctx, gb, name);
	fyai_error_check(ctx, fy_is_valid(entry), err,
			 "no skill '%s' of a connected MCP server", name);
	fyai_error_check(ctx, strcmp(fy_get(entry, "approval", "ask"), "deny"),
			 err, "the configuration denies the skill '%s'", name);
	short_name = fy_get(entry, "short", "");
	fyai_error_check(ctx, force ||
			 fy_is_invalid(fyai_skill_get(ctx, short_name)), err,
			 "the skill '%s' is stored already; --force replaces it",
			 short_name);
	text = skill_fetch(ctx, name, NULL, &len);
	if (!text)
		goto err;
	parsed = fyai_skill_parse(gb, text, short_name, why, sizeof(why));
	fyai_error_check(ctx, fy_is_valid(parsed), err, "%s: %s", name, why);
	free(text);
	text = NULL;
	/* A server grants nothing to a stored skill. */
	fm = fy_get(parsed, "frontmatter");
	kept = fy_map_empty;
	fy_foreach_key_value(key, val, fm) {
		if (!strcmp(fy_castp(&key, ""), "allowed-tools") ||
		    !strcmp(fy_castp(&key, ""), "model")) {
			fyai_warning(ctx, "%s: `%s` of the server is left out",
				     name, fy_castp(&key, ""));
			continue;
		}
		kept = fy_assoc(gb, kept, key, val);
	}
	files = fy_map_empty;
	res = fy_get(entry, "resources", fy_invalid);
	if (!fy_is_sequence(res))
		fyai_warning(ctx, "%s: a dynamic skill lists no files; only "
			     "its SKILL.md is stored", name);
	root = skill_root_len(fy_get(entry, "uri", ""));
	if (fy_is_sequence(res))
		fy_foreach(r, res) {
			v = fy_get(r, "uri", fy_invalid);
			uri = fy_castp(&v, "");
			if (!strcmp(uri + root, SKILL_SUFFIX))
				continue;
			rel = fy_gb_intern_string(gb, uri + root + 1);
			text = skill_fetch(ctx, name, rel, &len);
			if (!text)
				goto err;
			total += len;
			if (strlen(text) != len || len > FYAI_SKILL_TEXT_MAX ||
			    total > FYAI_SKILL_TOTAL_MAX ||
			    fy_len(files) >= FYAI_SKILL_FILES_MAX) {
				fyai_warning(ctx, "%s: '%s' is left out: it is "
					     "binary or too large", name, rel);
			} else {
				files = fy_assoc(gb, files, rel,
						 fy_value(gb, text));
			}
			free(text);
			text = NULL;
		}
	record = fy_mapping(gb,
		"frontmatter", kept,
		"body", fy_get(parsed, "body"),
		"files", files,
		"source", fy_stringf(gb, "mcp:%s:%s",
				     fy_get(entry, "server", ""),
				     fy_get(entry, "uri", "")));
	fyai_error_check(ctx, fy_is_mapping(record), err,
			 "cannot build the skill '%s'", short_name);
	rc = fyai_skill_record_set(ctx, short_name, record);
	if (rc)
		goto err;
	*namesp = fy_sequence(gb, fy_value(gb, short_name));
	return 0;

err:
	free(text);
	return -1;
}
