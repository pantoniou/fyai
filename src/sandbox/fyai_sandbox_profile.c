/*
 * fyai_sandbox_profile.c - named sandbox profiles
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 *
 * A profile is data: the `sandbox_profiles` key of config.yaml.sample holds the
 * built-in ones, which an arena stores when it starts from the sample, and the
 * `sandbox_profiles` key of the configuration holds the rest. The sample is the
 * fallback for a name that the configuration lacks and for mounts
 * omitted by a stored profile. `lockdown` takes the legacy key `sandbox_lockdown`.
 */

#define FYAI_MODULE FYAIEM_CONFIG

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/utsname.h>

#include "fyai.h"
#include "fyai_sandbox.h"
#include "fyai_sandbox_profile.h"
#include "fyai_tools.h"
#include "fyai_yaml_flags.h"

/* FYAI_EMBEDDED_CONFIG[]: config.yaml.sample, which holds the built-in profiles. */
#include "embedded_config.inc"

/* Longest chain of `extends`. */
#define PROFILE_DEPTH_MAX	8

/* The embedded sample, which holds the built-in profiles and layers. */
static fy_generic profile_sample_doc(struct fyai_cfg *cfg)
{
	fy_generic_sized_string embedded;
	fy_generic doc;

	embedded.data = (const char *)FYAI_EMBEDDED_CONFIG;
	embedded.size = FYAI_EMBEDDED_CONFIG_LEN;
	doc = fy_parse(cfg->gb, embedded,
		       FYAI_YAML_PARSE_FLAGS | FYOPPF_INPUT_TYPE_STRING, NULL);
	return assert_valid_generic(doc,
		"Unable to parse the embedded sample (config.yaml.sample)");
}

/* The built-in profiles: the mapping `sandbox_profiles` of the embedded sample. */
static fy_generic profile_builtin_doc(struct fyai_cfg *cfg)
{
	return fy_get(profile_sample_doc(cfg), "sandbox_profiles", fy_invalid);
}

/*
 * Write the value of the placeholder @name of @len characters to @out.
 * Returns the length written, or -1 when the name is unknown or too long.
 */
static int placeholder_value(const char *name, size_t len, char *out,
			     size_t size)
{
	struct utsname un;
	const char *v;
	size_t i;
	int n;

	if (uname(&un))
		return -1;
	if (len == 8 && !strncmp(name, "hostname", len))
		n = snprintf(out, size, "%s", un.nodename);
	else if (len == 2 && !strncmp(name, "os", len)) {
		for (v = un.sysname, i = 0; *v && i + 1 < size; v++, i++)
			out[i] = tolower((unsigned char)*v);
		out[i] = '\0';
		n = (int)i;
	} else if (len == 4 && !strncmp(name, "arch", len))
		n = snprintf(out, size, "%s", un.machine);
	else if (len == 13 && !strncmp(name, "host_specific", len))
		n = snprintf(out, size, "~/.fyai/hosts/%s", un.nodename);
	else
		return -1;
	return n < 0 || (size_t)n >= size ? -1 : n;
}

/* Expand the placeholders of @in into @out. Returns 0, or -1 with @bad set. */
static int expand_path(const char *in, char *out, size_t size,
		       char *bad, size_t badsize)
{
	const char *end;
	size_t used = 0, len;
	int n;

	while (*in) {
		if (in[0] == '{' && in[1] == '{') {
			end = strstr(in + 2, "}}");
			if (!end)
				goto err;
			len = (size_t)(end - (in + 2));
			n = placeholder_value(in + 2, len, out + used,
					      size - used);
			if (n < 0) {
				snprintf(bad, badsize, "%.*s", (int)len, in + 2);
				return -1;
			}
			used += n;
			in = end + 2;
			continue;
		}
		if (used + 1 >= size)
			goto err;
		out[used++] = *in++;
	}
	out[used] = '\0';
	return 0;
err:
	snprintf(bad, badsize, "%s", in);
	return -1;
}

/* Expand the paths of the deny or allow list @seq in the builder of @cfg. */
static fy_generic expand_list(struct fyai_cfg *cfg, fy_generic seq, bool allow,
			      const char *profile, bool *ok)
{
	fy_generic out = fy_sequence(cfg->gb), e, pv, item;
	char buf[4096], bad[128];
	const char *s;

	fy_foreach(e, seq) {
		pv = allow && fy_is_mapping(e) ? fy_get(e, "path", fy_invalid) : e;
		s = fy_castp(&pv, "");
		if (expand_path(s, buf, sizeof(buf), bad, sizeof(bad))) {
			fyai_cfg_error(cfg, "sandbox profile '%s': unknown placeholder or "
				       "path too long in '%s'", profile, bad);
			*ok = false;
			return out;
		}
		item = fy_value(cfg->gb, buf);
		if (allow && fy_is_mapping(e))
			item = fy_assoc(cfg->gb, e, fy_value(cfg->gb, "path"), item);
		out = fy_append(cfg->gb, out, item);
	}
	return out;
}

/* One protocol of a network policy: the keys of @over replace those of @base. */
static fy_generic overlay_proto(struct fyai_cfg *cfg, fy_generic base,
				fy_generic over)
{
	fy_generic ports, bind, proto;

	if (!fy_is_mapping(base) && !fy_is_mapping(over))
		return fy_invalid;
	ports = fy_get(over, "ports", fy_invalid);
	if (!fy_is_sequence(ports))
		ports = fy_get(base, "ports", fy_invalid);
	bind = fy_get(over, "bind_ports", fy_invalid);
	if (!fy_is_sequence(bind))
		bind = fy_get(base, "bind_ports", fy_invalid);
	proto = fy_mapping(cfg->gb, "ports",
			   fy_is_sequence(ports) ? ports : fy_sequence(cfg->gb));
	if (fy_is_sequence(bind))
		proto = fy_assoc(cfg->gb, proto, fy_value(cfg->gb, "bind_ports"), bind);
	return proto;
}

/* @over on top of @base: `allow` adds, every other key that @over names replaces. */
static fy_generic overlay(struct fyai_cfg *cfg, fy_generic base, fy_generic over)
{
	fy_generic deny = fy_get(over, "deny", fy_invalid);
	fy_generic allow = fy_get(base, "allow", fy_invalid), e;
	fy_generic desc = fy_get(over, "description", fy_invalid);
	fy_generic bnet = fy_get(base, "network", fy_invalid);
	fy_generic onet = fy_get(over, "network", fy_invalid);
	fy_generic tcp, udp, net, out, view = fy_get(over, "view", fy_invalid);
	fy_generic list_root = fy_get(over, "list_root", fy_invalid);
	fy_generic home = fy_get(over, "home", fy_invalid);
	fy_generic mounts = fy_get(over, "mounts", fy_invalid);
	fy_generic expose = fy_get(base, "expose", fy_invalid);
	static const char *const added[] = { "reveal", "env" };
	fy_generic list;
	size_t i;

	if (!fy_is_sequence(deny))
		deny = fy_get(base, "deny", fy_invalid);
	if (!fy_is_sequence(allow))
		allow = fy_sequence(cfg->gb);
	fy_foreach(e, fy_get(over, "allow", fy_invalid))
		allow = fy_append(cfg->gb, allow, e);
	if (!fy_is_string(desc))
		desc = fy_get(base, "description", fy_invalid);
	tcp = overlay_proto(cfg, fy_get(bnet, "tcp", fy_invalid),
			    fy_get(onet, "tcp", fy_invalid));
	udp = overlay_proto(cfg, fy_get(bnet, "udp", fy_invalid),
			    fy_get(onet, "udp", fy_invalid));
	net = fy_mapping(cfg->gb);
	if (fy_is_valid(tcp))
		net = fy_assoc(cfg->gb, net, fy_value(cfg->gb, "tcp"), tcp);
	if (fy_is_valid(udp))
		net = fy_assoc(cfg->gb, net, fy_value(cfg->gb, "udp"), udp);
	out = fy_mapping(cfg->gb,
			 "deny", fy_is_sequence(deny) ? deny : fy_sequence(cfg->gb),
			 "allow", allow, "network", net);
	if (fy_is_string(desc))
		out = fy_assoc(cfg->gb, out, fy_value(cfg->gb, "description"), desc);
	if (!fy_is_bool(view))
		view = fy_get(base, "view", fy_invalid);
	if (fy_is_bool(view))
		out = fy_assoc(cfg->gb, out, fy_value(cfg->gb, "view"), view);
	if (!fy_is_bool(list_root))
		list_root = fy_get(base, "list_root", fy_invalid);
	if (fy_is_bool(list_root))
		out = fy_assoc(cfg->gb, out, fy_value(cfg->gb, "list_root"), list_root);
	if (!fy_is_mapping(home))
		home = fy_get(base, "home", fy_invalid);
	if (fy_is_mapping(home))
		out = fy_assoc(cfg->gb, out, fy_value(cfg->gb, "home"), home);
	if (!fy_is_sequence(expose))
		expose = fy_sequence(cfg->gb);
	/* `expose` adds to that of the profile that `extends`, as `allow` does. */
	fy_foreach(e, fy_get(over, "expose", fy_invalid))
		expose = fy_append(cfg->gb, expose, e);
	if (fy_len(expose))
		out = fy_assoc(cfg->gb, out, fy_value(cfg->gb, "expose"), expose);
	if (!fy_is_sequence(mounts))
		mounts = fy_get(base, "mounts", fy_invalid);
	if (fy_is_sequence(mounts))
		out = fy_assoc(cfg->gb, out, fy_value(cfg->gb, "mounts"), mounts);
	for (i = 0; i < sizeof(added) / sizeof(*added); i++) {
		list = fy_get(base, added[i], fy_seq_empty);
		fy_foreach(e, fy_get(over, added[i], fy_invalid))
			list = fy_append(cfg->gb, list, e);
		if (fy_len(list))
			out = fy_assoc(cfg->gb, out, fy_value(cfg->gb, added[i]), list);
	}
	/* The names of the layers that the profile it extends applied. */
	if (fy_is_sequence(fy_get(base, "layers", fy_invalid)))
		out = fy_assoc(cfg->gb, out, fy_value(cfg->gb, "layers"),
			       fy_get(base, "layers", fy_invalid));
	return out;
}

static int tmpfs_size_parse(fy_generic value, unsigned long long *size)
{
	*size = 0;
	return fy_is_invalid(value) ? 0 : fyai_parse_byte_size(fy_str(value), LLONG_MAX, size);
}

/* The mounts of a profile, with the placeholders of each `source` and `target` expanded. */
static fy_generic expand_mounts(struct fyai_cfg *cfg, fy_generic mounts,
				const char *profile, bool *ok)
{
	static const char *const keys[] = { "source", "target" };
	fy_generic out = fy_sequence(cfg->gb), e, v, item;
	char buf[4096], bad[128];
	const char *s;
	size_t i;
	unsigned long long size;

	if (!fy_is_sequence(mounts))
		return fy_invalid;
	fy_foreach(e, mounts) {
		item = e;
		for (i = 0; i < 2; i++) {
			v = fy_get(e, keys[i], fy_invalid);
			if (!fy_is_string(v))
				continue;
			s = fy_castp(&v, "");
			if (expand_path(s, buf, sizeof(buf), bad, sizeof(bad))) {
				fyai_cfg_error(cfg, "sandbox profile '%s': unknown placeholder or "
					       "path too long in '%s'", profile, bad);
				*ok = false;
				return out;
			}
			item = fy_assoc(cfg->gb, item, fy_value(cfg->gb, keys[i]),
					fy_value(cfg->gb, buf));
		}
		if (fy_equal(fy_get(item, "kind", fy_invalid), "tmpfs")) {
			v = fy_get(item, "target", fy_invalid);
			if (!fy_is_string(v) || fy_castp(&v, "")[0] != '/') {
				fyai_cfg_error(cfg, "sandbox profile '%s': a tmpfs target must be an absolute path",
					       profile);
				*ok = false;
				return out;
			}
			if (tmpfs_size_parse(fy_get(item, "size", fy_invalid), &size)) {
				fyai_cfg_error(cfg, "sandbox profile '%s': invalid tmpfs size", profile);
				*ok = false;
				return out;
			}
		}
		out = fy_append(cfg->gb, out, item);
	}
	return out;
}

bool fyai_sandbox_has_tmpfs(fy_generic policy)
{
#ifdef __linux__
	fy_generic e;

	fy_foreach(e, fy_get(policy, "mounts", fy_invalid))
		if (fy_equal(fy_get(e, "kind", fy_invalid), "tmpfs"))
			return true;
#else
	(void)policy;
#endif
	return false;
}

void fyai_sandbox_tmpfs_free(struct fyai_sandbox_path *paths, size_t n)
{
	while (n)
		free((char *)paths[--n].path);
	free(paths);
}

/* The resolved path of a `reveal` entry, or NULL. `$NAME` is the value of a variable. */
static char *reveal_resolve(const char *entry)
{
	char *given, *path;

	if (entry[0] == '$') {
		entry = getenv(entry + 1);
		if (!entry || entry[0] != '/')
			return NULL;
	}
	given = fyai_sandbox_resolve_path(NULL, entry);
	if (!given || given[0] != '/') {
		free(given);
		return NULL;
	}
	path = realpath(given, NULL);
	free(given);
	return path;
}

/* True when the resolved @path is, or is below, a denied path of @policy. */
static bool reveal_denied(fy_generic policy, const char *path)
{
	fy_generic d;
	char *given, *deny;
	bool denied = false;

	fy_foreach(d, fy_get(policy, "deny", fy_invalid)) {
		given = fyai_sandbox_resolve_path(NULL, fy_castp(&d, ""));
		deny = given && given[0] == '/' ? realpath(given, NULL) : NULL;
		denied = deny && fyai_path_beneath(path, deny);
		free(given);
		free(deny);
		if (denied)
			break;
	}
	return denied;
}

/*
 * Add to @paths the sources of the bind and overlay mounts of @policy that lie
 * below a tmpfs. The mounts are made after the tmpfs covers, so each source is
 * held before them and bound back, as a reveal is. A mount that is left out,
 * because its target does not exist or its source is denied, reveals nothing.
 */
static void reveal_mount_sources(fy_generic policy, struct fyai_sandbox_path *paths,
				 size_t *np)
{
	fy_generic e, v;
	char *path, *target;
	const char *src;
	size_t i, n = *np;
	bool readonly, found, keep;

	fy_foreach(e, fy_get(policy, "mounts", fy_invalid)) {
		if (fy_equal(fy_get(e, "kind", fy_invalid), "tmpfs"))
			continue;
		v = fy_get(e, "source", fy_invalid);
		src = fy_castp(&v, "");
		if (*src != '/' && *src != '~')
			continue;
		path = reveal_resolve(src);
		if (!path)
			continue;
		v = fy_get(e, "target", fy_invalid);
		target = fyai_sandbox_resolve_path(NULL, fy_is_string(v) ? fy_castp(&v, "") : src);
		keep = target && !access(target, F_OK) && !reveal_denied(policy, path);
		free(target);
		found = false;
		for (i = 0; keep && !found && i < n; i++)
			found = !paths[i].reveal && paths[i].mode != FYAI_SB_RO &&
				strcmp(path, paths[i].path) &&
				fyai_path_beneath(path, paths[i].path);
		keep = keep && found;
		/* An overlay only reads its source. */
		readonly = fy_equal(fy_get(e, "kind", fy_invalid), "overlay") ||
			   !strcmp(fy_get(e, "mode", "rw"), "ro");
		for (i = 0; keep && i < n; i++) {
			if (!paths[i].reveal || strcmp(path, paths[i].path))
				continue;
			if (paths[i].source && !readonly)
				paths[i].mode = FYAI_SB_RW;
			keep = false;
		}
		if (!keep) {
			free(path);
			continue;
		}
		paths[n++] = (struct fyai_sandbox_path){ .path = path,
			.mode = readonly ? FYAI_SB_RO : FYAI_SB_RW,
			.reveal = true, .source = true };
	}
	*np = n;
}

/*
 * Add the reveals of @policy to @paths, after its tmpfs entries. A reveal below
 * a tmpfs is bound back over it. A reveal below a denied directory makes that
 * directory a tmpfs, which holds only what is revealed. Any other reveal is
 * visible already, and one that does not exist is left out.
 */
static int reveal_paths(fy_generic policy, struct fyai_sandbox_path *paths, size_t *np)
{
	fy_generic e, d;
	char *path, *given, *dir;
	struct stat st;
	size_t i, n = *np;
	int rc = 0;

	fy_foreach(e, fy_get(policy, "reveal", fy_invalid)) {
		path = reveal_resolve(fy_castp(&e, ""));
		if (!path)
			continue;
		for (i = 0; i < n; i++)
			if (fyai_path_beneath(path, paths[i].path))
				break;
		if (i < n && (paths[i].reveal || paths[i].mode == FYAI_SB_RO ||
			      !strcmp(path, paths[i].path))) {
			free(path);
			continue;
		}
		if (i == n) {
			dir = NULL;
			fy_foreach(d, fy_get(policy, "deny", fy_invalid)) {
				given = fyai_sandbox_resolve_path(NULL, fy_castp(&d, ""));
				dir = given && given[0] == '/' ? realpath(given, NULL) : NULL;
				free(given);
				if (dir && strcmp(path, dir) && fyai_path_beneath(path, dir) &&
				    !stat(dir, &st) && S_ISDIR(st.st_mode))
					break;
				free(dir);
				dir = NULL;
			}
			if (!dir) {
				free(path);
				continue;
			}
			paths[n++] = (struct fyai_sandbox_path){ .path = dir, .mode = FYAI_SB_RW };
		}
		paths[n++] = (struct fyai_sandbox_path){ .path = path, .mode = FYAI_SB_RO,
							 .reveal = true };
	}
	*np = n;
	return rc;
}

int fyai_sandbox_tmpfs_paths(fy_generic policy, struct fyai_sandbox_path **pathsp, size_t *np)
{
	fy_generic mounts = fy_get(policy, "mounts", fy_invalid), e, target;
	struct fyai_sandbox_path *paths;
	char *path = NULL;
	struct stat st;
	size_t n = 0, i;
	unsigned long long size_bytes;
	enum fyai_sandbox_mode mode;
	int saved;

	*pathsp = NULL;
	*np = 0;
	if (!fyai_sandbox_has_tmpfs(policy))
		return 0;
	/*
	 * A mount can add itself or its source, and a reveal can add itself and
	 * the tmpfs of a denied directory.
	 */
	paths = calloc(fy_len(mounts) + 2 * fy_len(fy_get(policy, "reveal", fy_seq_empty)),
		       sizeof(*paths));
	if (!paths)
		return -1;
	fy_foreach(e, mounts) {
		if (!fy_equal(fy_get(e, "kind", fy_invalid), "tmpfs"))
			continue;
		mode = !strcmp(fy_get(e, "mode", "rw"), "ro") ? FYAI_SB_RO : FYAI_SB_RW;
		if (tmpfs_size_parse(fy_get(e, "size", fy_invalid), &size_bytes)) {
			errno = EINVAL;
			goto err_out;
		}
		target = fy_get(e, "target", fy_invalid);
		path = realpath(fy_castp(&target, ""), NULL);
		if (!path) {
			if (errno == ENOENT && fy_get(e, "if_exists", false))
				continue;
			goto err_out;
		}
		if (stat(path, &st))
			goto err_out;
		if (!S_ISDIR(st.st_mode) || !strcmp(path, "/") || strchr(path, '\n')) {
			errno = EINVAL;
			goto err_out;
		}
		/* A symlink can name a mount already in the list. */
		for (i = 0; i < n; i++) {
			if (!strcmp(path, paths[i].path))
				break;
			if (fyai_path_beneath(path, paths[i].path) || fyai_path_beneath(paths[i].path, path)) {
				errno = EINVAL;
				goto err_out;
			}
		}
		if (i == n)
			paths[n++] = (struct fyai_sandbox_path){ .path = path, .mode = mode, .size_bytes = size_bytes };
		else if (paths[i].mode != mode || paths[i].size_bytes != size_bytes) {
			errno = EINVAL;
			goto err_out;
		} else {
			free(path);
		}
		path = NULL;
	}
	if (reveal_paths(policy, paths, &n))
		goto err_out;
	reveal_mount_sources(policy, paths, &n);
	*pathsp = paths;
	*np = n;
	return 0;
err_out:
	saved = errno;
	free(path);
	fyai_sandbox_tmpfs_free(paths, n);
	errno = saved;
	return -1;
}

/* The `home` of a profile with the placeholders of its `dir` and `copy` expanded. */
static fy_generic expand_home(struct fyai_cfg *cfg, fy_generic home,
			      const char *profile, bool *ok)
{
	fy_generic dir = fy_get(home, "dir", fy_invalid), out;
	char buf[4096], bad[128];
	const char *s;

	if (!fy_is_mapping(home))
		return fy_invalid;
	out = fy_mapping(cfg->gb, "private", fy_get(home, "private", false),
			 "method", fy_get(home, "method", "overlay"),
			 "copy", expand_list(cfg, fy_get(home, "copy", fy_invalid),
					     false, profile, ok),
			 "env", expand_list(cfg, fy_get(home, "env", fy_invalid),
					    false, profile, ok));
	if (fy_is_string(dir)) {
		s = fy_castp(&dir, "");
		if (expand_path(s, buf, sizeof(buf), bad, sizeof(bad))) {
			fyai_cfg_error(cfg, "sandbox profile '%s': unknown placeholder or "
				       "path too long in '%s'", profile, bad);
			*ok = false;
			return out;
		}
		out = fy_assoc(cfg->gb, out, fy_value(cfg->gb, "dir"),
			       fy_value(cfg->gb, buf));
	}
	return out;
}

/*
 * The profile @name before the placeholders are expanded. The profile of the
 * configuration is the one that counts; the built-in one stands in for a name
 * that the configuration lacks. A profile starts from the one that `extends`
 * names, or from nothing. `extends` its own name means the built-in profile.
 */

/* Copy the path of the deny or allow entry @e to @buf; "" when it names none. */
static void layer_path_of(fy_generic e, char *buf, size_t size)
{
	fy_generic pv = fy_is_mapping(e) ? fy_get(e, "path", fy_invalid) : e;

	snprintf(buf, size, "%s", fy_is_string(pv) ? fy_castp(&pv, "") : "");
}

/* True when the paths @a and @b are the same, a trailing slash aside. */
static bool layer_path_same(const char *a, const char *b)
{
	return fyai_path_beneath(a, b) && fyai_path_beneath(b, a);
}

/* @seq without the entries that name @path, and with @beneath those below it. */
static fy_generic layer_paths_without(struct fyai_cfg *cfg, fy_generic seq,
				      const char *path, bool beneath)
{
	fy_generic out = fy_sequence(cfg->gb), e;
	char buf[4096];

	fy_foreach(e, seq) {
		layer_path_of(e, buf, sizeof(buf));
		if (layer_path_same(buf, path) ||
		    (beneath && fyai_path_beneath(buf, path)))
			continue;
		out = fy_append(cfg->gb, out, e);
	}
	return out;
}

static bool layer_port_listed(fy_generic seq, long long port)
{
	fy_generic e;

	fy_foreach(e, seq)
		if (fy_cast(e, 0LL) == port)
			return true;
	return false;
}

/*
 * One port list of a protocol, @cur, after the layer mapping @lp: @only sets
 * it, @add adds to it and @drop removes from it. fy_invalid is an unrestricted
 * list, which adding and dropping leave as it is.
 */
static fy_generic layer_ports(struct fyai_cfg *cfg, fy_generic cur, fy_generic lp,
			      const char *add, const char *drop, const char *only)
{
	fy_generic v = fy_get(lp, only, fy_invalid), out, e;

	if (fy_is_sequence(v))
		cur = v;
	if (!fy_is_sequence(cur))
		return fy_invalid;
	out = fy_sequence(cfg->gb);
	fy_foreach(e, cur)
		out = fy_append(cfg->gb, out, e);
	fy_foreach(e, fy_get(lp, add, fy_invalid))
		if (!layer_port_listed(out, fy_cast(e, 0LL)))
			out = fy_append(cfg->gb, out, e);
	v = fy_get(lp, drop, fy_invalid);
	if (!fy_is_sequence(v))
		return out;
	cur = out;
	out = fy_sequence(cfg->gb);
	fy_foreach(e, cur)
		if (!layer_port_listed(v, fy_cast(e, 0LL)))
			out = fy_append(cfg->gb, out, e);
	return out;
}

/* The `network` mapping @net after that of the layer @lnet. */
static fy_generic layer_network(struct fyai_cfg *cfg, fy_generic net, fy_generic lnet,
				const char *lname, bool *ok)
{
	static const char *const protos[] = { "tcp", "udp" };
	fy_generic bp, lp, conn, bind, proto;
	size_t i;

	if (!fy_is_mapping(net))
		net = fy_mapping(cfg->gb);
	for (i = 0; i < 2; i++) {
		lp = fy_get(lnet, protos[i], fy_invalid);
		if (!fy_is_mapping(lp))
			continue;
		bp = fy_get(net, protos[i], fy_invalid);
		/* A protocol that the mapping names restricts its connects. */
		conn = fy_is_mapping(bp) ? fy_get(bp, "ports", fy_seq_empty) : fy_invalid;
		bind = fy_is_mapping(bp) ? fy_get(bp, "bind_ports", fy_invalid) : fy_invalid;
		conn = layer_ports(cfg, conn, lp, "ports", "drop", "only");
		bind = layer_ports(cfg, bind, lp, "bind_ports", "bind_drop", "bind_only");
		if (!fy_is_sequence(conn)) {
			if (fy_is_sequence(bind)) {
				fyai_cfg_error(cfg, "sandbox layer '%s': %s binds can be restricted "
					       "only where %s connects are; add `only`",
					       lname, protos[i], protos[i]);
				*ok = false;
			}
			continue;
		}
		proto = fy_mapping(cfg->gb, "ports", conn);
		if (fy_is_sequence(bind))
			proto = fy_assoc(cfg->gb, proto, fy_value(cfg->gb, "bind_ports"), bind);
		net = fy_assoc(cfg->gb, net, fy_value(cfg->gb, protos[i]), proto);
	}
	return net;
}

/* True when @mounts holds @m, or a tmpfs of the same target as the tmpfs @m. */
static bool layer_mount_listed(fy_generic mounts, fy_generic m)
{
	fy_generic e;
	bool tmpfs = fy_equal(fy_get(m, "kind", fy_invalid), "tmpfs");

	fy_foreach(e, mounts) {
		if (fy_equal(e, m))
			return true;
		if (tmpfs && fy_equal(fy_get(e, "kind", fy_invalid), "tmpfs") &&
		    fy_equal(fy_get(e, "target", fy_invalid), fy_get(m, "target", fy_invalid)))
			return true;
	}
	return false;
}

/*
 * The composed policy @state after the layer @layer named @lname. A `deny`
 * drops the allows of its path and below; an `allow` lifts a deny of the same
 * path, and a deny of a directory above it stays. A layer adds, drops or sets
 * ports, adds mounts and exposures, and sets `view` and `list_root`.
 */
static fy_generic layer_apply(struct fyai_cfg *cfg, fy_generic state, fy_generic layer,
			      const char *lname, bool *ok)
{
	static const char *const profile_only[] = { "extends", "home", "layers" };
	static const char *const added[] = { "reveal", "env" };
	fy_generic deny = fy_get(state, "deny", fy_seq_empty);
	fy_generic allow = fy_get(state, "allow", fy_seq_empty);
	fy_generic mounts = fy_get(state, "mounts", fy_invalid);
	fy_generic expose = fy_get(state, "expose", fy_seq_empty);
	fy_generic names = fy_get(state, "layers", fy_seq_empty);
	fy_generic e, d, v;
	char path[4096], dpath[4096];
	size_t i;
	bool listed;

	for (i = 0; i < sizeof(profile_only) / sizeof(*profile_only); i++) {
		if (fy_is_valid(fy_get(layer, profile_only[i], fy_invalid))) {
			fyai_cfg_error(cfg, "sandbox layer '%s': `%s` belongs to a profile",
				       lname, profile_only[i]);
			*ok = false;
			return state;
		}
	}
	fy_foreach(e, fy_get(layer, "deny", fy_invalid)) {
		layer_path_of(e, path, sizeof(path));
		allow = layer_paths_without(cfg, allow, path, true);
		deny = layer_paths_without(cfg, deny, path, false);
		deny = fy_append(cfg->gb, deny, e);
	}
	fy_foreach(e, fy_get(layer, "allow", fy_invalid)) {
		layer_path_of(e, path, sizeof(path));
		deny = layer_paths_without(cfg, deny, path, false);
		fy_foreach(d, deny) {
			layer_path_of(d, dpath, sizeof(dpath));
			if (fyai_path_beneath(path, dpath))
				fyai_cfg_warning(cfg, "sandbox layer '%s': '%s' is below the "
						 "denied '%s', which stays denied", lname, path, dpath);
		}
		allow = layer_paths_without(cfg, allow, path, false);
		allow = fy_append(cfg->gb, allow, e);
	}
	v = fy_get(layer, "network", fy_invalid);
	if (fy_is_mapping(v))
		state = fy_assoc(cfg->gb, state, fy_value(cfg->gb, "network"),
				 layer_network(cfg, fy_get(state, "network", fy_invalid), v,
					       lname, ok));
	v = fy_get(layer, "mounts", fy_invalid);
	if (fy_is_sequence(v)) {
		if (!fy_is_sequence(mounts))
			mounts = fy_sequence(cfg->gb);
		fy_foreach(e, v)
			if (!layer_mount_listed(mounts, e))
				mounts = fy_append(cfg->gb, mounts, e);
		state = fy_assoc(cfg->gb, state, fy_value(cfg->gb, "mounts"), mounts);
	}
	fy_foreach(e, fy_get(layer, "expose", fy_invalid)) {
		listed = false;
		fy_foreach(d, expose)
			listed = listed || fy_equal(d, e);
		if (!listed)
			expose = fy_append(cfg->gb, expose, e);
	}
	if (fy_len(expose))
		state = fy_assoc(cfg->gb, state, fy_value(cfg->gb, "expose"), expose);
	for (i = 0; i < sizeof(added) / sizeof(*added); i++) {
		v = fy_get(state, added[i], fy_seq_empty);
		fy_foreach(e, fy_get(layer, added[i], fy_invalid))
			v = fy_append(cfg->gb, v, e);
		if (fy_len(v))
			state = fy_assoc(cfg->gb, state, fy_value(cfg->gb, added[i]), v);
	}
	v = fy_get(layer, "view", fy_invalid);
	if (fy_is_bool(v))
		state = fy_assoc(cfg->gb, state, fy_value(cfg->gb, "view"), v);
	v = fy_get(layer, "list_root", fy_invalid);
	if (fy_is_bool(v))
		state = fy_assoc(cfg->gb, state, fy_value(cfg->gb, "list_root"), v);
	names = fy_append(cfg->gb, names, fy_value(cfg->gb, lname));
	return fy_assoc(cfg->gb,
		fy_assoc(cfg->gb,
			 fy_assoc(cfg->gb, state, fy_value(cfg->gb, "deny"), deny),
			 fy_value(cfg->gb, "allow"), allow),
		fy_value(cfg->gb, "layers"), names);
}

/*
 * @state after the layers that the sequence @list names, in order. A layer is
 * the entry of `sandbox_layers` of the configuration, else the built-in one.
 */
static fy_generic layers_apply(struct fyai_cfg *cfg, fy_generic root, fy_generic sample,
			       fy_generic state, fy_generic list, const char *owner)
{
	fy_generic e, layer;
	const char *lname;
	bool ok = true;

	if (fy_is_valid(list) && !fy_is_sequence(list)) {
		fyai_cfg_error(cfg, "%s: the layers must be a list of names", owner);
		return fy_invalid;
	}
	fy_foreach(e, list) {
		if (!fy_is_string(e)) {
			fyai_cfg_error(cfg, "%s: a layer is named by a string", owner);
			return fy_invalid;
		}
		lname = fy_castp(&e, "");
		layer = fy_get(fy_get(root, "sandbox_layers", fy_invalid), lname, fy_invalid);
		if (!fy_is_mapping(layer))
			layer = fy_get(fy_get(sample, "sandbox_layers", fy_invalid), lname,
				       fy_invalid);
		if (!fy_is_mapping(layer)) {
			fyai_cfg_error(cfg, "%s: sandbox layer '%s' is not defined", owner, lname);
			return fy_invalid;
		}
		state = layer_apply(cfg, state, layer, lname, &ok);
		if (!ok)
			return fy_invalid;
	}
	return state;
}

static fy_generic profile_compose(struct fyai_cfg *cfg, fy_generic root,
				  fy_generic sample, const char *name,
				  int depth, bool builtin_only)
{
	fy_generic builtin = fy_get(sample, "sandbox_profiles", fy_invalid);
	fy_generic user = builtin_only ? fy_invalid :
			  fy_get(fy_get(root, "sandbox_profiles", fy_invalid), name, fy_invalid);
	fy_generic base = fy_mapping(cfg->gb), out;
	fy_generic parent, mounts, own = fy_get(builtin, name, fy_invalid);
	fy_generic legacy = fy_get(root, "sandbox_lockdown", fy_invalid);
	const char *pname;
	char owner[256];

	if (!fy_is_mapping(user))
		user = own;
	if (!fy_is_mapping(user)) {
		fyai_cfg_error(cfg, "sandbox profile '%s' is not defined", name);
		return fy_invalid;
	}
	if (depth >= PROFILE_DEPTH_MAX) {
		fyai_cfg_error(cfg, "sandbox profile '%s': 'extends' is a cycle "
			       "or goes deeper than %d", name, PROFILE_DEPTH_MAX);
		return fy_invalid;
	}
	parent = fy_get(user, "extends", fy_invalid);
	if (fy_is_string(parent)) {
		pname = fy_castp(&parent, "");
		/* `extends` its own name is the built-in profile, with its layers. */
		base = profile_compose(cfg, root, sample, pname, depth + 1,
				       builtin_only || !strcmp(pname, name));
		if (fy_is_invalid(base))
			return fy_invalid;
	}
	/* The layers of the profile, then its own keys, which replace theirs. */
	snprintf(owner, sizeof(owner), "sandbox profile '%s'", name);
	base = layers_apply(cfg, root, sample, base, fy_get(user, "layers", fy_invalid), owner);
	if (fy_is_invalid(base))
		return fy_invalid;
	out = overlay(cfg, base, user);
	/* The legacy key of the lockdown profile, over the profile. */
	if (!strcmp(name, "lockdown") && fy_is_mapping(legacy))
		out = overlay(cfg, out, legacy);
	if (builtin_only || !fy_is_mapping(own) ||
	    fy_is_sequence(fy_get(out, "mounts", fy_invalid)))
		return out;
	/* Old arenas can store built-in profiles without their runtime mounts. */
	mounts = fy_get(profile_compose(cfg, root, sample, name, depth + 1, true),
			"mounts", fy_invalid);
	if (fy_is_sequence(mounts))
		out = fy_assoc(cfg->gb, out, fy_value(cfg->gb, "mounts"), mounts);
	return out;
}

/* One step of a stack: @spec of the layer or profile @name, brought in by @from. */
static fy_generic stack_step(struct fyai_cfg *cfg, fy_generic steps, const char *kind,
			     const char *name, const char *from, fy_generic spec)
{
	fy_generic step;

	step = fy_mapping(cfg->gb, "kind", kind, "name", name, "from", from,
			  "spec", spec);
	return fy_append(cfg->gb, steps, step);
}

static fy_generic stack_layers(struct fyai_cfg *cfg, fy_generic root, fy_generic sample,
			       fy_generic steps, fy_generic list, const char *from)
{
	fy_generic e, layer;
	const char *lname;

	fy_foreach(e, list) {
		lname = fy_castp(&e, "");
		layer = fy_get(fy_get(root, "sandbox_layers", fy_invalid), lname, fy_invalid);
		if (!fy_is_mapping(layer))
			layer = fy_get(fy_get(sample, "sandbox_layers", fy_invalid), lname,
				       fy_invalid);
		steps = stack_step(cfg, steps, "layer", lname, from, layer);
	}
	return steps;
}

/* The steps of profile_compose(), in its order. The caller composed @name before. */
static fy_generic stack_profile(struct fyai_cfg *cfg, fy_generic root, fy_generic sample,
				fy_generic steps, const char *name, bool builtin_only)
{
	static const char *const own_keys[] = { "deny", "allow", "network", "mounts",
		"expose", "reveal", "env", "view", "list_root", "home" };
	fy_generic user = builtin_only ? fy_invalid :
			  fy_get(fy_get(root, "sandbox_profiles", fy_invalid), name, fy_invalid);
	fy_generic parent, legacy = fy_get(root, "sandbox_lockdown", fy_invalid);
	const char *pname;
	size_t i;

	if (!fy_is_mapping(user))
		user = fy_get(fy_get(sample, "sandbox_profiles", fy_invalid), name, fy_invalid);
	parent = fy_get(user, "extends", fy_invalid);
	if (fy_is_string(parent)) {
		pname = fy_castp(&parent, "");
		steps = stack_profile(cfg, root, sample, steps, pname,
				      builtin_only || !strcmp(pname, name));
	}
	steps = stack_layers(cfg, root, sample, steps, fy_get(user, "layers", fy_invalid), name);
	for (i = 0; i < sizeof(own_keys) / sizeof(*own_keys); i++) {
		if (fy_is_valid(fy_get(user, own_keys[i], fy_invalid))) {
			steps = stack_step(cfg, steps, "profile", name, name, user);
			break;
		}
	}
	if (!strcmp(name, "lockdown") && fy_is_mapping(legacy))
		steps = stack_step(cfg, steps, "profile", "sandbox_lockdown", name, legacy);
	return steps;
}

fy_generic fyai_sandbox_profile_stack(struct fyai_cfg *cfg, fy_generic root,
				      const char *name)
{
	fy_generic sample = profile_sample_doc(cfg), steps;

	steps = stack_profile(cfg, root, sample, fy_sequence(cfg->gb), name, false);
	return stack_layers(cfg, root, sample, steps,
			    fy_get(root, "sandbox_layer", fy_invalid), "session");
}

const char *fyai_sandbox_profile_transport(struct fyai_cfg *cfg, fy_generic root,
					   const char *name)
{
	fy_generic steps, step, v;
	const char *level = NULL;

	/* The layers of the session count with no profile too. */
	if (name)
		steps = fyai_sandbox_profile_stack(cfg, root, name);
	else
		steps = stack_layers(cfg, root, profile_sample_doc(cfg), fy_sequence(cfg->gb),
				     fy_get(root, "sandbox_layer", fy_invalid), "session");
	fy_foreach(step, steps) {
		if (!fy_equal(fy_get(step, "kind", fy_invalid), "layer"))
			continue;
		v = fy_get(fy_get(step, "spec", fy_invalid), "transport", fy_invalid);
		if (fy_is_string(v))
			level = fy_gb_intern_string(cfg->gb, fy_castp(&v, ""));
	}
	return level;
}

bool fyai_sandbox_layer_transport_only(struct fyai_cfg *cfg, fy_generic root,
				       const char *name)
{
	fy_generic layer, key, val;
	bool transport = false;

	layer = fy_get(fy_get(root, "sandbox_layers", fy_invalid), name, fy_invalid);
	if (!fy_is_mapping(layer))
		layer = fy_get(fy_get(profile_sample_doc(cfg), "sandbox_layers", fy_invalid),
			       name, fy_invalid);
	if (!fy_is_mapping(layer))
		return false;
	fy_foreach_key_value(key, val, layer) {
		if (fy_equal(key, "transport"))
			transport = true;
		else if (!fy_equal(key, "description"))
			return false;
	}
	return transport;
}

fy_generic fyai_sandbox_profile_policy(struct fyai_cfg *cfg, fy_generic root,
				       const char *name)
{
	fy_generic policy, sample = profile_sample_doc(cfg);
	bool ok = true;
	fy_generic deny, allow, home, out, mounts, e;

	policy = profile_compose(cfg, root, sample, name, 0, false);
	if (fy_is_invalid(policy))
		return fy_invalid;
	/* The layers of the session go over whichever profile it selects. */
	policy = layers_apply(cfg, root, sample, policy,
			      fy_get(root, "sandbox_layer", fy_invalid), "sandbox_layer");
	if (fy_is_invalid(policy))
		return fy_invalid;
	deny = expand_list(cfg, fy_get(policy, "deny", fy_invalid), false, name, &ok);
	allow = expand_list(cfg, fy_get(policy, "allow", fy_invalid), true, name, &ok);
	if (!ok)
		return fy_invalid;
	home = expand_home(cfg, fy_get(policy, "home", fy_invalid), name, &ok);
	if (!ok)
		return fy_invalid;
	out = fy_mapping(cfg->gb, "enabled", true, "deny", deny, "allow", allow,
			 "network", fy_get(policy, "network", fy_invalid),
			 "view", fy_get(policy, "view", false),
			 "list_root", fy_get(policy, "list_root", false));
	if (fy_is_mapping(home))
		out = fy_assoc(cfg->gb, out, fy_value(cfg->gb, "home"), home);
	fy_foreach(e, fy_get(policy, "expose", fy_invalid)) {
		if (!fy_any_equal(e, "userns")) {
			fyai_cfg_error(cfg, "sandbox profile '%s': unknown exposure '%s'", name,
				       fy_str(e) ? fy_str(e) : "?");
			return fy_invalid;
		}
	}
	if (fy_is_sequence(fy_get(policy, "expose", fy_invalid)))
		out = fy_assoc(cfg->gb, out, fy_value(cfg->gb, "expose"),
			       fy_get(policy, "expose", fy_invalid));
	e = fy_get(policy, "reveal", fy_invalid);
	if (fy_len(e)) {
		e = expand_list(cfg, e, false, name, &ok);
		if (!ok)
			return fy_invalid;
		out = fy_assoc(cfg->gb, out, fy_value(cfg->gb, "reveal"), e);
	}
	e = fy_get(policy, "env", fy_invalid);
	if (fy_len(e))
		out = fy_assoc(cfg->gb, out, fy_value(cfg->gb, "env"), e);
	mounts = expand_mounts(cfg, fy_get(policy, "mounts", fy_invalid), name, &ok);
	if (!ok)
		return fy_invalid;
	if (fy_is_sequence(mounts))
		out = fy_assoc(cfg->gb, out, fy_value(cfg->gb, "mounts"), mounts);
	if (fy_len(fy_get(policy, "layers", fy_seq_empty)))
		out = fy_assoc(cfg->gb, out, fy_value(cfg->gb, "layers"),
			       fy_get(policy, "layers", fy_invalid));
	return out;
}

/* The description of the profile @name, from @user first, else @builtin. */
static const char *profile_desc(fy_generic *d, fy_generic user,
				fy_generic builtin, const char *name)
{
	*d = fy_get(fy_get(user, name, fy_invalid), "description", fy_invalid);
	if (!fy_is_string(*d))
		*d = fy_get(fy_get(builtin, name, fy_invalid), "description",
			    fy_invalid);
	return fy_is_string(*d) ? fy_castp(d, "") : NULL;
}

void fyai_sandbox_profile_names(struct fyai_cfg *cfg, fy_generic root,
				void (*fn)(void *arg, const char *name,
					   const char *desc),
				void *arg)
{
	fy_generic builtin = profile_builtin_doc(cfg);
	fy_generic user = fy_get(root, "sandbox_profiles", fy_invalid);
	fy_generic key, val, d;
	const char *name;

	fn(arg, FYAI_SANDBOX_PROFILE_NONE, "no sandbox: the tools are not confined");
	fy_foreach_key_value(key, val, builtin) {
		name = fy_castp(&key, "");
		fn(arg, name, profile_desc(&d, user, builtin, name));
	}
	fy_foreach_key_value(key, val, user) {
		name = fy_castp(&key, "");
		if (fy_is_mapping(fy_get(builtin, name, fy_invalid)))
			continue;
		fn(arg, name, profile_desc(&d, user, builtin, name));
	}
}

void fyai_sandbox_layer_names(struct fyai_cfg *cfg, fy_generic root,
			      void (*fn)(void *arg, const char *name,
					 const char *desc),
			      void *arg)
{
	fy_generic builtin = fy_get(profile_sample_doc(cfg), "sandbox_layers", fy_invalid);
	fy_generic user = fy_get(root, "sandbox_layers", fy_invalid);
	fy_generic key, val, d;
	const char *name;

	fy_foreach_key_value(key, val, builtin) {
		name = fy_castp(&key, "");
		fn(arg, name, profile_desc(&d, user, builtin, name));
	}
	fy_foreach_key_value(key, val, user) {
		name = fy_castp(&key, "");
		if (fy_is_mapping(fy_get(builtin, name, fy_invalid)))
			continue;
		fn(arg, name, profile_desc(&d, user, builtin, name));
	}
}

bool fyai_sandbox_udp_ports_listed(fy_generic udp)
{
	fy_generic ports = fy_get(udp, "ports", fy_invalid);
	fy_generic bind = fy_get(udp, "bind_ports", fy_invalid);

	return (fy_is_sequence(ports) && !fy_empty(ports)) ||
	       (fy_is_sequence(bind) && !fy_empty(bind));
}

bool fyai_sandbox_udp_open(fy_generic udp)
{
	return fy_is_valid(udp) && !fyai_sandbox_udp_restrictable(-1) &&
	       (fyai_sandbox_udp_ports_listed(udp) || !fyai_sandbox_udp_deniable());
}
