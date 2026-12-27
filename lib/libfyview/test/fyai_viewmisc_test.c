/*
 * fyai_viewmisc_test.c - copies and links of blobs, ignore records, large
 *                        manifests, applies that make parents, and the capture
 *                        of a Git worktree
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <libfyaml/libfyaml-blake3.h>
#include <libfyaml/libfyaml-generic.h>

#include "fyai_cas.h"
#include "fyai_ignore.h"
#include "fyai_manifest.h"
#include "fyai_project_capture.h"
#include "fyai_scratch.h"
#include "fyai_view_apply.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"
#include "fyai_test_scratch.h"

FYAI_TEST_ENTRY(cas, copy_exact, cas_copy_exact)
FYAI_TEST_ENTRY(cas, link_file, cas_link_file)
FYAI_TEST_ENTRY(ignore, record, ignore_record)
FYAI_TEST_ENTRY(manifest, builder_many, manifest_builder_many)
FYAI_TEST_ENTRY(project, apply_parents, project_apply_parents)
FYAI_TEST_ENTRY(project, capture_worktree, project_capture_worktree)
FYAI_TEST_ENTRY(project, capture_git_refusals, project_capture_git_refusals)
FYAI_TEST_ENTRY(project, capture_ignores, project_capture_ignores)

static struct fy_generic_builder *misc_builder(void)
{
	const struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER,
	};
	struct fy_generic_builder *gb = fy_generic_builder_create(&cfg);

	FYAI_TCHECK(gb);
	return gb;
}

static int misc_dir(const char *tag)
{
	int fd = open(fyai_test_scratch_dir(tag),
		      O_RDONLY | O_DIRECTORY | O_CLOEXEC);

	FYAI_TCHECK(fd >= 0);
	return fd;
}

static int misc_subdir(int at, const char *name)
{
	int fd;

	FYAI_TCHECK(!mkdirat(at, name, 0700) || errno == EEXIST);
	fd = openat(at, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	FYAI_TCHECK(fd >= 0);
	return fd;
}

static void misc_put(int at, const char *name, const char *text)
{
	int fd = openat(at, name, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC,
			0644);

	FYAI_TCHECK(fd >= 0);
	FYAI_TCHECK(write(fd, text, strlen(text)) == (ssize_t)strlen(text));
	close(fd);
}

static bool misc_is(int at, const char *name, const char *text)
{
	char buf[512];
	ssize_t n;
	int fd = openat(at, name, O_RDONLY | O_CLOEXEC);

	if (fd < 0)
		return false;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n < 0)
		return false;
	buf[n] = '\0';
	return !strcmp(buf, text);
}

/* The copy moves exactly the size from the current offsets. */
int cas_copy_exact(void)
{
	int dir = misc_dir("cas-copy"), in, out;
	struct stat st;

	misc_put(dir, "in", "0123456789");
	in = openat(dir, "in", O_RDONLY | O_CLOEXEC);
	out = openat(dir, "out", O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	FYAI_TCHECK(in >= 0 && out >= 0);
	FYAI_TCHECK(lseek(in, 2, SEEK_SET) == 2);
	FYAI_TCHECK(!fyai_cas_copy(in, out, 5));
	FYAI_TCHECK(misc_is(dir, "out", "23456"));
	FYAI_TCHECK(lseek(in, 0, SEEK_CUR) == 7);
	/* A source that ends early is an error, not a short copy. */
	errno = 0;
	FYAI_TCHECK(fyai_cas_copy(in, out, 10) == -1 && errno == EAGAIN);
	FYAI_TCHECK(!fstat(out, &st) && st.st_size == 8);
	FYAI_TCHECK(!fyai_cas_copy(in, out, 0));
	close(in);
	FYAI_TCHECK(fyai_cas_copy(-1, out, 1) == -1 && errno == EBADF);
	close(out);
	close(dir);
	return 0;
}

int cas_link_file(void)
{
	struct fy_blake3_hasher_cfg cfg = { .num_threads = -1 };
	struct fy_blake3_hasher *hasher = fy_blake3_hasher_create(&cfg);
	int dir = misc_dir("cas-link"), store = misc_subdir(dir, "store");
	int source = misc_subdir(dir, "source"), fd;
	struct fyai_cas_blob blob = {};
	struct stat a, b;
	char name[FYAI_CAS_NAME_SIZE];

	FYAI_TCHECK(hasher);
	misc_put(source, "f", "content");
	fd = openat(source, "f", O_RDONLY | O_CLOEXEC);
	FYAI_TCHECK(fd >= 0 && !fyai_cas_hash_file(fd, &blob, hasher));
	close(fd);
	FYAI_TCHECK(blob.size == 7);
	FYAI_TCHECK(!fyai_cas_link(store, source, "f", &blob, hasher));
	/* The object is the inode of the file, and verifies. */
	FYAI_TCHECK(!fyai_cas_name(name, sizeof(name), &blob));
	FYAI_TCHECK(!fstatat(store, name, &a, AT_SYMLINK_NOFOLLOW));
	FYAI_TCHECK(!fstatat(source, "f", &b, 0) && a.st_ino == b.st_ino);
	FYAI_TCHECK(!fyai_cas_verify_hasher(store, &blob, hasher));
	/* An object that exists is checked and kept. */
	FYAI_TCHECK(!fyai_cas_link(store, source, "f", &blob, hasher));
	/* An object that was changed under its name is refused. */
	FYAI_TCHECK(!unlinkat(store, name, 0));
	misc_put(store, name, "CONTENT");
	errno = 0;
	FYAI_TCHECK(fyai_cas_link(store, source, "f", &blob, hasher) == -1 &&
		    errno == EIO);
	FYAI_TCHECK(fyai_cas_link(store, source, "none", &blob, hasher) == -1);
	fy_blake3_hasher_destroy(hasher);
	close(store);
	close(source);
	close(dir);
	return 0;
}

static bool pattern_is(fy_generic record, size_t i, const char *want)
{
	fy_generic value = fy_get_at(fy_get(record, "patterns", fy_invalid), i);

	return !strcmp(fy_castp(&value, ""), want);
}

int ignore_record(void)
{
	struct fy_generic_builder *gb = misc_builder();
	struct fyai_scratch scratch = { 0 };
	struct fyai_ignore_spec spec;
	struct fyai_ignore_scope *scope;
	const char *lines[4];
	char text[4][64];
	fy_generic config, record, paths, item;
	size_t n = 0;

	/* No configuration: gitignore counts, and recordings are left out. */
	record = fyai_ignore_record(gb, fy_invalid, NULL, fy_invalid);
	FYAI_TCHECK(fy_get(record, "gitignore", false));
	FYAI_TCHECK(fy_len(fy_get(record, "patterns", fy_invalid)) == 1);
	FYAI_TCHECK(pattern_is(record, 0, "fyai-record-*.cast"));

	config = fy_mapping(gb,
		"view", fy_mapping(gb, "gitignore", false,
				   "ignore", fy_sequence(gb, "*.o")),
		"display", fy_mapping(gb, "record_file", "logs/r [XXXX].cast"));
	paths = fy_sequence(gb, "/p/a b*", "/p/sub/x", "/other/y", "/p/",
			    "/pq/z");
	record = fyai_ignore_record(gb, config, "/p/", paths);
	FYAI_TCHECK(!fy_get(record, "gitignore", true));
	FYAI_TCHECK(fy_len(fy_get(record, "patterns", fy_invalid)) == 4);
	FYAI_TCHECK(pattern_is(record, 0, "r\\ \\[*\\].cast"));
	FYAI_TCHECK(pattern_is(record, 1, "*.o"));
	FYAI_TCHECK(pattern_is(record, 2, "/a\\ b\\*"));
	FYAI_TCHECK(pattern_is(record, 3, "/sub/x"));

	/* The patterns select what they name, and only that. */
	fy_foreach(item, fy_get(record, "patterns", fy_invalid)) {
		snprintf(text[n], sizeof(text[n]), "%s", fy_castp(&item, ""));
		lines[n] = text[n];
		n++;
	}
	FYAI_TCHECK(!fyai_scratch_open(&scratch));
	scope = fyai_ignore_parse_lines(&scratch, lines, n);
	FYAI_TCHECK(scope);
	FYAI_TCHECK(fyai_ignore_match(NULL, scope, "d/r [0012].cast", false));
	FYAI_TCHECK(!fyai_ignore_match(NULL, scope, "d/r 0012.cast", false));
	FYAI_TCHECK(fyai_ignore_match(NULL, scope, "a b*", false));
	FYAI_TCHECK(!fyai_ignore_match(NULL, scope, "a bc", false));
	FYAI_TCHECK(!fyai_ignore_match(NULL, scope, "d/sub/x", false));
	fyai_scratch_close(&scratch);

	/* A name with no X to fill names no recordings; a bad list is empty. */
	config = fy_mapping(gb, "view", fy_mapping(gb, "ignore", "nope"),
		"display", fy_mapping(gb, "record_file", "one.cast"));
	record = fyai_ignore_record(gb, config, NULL, fy_invalid);
	FYAI_TCHECK(!fy_len(fy_get(record, "patterns", fy_invalid)));

	fyai_ignore_spec_load(&spec, record);
	FYAI_TCHECK(spec.gitignore && !fy_len(spec.patterns));
	record = fy_mapping(gb, "gitignore", false,
			    "patterns", fy_sequence(gb, "x"));
	fyai_ignore_spec_load(&spec, record);
	FYAI_TCHECK(!spec.gitignore && fy_len(spec.patterns) == 1);
	spec.gitignore = true;
	fyai_ignore_spec_load(&spec, fy_invalid);
	FYAI_TCHECK(!spec.gitignore && !fy_len(spec.patterns));
	record = fy_mapping(gb, "patterns", "nope");
	fyai_ignore_spec_load(&spec, record);
	FYAI_TCHECK(!fy_len(spec.patterns));
	fy_generic_builder_destroy(gb);
	return 0;
}

/* More objects than the first tables of the builder hold. */
int manifest_builder_many(void)
{
	struct fyai_scratch scratch = { 0 };
	struct fyai_manifest_builder builder;
	struct fyai_manifest manifest = { 0 };
	struct fyai_mobject object = { .kind = FYAI_PROJECT_FILE,
				       .meta = { .mode = 0644 } }, found;
	const struct fyai_mobject directory = {
		.kind = FYAI_PROJECT_DIRECTORY, .meta = { .mode = 0755 },
	};
	unsigned char digest[FYAI_CAS_HASH_SIZE] = { 0 };
	unsigned char root[FYAI_CAS_HASH_SIZE];
	unsigned int i;

	memset(root, 0xff, sizeof(root));
	FYAI_TCHECK(!fyai_scratch_open(&scratch));
	FYAI_TCHECK(!fyai_manifest_builder_init(&builder, &scratch));
	for (i = 0; i < 2000; i++) {
		digest[0] = i & 0xff;
		digest[1] = i >> 8;
		object.blob.size = i;
		FYAI_TCHECK(!fyai_manifest_builder_add(&builder, digest,
						       &object, NULL));
	}
	FYAI_TCHECK(!fyai_manifest_builder_add(&builder, root, &directory,
					       NULL));
	FYAI_TCHECK(!fyai_manifest_builder_finish(&builder, root, &manifest));
	FYAI_TCHECK(manifest.object_count == 2001);
	for (i = 0; i < 2000; i++) {
		digest[0] = i & 0xff;
		digest[1] = i >> 8;
		FYAI_TCHECK(fyai_manifest_builder_has(&builder, digest));
		FYAI_TCHECK(fyai_manifest_find(&manifest, digest, &found));
		FYAI_TCHECK(found.blob.size == i);
	}
	fyai_manifest_close(&manifest);
	fyai_scratch_close(&scratch);
	return 0;
}

static void misc_capture(struct fyai_project_capture_opts *opts,
			 struct fyai_manifest *manifest)
{
	char error[PATH_MAX] = "";
	int rc;

	rc = fyai_project_capture_manifest(opts, manifest, error,
					   sizeof(error));
	if (rc)
		fprintf(stderr, "capture %s: %s\n", error, strerror(errno));
	FYAI_TCHECK(!rc);
}

/*
 * A file whose directory the host removed gets it back when the result added
 * it; when the baseline had it, the removal of the host stands.
 */
int project_apply_parents(void)
{
	struct fyai_project_capture_opts opts = {
		.baseline_fd = -1, .upper_fd = -1, .workers = 1,
	};
	struct fyai_manifest base = { 0 }, result = { 0 };
	struct fyai_apply_summary summary;
	struct fy_generic_builder *gb = misc_builder();
	int dir = misc_dir("apply-parents"), source = misc_subdir(dir, "source");
	int objects = misc_subdir(dir, "objects"), host, d;
	const char *only[] = { "new/deep/file" };
	struct stat st;
	fy_generic rows;

#ifndef __linux__
	printf("skip: no capture here\n");
	return FYAI_TEST_SKIP;
#endif
	d = misc_subdir(source, "old");
	misc_put(d, "file", "1");
	close(d);
	opts.source_fd = source;
	opts.objects_fd = objects;
	misc_capture(&opts, &base);
	d = misc_subdir(source, "new");
	host = misc_subdir(d, "deep");
	misc_put(host, "file", "2");
	close(host);
	close(d);
	d = misc_subdir(source, "old");
	misc_put(d, "file", "changed");
	misc_put(d, "added", "3");
	close(d);
	misc_capture(&opts, &result);

	host = misc_subdir(dir, "host");
	d = misc_subdir(host, "old");
	misc_put(d, "file", "1");
	close(d);
	/* A dry run makes no parent. */
	FYAI_TCHECK(!fyai_view_apply(gb, host, objects, &base, &result, only, 1,
				     true, &rows, &summary));
	FYAI_TCHECK(summary.applied == 1 && fstatat(host, "new", &st, 0));
	FYAI_TCHECK(!fyai_view_apply(gb, host, objects, &base, &result, only, 1,
				     false, &rows, &summary));
	FYAI_TCHECK(summary.applied == 1 && !summary.skipped);
	FYAI_TCHECK(misc_is(host, "new/deep/file", "2"));
	close(host);

	/* The directory of the baseline is gone from the host. */
	host = misc_subdir(dir, "gone");
	only[0] = "old/added";
	FYAI_TCHECK(!fyai_view_apply(gb, host, objects, &base, &result, only, 1,
				     false, &rows, &summary));
	FYAI_TCHECK(!summary.applied && summary.skipped == 1);
	FYAI_TCHECK(fstatat(host, "old", &st, 0) == -1 && errno == ENOENT);
	close(host);

	/* A file of the host is where a directory has to be. */
	host = misc_subdir(dir, "blocked");
	misc_put(host, "new", "mine");
	only[0] = "new/deep/file";
	FYAI_TCHECK(!fyai_view_apply(gb, host, objects, &base, &result, only, 1,
				     false, &rows, &summary));
	FYAI_TCHECK(!summary.applied);
	FYAI_TCHECK(misc_is(host, "new", "mine"));
	close(host);

	fyai_manifest_close(&base);
	fyai_manifest_close(&result);
	fy_generic_builder_destroy(gb);
	close(objects);
	close(source);
	close(dir);
	return 0;
}

struct misc_tree {
	int dir, source, objects, baseline;
	struct fyai_project_capture_opts opts;
};

static void tree_open(struct misc_tree *t, const char *tag)
{
	t->dir = misc_dir(tag);
	t->source = misc_subdir(t->dir, "source");
	t->objects = misc_subdir(t->dir, "objects");
	t->baseline = misc_subdir(t->dir, "baseline");
	t->opts = (struct fyai_project_capture_opts){
		.baseline_fd = t->baseline, .upper_fd = -1, .workers = 2,
		.source_fd = t->source, .objects_fd = t->objects,
	};
}

static void tree_close(struct misc_tree *t)
{
	close(t->source);
	close(t->objects);
	close(t->baseline);
	close(t->dir);
}

/* The metadata of a worktree at a directory beside the source, named by the file .git. */
static void worktree_make(struct misc_tree *t)
{
	int meta, common, private, d;

	meta = misc_subdir(t->dir, "meta");
	common = misc_subdir(meta, "common");
	d = misc_subdir(common, "objects");
	misc_put(d, "o", "object");
	close(d);
	misc_put(common, "config", "[x]\n\ty = 1\n");
	misc_put(common, "packed-refs", "refs");
	private = misc_subdir(meta, "private");
	misc_put(private, "HEAD", "ref: refs/heads/topic\n");
	misc_put(private, "commondir", "../common\n");
	misc_put(t->source, ".git", "gitdir: ../meta/private\n");
	close(private);
	close(common);
	close(meta);
}

/* A worktree is captured as a repository of its own. */
int project_capture_worktree(void)
{
	struct misc_tree t;
	struct fyai_manifest manifest = { 0 };

#ifndef __linux__
	printf("skip: no capture here\n");
	return FYAI_TEST_SKIP;
#endif
	tree_open(&t, "worktree");
	worktree_make(&t);
	misc_capture(&t.opts, &manifest);
	FYAI_TCHECK(misc_is(t.baseline, ".git/HEAD", "ref: refs/heads/topic\n"));
	FYAI_TCHECK(misc_is(t.baseline, ".git/objects/o", "object"));
	FYAI_TCHECK(misc_is(t.baseline, ".git/packed-refs", "refs"));
	FYAI_TCHECK(misc_is(t.baseline, ".git/config",
			    "[x]\n\ty = 1\n\n\n[core]\n\tbare = false\n"
			    "\tworktree = ..\n"));
	/* The host keeps its file. */
	FYAI_TCHECK(misc_is(t.dir, "meta/common/config", "[x]\n\ty = 1\n"));
	fyai_manifest_close(&manifest);
	tree_close(&t);
	return 0;
}

/* The capture of @t fails with @want and says @text. */
static void refused(struct misc_tree *t, int want, const char *text)
{
	struct fyai_manifest manifest = { 0 };
	char error[PATH_MAX] = "";
	int rc;

	rc = fyai_project_capture_manifest(&t->opts, &manifest, error,
					   sizeof(error));
	if (rc != -1)
		fprintf(stderr, "not refused: %s\n", text);
	FYAI_TCHECK(rc == -1);
	FYAI_TCHECK(!want || errno == want);
	if (!strstr(error, text))
		fprintf(stderr, "said: %s\n", error);
	FYAI_TCHECK(strstr(error, text));
}

int project_capture_git_refusals(void)
{
	struct misc_tree t;
	int git, d;
	struct fyai_manifest manifest;
	struct stat st;

#ifndef __linux__
	printf("skip: no capture here\n");
	return FYAI_TEST_SKIP;
#endif
	tree_open(&t, "git-link");
	FYAI_TCHECK(!symlinkat("elsewhere", t.source, ".git"));
	refused(&t, 0, ".git (cannot resolve");
	tree_close(&t);

	tree_open(&t, "git-text");
	misc_put(t.source, ".git", "not a pointer\n");
	refused(&t, 0, ".git (cannot resolve");
	tree_close(&t);

	tree_open(&t, "git-empty");
	misc_put(t.source, ".git", "");
	refused(&t, 0, ".git (cannot resolve");
	tree_close(&t);

	tree_open(&t, "git-gone");
	misc_put(t.source, ".git", "gitdir: no/such\n");
	refused(&t, 0, ".git (cannot resolve");
	tree_close(&t);

	tree_open(&t, "git-alternates");
	git = misc_subdir(t.source, ".git");
	d = misc_subdir(git, "objects");
	close(d);
	d = misc_subdir(git, "objects/info");
	misc_put(d, "alternates", "/elsewhere\n");
	close(d);
	close(git);
	refused(&t, 0, "alternates");
	tree_close(&t);

	/* A file of the name deeper down is a submodule. */
	tree_open(&t, "git-nested");
	d = misc_subdir(t.source, "sub");
	misc_put(d, ".git", "gitdir: ../x\n");
	close(d);
	refused(&t, 0, "submodules are unsupported");
	tree_close(&t);

	tree_open(&t, "git-config");
	worktree_make(&t);
	FYAI_TCHECK(!unlinkat(t.dir, "meta/common/config", 0));
	d = misc_subdir(t.dir, "meta/common/config");
	close(d);
	refused(&t, 0, "must be a regular file");
	tree_close(&t);

	/* A link of the metadata of a worktree may not leave the project. */
	tree_open(&t, "git-symlink");
	worktree_make(&t);
	d = misc_subdir(t.dir, "meta/common/hooks");
	FYAI_TCHECK(!symlinkat("../../file", d, "inside"));
	close(d);
	{
		memset(&manifest, 0, sizeof(manifest));

		misc_capture(&t.opts, &manifest);
		fyai_manifest_close(&manifest);
		FYAI_TCHECK(!fstatat(t.baseline, ".git/hooks/inside", &st,
				     AT_SYMLINK_NOFOLLOW));
		FYAI_TCHECK(S_ISLNK(st.st_mode));
	}
	tree_close(&t);

	tree_open(&t, "git-leaves");
	worktree_make(&t);
	d = misc_subdir(t.dir, "meta/common/hooks");
	FYAI_TCHECK(!symlinkat("../../../out", d, "leaves"));
	close(d);
	refused(&t, 0, "leaves the project");
	tree_close(&t);
	return 0;
}

/* What the rules of the project ignore is not captured. */
int project_capture_ignores(void)
{
	struct fyai_ignore_spec spec = { .gitignore = true };
	struct fy_generic_builder *gb = misc_builder();
	struct fyai_manifest manifest = { 0 };
	struct misc_tree t;
	struct stat st;
	int git, d;

#ifndef __linux__
	printf("skip: no capture here\n");
	return FYAI_TEST_SKIP;
#endif
	spec.patterns = fy_sequence(gb, "*.cfg");
	tree_open(&t, "ignores");
	git = misc_subdir(t.source, ".git");
	d = misc_subdir(git, "info");
	misc_put(d, "exclude", "excluded\n");
	close(d);
	close(git);
	misc_put(t.source, ".gitignore", "*.o\n!keep.o\n");
	d = misc_subdir(t.source, "sub");
	misc_put(d, ".gitignore", "local\n");
	misc_put(d, "local", "x");
	misc_put(d, "a.o", "x");
	misc_put(d, "kept", "x");
	close(d);
	misc_put(t.source, "keep.o", "x");
	misc_put(t.source, "excluded", "x");
	misc_put(t.source, "x.cfg", "x");
	misc_put(t.source, "local", "x");
	t.opts.ignore = &spec;
	misc_capture(&t.opts, &manifest);
	FYAI_TCHECK(!fstatat(t.baseline, "keep.o", &st, 0));
	FYAI_TCHECK(!fstatat(t.baseline, "local", &st, 0));
	FYAI_TCHECK(!fstatat(t.baseline, "sub/kept", &st, 0));
	FYAI_TCHECK(fstatat(t.baseline, "sub/a.o", &st, 0));
	FYAI_TCHECK(fstatat(t.baseline, "sub/local", &st, 0));
	FYAI_TCHECK(fstatat(t.baseline, "excluded", &st, 0));
	FYAI_TCHECK(fstatat(t.baseline, "x.cfg", &st, 0));
	fyai_manifest_close(&manifest);
	fy_generic_builder_destroy(gb);
	tree_close(&t);
	return 0;
}
