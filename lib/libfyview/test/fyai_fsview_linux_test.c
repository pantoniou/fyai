/*
 * fyai_fsview_linux_test.c - a view from its capture to its result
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
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <libfyaml/libfyaml-generic.h>

#include "fyai_fsview.h"
#include "fyai_manifest.h"
#include "fyai_ns.h"
#include "fyai_project_capture.h"
#include "fyai_test.h"
#include "fyai_test_registry.h"
#include "fyai_test_scratch.h"

FYAI_TEST_ENTRY(fsview, helpers, fsview_helpers)
FYAI_TEST_ENTRY(fsview, arena_descriptor, fsview_arena)
FYAI_TEST_ENTRY(fsview, announce_protocol, fsview_announce)
FYAI_TEST_ENTRY(fsview, enter_and_snapshot, fsview_enter)
FYAI_TEST_ENTRY(fsview, agent_and_grants, fsview_agent)
FYAI_TEST_ENTRY(fsview, terminal, fsview_terminal)
FYAI_TEST_ENTRY(fsview, mount_and_unmount, fsview_mounting)
FYAI_TEST_ENTRY(fsview, damage, fsview_damage)

static struct fy_generic_builder *view_builder(void)
{
	const struct fy_generic_builder_cfg cfg = {
		.flags = FYGBCF_SCOPE_LEADER,
	};
	struct fy_generic_builder *gb = fy_generic_builder_create(&cfg);

	FYAI_TCHECK(gb);
	return gb;
}

/* Run @fn in a child and return its exit status, 128 + signal when killed. */
static int view_run(void (*fn)(void *arg), void *arg)
{
	int status;
	pid_t pid;

	fflush(NULL);
	pid = fork();
	FYAI_TCHECK(pid >= 0);
	if (!pid) {
		fn(arg);
		fflush(NULL);
		fyai_test_coverage_flush();
		_exit(0);
	}
	while (waitpid(pid, &status, 0) < 0)
		FYAI_TCHECK(errno == EINTR);
	return WIFEXITED(status) ? WEXITSTATUS(status) :
				   128 + WTERMSIG(status);
}

static void view_put(const char *dir, const char *name, const char *text)
{
	char path[PATH_MAX];
	int fd;

	fyai_test_path(path, sizeof(path), "%s/%s", dir, name);
	fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	FYAI_TCHECK(fd >= 0);
	FYAI_TCHECK(write(fd, text, strlen(text)) == (ssize_t)strlen(text));
	close(fd);
}

static bool view_is(const char *dir, const char *name, const char *text)
{
	char path[PATH_MAX], buf[256];
	ssize_t n;
	int fd;

	fyai_test_path(path, sizeof(path), "%s/%s", dir, name);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n < 0)
		return false;
	buf[n] = '\0';
	return !strcmp(buf, text);
}

/* 0 when @dir/@name opens with @flags, else the errno. */
static int view_open(const char *dir, const char *name, int flags)
{
	char path[PATH_MAX];
	int fd;

	fyai_test_path(path, sizeof(path), "%s/%s", dir, name);
	fd = open(path, flags | O_CLOEXEC, 0644);
	if (fd < 0)
		return errno;
	close(fd);
	return 0;
}

struct viewbox {
	char base[PATH_MAX], project[PATH_MAX], scratch[PATH_MAX];
	char storage[PATH_MAX], runtime[PATH_MAX], arena[PATH_MAX];
	char outside[PATH_MAX];
	struct fy_generic_builder *gb;
	struct fyai_fsview view;
	fy_generic reference;
};

static void view_mkdir(const char *base, const char *name)
{
	char path[PATH_MAX];

	fyai_test_path(path, sizeof(path), "%s/%s", base, name);
	FYAI_TCHECK(!mkdir(path, 0700));
}

/*
 * A project captured into the storage and the runtime of a view, below the
 * working directory: a view puts its own scratch over /tmp. False when the host
 * cannot run one.
 */
static bool viewbox_open(struct viewbox *b)
{
	struct fyai_project_capture_opts opts = {
		.upper_fd = -1, .workers = 2, .verify = true,
	};
	struct fyai_manifest manifest = { 0 };
	char cwd[PATH_MAX], *made, path[PATH_MAX], name[FYAI_MANIFEST_NAME_SIZE];
	char error[PATH_MAX] = "";
	struct stat st;
	struct timespec times[2] = { { .tv_nsec = UTIME_OMIT } };
	int fd;

#ifndef __linux__
	printf("skip: no views of this kind here\n");
	return false;
#endif
	memset(b, 0, sizeof(*b));
	if (!fyai_fsview_namespace_usable()) {
		printf("skip: no user namespaces\n");
		return false;
	}
	FYAI_TCHECK(getcwd(cwd, sizeof(cwd)));
	if (!strncmp(cwd, "/tmp/", 5) || !strncmp(cwd, "/var/tmp/", 9)) {
		printf("skip: the working directory is below /tmp\n");
		return false;
	}
	fyai_test_path(b->base, sizeof(b->base), "%s/fsv-XXXXXX", cwd);
	made = mkdtemp(b->base);
	FYAI_TCHECK(made);
	FYAI_TCHECK(!fyai_test_scratch_add(b->base));
	view_mkdir(b->base, "project");
	view_mkdir(b->base, "project/sub");
	view_mkdir(b->base, "project/.fyai");
	view_mkdir(b->base, "scratch");
	view_mkdir(b->base, "arena");
	view_mkdir(b->base, "outside");
	view_mkdir(b->base, "storage");
	view_mkdir(b->base, "storage/objects");
	view_mkdir(b->base, "storage/objects/blake3");
	view_mkdir(b->base, "storage/views");
	view_mkdir(b->base, "storage/views/view-test");
	fyai_test_path(b->project, sizeof(b->project), "%s/project", b->base);
	fyai_test_path(b->scratch, sizeof(b->scratch), "%s/scratch", b->base);
	fyai_test_path(b->storage, sizeof(b->storage), "%s/storage", b->base);
	fyai_test_path(b->arena, sizeof(b->arena), "%s/arena", b->base);
	fyai_test_path(b->outside, sizeof(b->outside), "%s/outside", b->base);
	fyai_test_path(b->runtime, sizeof(b->runtime), "%s/views/view-test",
		       b->storage);
	view_mkdir(b->runtime, "baseline");
	view_mkdir(b->runtime, "data");
	view_mkdir(b->runtime, "upper");
	view_mkdir(b->runtime, "work");
	view_mkdir(b->runtime, "cover");
	view_mkdir(b->runtime, "merged");
	view_put(b->project, "file", "one");
	view_put(b->project, "gone", "two");
	view_put(b->project, "sub/kept", "three");
	view_put(b->project, ".fyai/arena", "state");
	view_put(b->arena, "secret", "arena");
	view_put(b->outside, "file", "outside");

	b->gb = view_builder();
	b->view = (struct fyai_fsview){
		.project = b->project, .scratch = b->scratch,
		.runtime = b->runtime, .storage = b->storage,
		.arena = b->arena,
	};
	b->view.metacopy = !fyai_fsview_metacopy_check(b->runtime);
	opts.metacopy = b->view.metacopy;
	opts.source_fd = open(b->project, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	fyai_test_path(path, sizeof(path), "%s/objects/blake3", b->storage);
	opts.objects_fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	fyai_test_path(path, sizeof(path), "%s/baseline", b->runtime);
	opts.baseline_fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	fyai_test_path(path, sizeof(path), "%s/data", b->runtime);
	opts.data_fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	FYAI_TCHECK(opts.source_fd >= 0 && opts.objects_fd >= 0 &&
		    opts.baseline_fd >= 0 && opts.data_fd >= 0);
	if (fyai_project_capture_manifest(&opts, &manifest, error,
					  sizeof(error))) {
		fprintf(stderr, "capture %s: %s\n", error, strerror(errno));
		FYAI_TCHECK(false);
	}
	FYAI_TCHECK(!fyai_fsview_manifest_publish(b->storage, &manifest, true,
						  name));
	b->reference = fyai_fsview_reference(b->gb, manifest.root,
					     manifest.object_total, name);
	FYAI_TCHECK(fy_is_mapping(b->reference));
	b->view.baseline = b->reference;
	/* The upper layer is the root of the view: give it that of the lower. */
	FYAI_TCHECK(!fstat(opts.baseline_fd, &st));
	times[1] = st.st_mtim;
	fyai_test_path(path, sizeof(path), "%s/upper", b->runtime);
	fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	FYAI_TCHECK(fd >= 0 && !fchmod(fd, st.st_mode & 07777) &&
		    !futimens(fd, times));
	close(fd);
	fyai_manifest_close(&manifest);
	close(opts.source_fd);
	close(opts.objects_fd);
	close(opts.baseline_fd);
	close(opts.data_fd);
	return true;
}

/* The runtime tree holds directories that no walk can open: clear it first. */
static void viewbox_close(struct viewbox *b)
{
	int fd = open(b->runtime, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

	FYAI_TCHECK(fd >= 0 && !fyai_fsview_runtime_clear(fd));
	close(fd);
	fy_generic_builder_destroy(b->gb);
}

int fsview_helpers(void)
{
	unsigned char root[FYAI_CAS_HASH_SIZE] = { 0xab };
	struct fy_generic_builder *gb = view_builder();
	struct fyai_manifest manifest = { 0 };
	const char *dir = fyai_test_scratch_dir("fsview-helpers");
	char name[FYAI_MANIFEST_NAME_SIZE], link[PATH_MAX], *got;
	fy_generic ref;
	struct stat st;
	int fd;

	got = fyai_fsview_scratch("/usr/../usr");
	FYAI_TCHECK(got && !strcmp(got, "/usr"));
	free(got);
	FYAI_TCHECK(!setenv("TMPDIR", "/usr/bin/..", 1));
	got = fyai_fsview_scratch(NULL);
	FYAI_TCHECK(got && !strcmp(got, "/usr"));
	free(got);
	FYAI_TCHECK(!unsetenv("TMPDIR"));
	got = fyai_fsview_scratch("");
	FYAI_TCHECK(got && !strcmp(got, "/tmp"));
	free(got);
	errno = 0;
	FYAI_TCHECK(!fyai_fsview_scratch("relative") && errno == EINVAL);
	FYAI_TCHECK(!fyai_fsview_scratch("/no/such/dir") && errno == ENOENT);

	FYAI_TCHECK(fyai_fsview_project_usable("/home/u/p", "/tmp"));
	FYAI_TCHECK(!fyai_fsview_project_usable("/", "/tmp"));
	FYAI_TCHECK(!fyai_fsview_project_usable("/tmp", "/tmp"));
	/* The scratch inside the project would be hidden by its mount. */
	FYAI_TCHECK(!fyai_fsview_project_usable("/home/u/p", "/home/u/p/t"));
	/* A project inside the backing tree would be hidden. */
	FYAI_TCHECK(!fyai_fsview_project_usable(
		"/tmp/" FYAI_FSVIEW_BACKING_NAME "/p", "/tmp"));
	FYAI_TCHECK(fyai_fsview_project_usable("/tmp/p", "/tmp"));

	/* A reference names a version, a file and a root. */
	ref = fyai_fsview_reference(gb, root, 7, "x");
	FYAI_TCHECK(fy_get(ref, "version", 0LL) == FYAI_FSVIEW_SNAPSHOT_VERSION);
	FYAI_TCHECK(fy_get(ref, "objects", 0LL) == 7);
	FYAI_TCHECK(!strncmp(fy_get(ref, "root", ""), "ab00", 4));
	/* A name that is no digest is refused before a file is touched. */
	errno = 0;
	FYAI_TCHECK(fyai_fsview_manifest_open(dir, ref, &manifest) == -1 &&
		    errno == ENOTSUP);
	memset(name, 'a', sizeof(name) - 1);
	name[sizeof(name) - 1] = '\0';
	ref = fyai_fsview_reference(gb, root, 7, name);
	errno = 0;
	FYAI_TCHECK(fyai_fsview_manifest_open(dir, ref, &manifest) == -1 &&
		    errno == ENOENT);
	FYAI_TCHECK(fyai_fsview_manifest_open(dir, fy_invalid, &manifest) == -1 &&
		    errno == ENOTSUP);

	/* The clear keeps the directory and removes no link target. */
	view_put(dir, "kept", "data");
	view_mkdir(dir, "tree");
	view_mkdir(dir, "tree/deep");
	view_put(dir, "tree/deep/f", "data");
	fyai_test_path(link, sizeof(link), "%s/tree/link", dir);
	FYAI_TCHECK(!symlink("../kept", link));
	fyai_test_path(link, sizeof(link), "%s/tree/deep", dir);
	FYAI_TCHECK(!chmod(link, 0));
	fyai_test_path(link, sizeof(link), "%s/tree", dir);
	fd = open(link, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	FYAI_TCHECK(fd >= 0 && !fyai_fsview_runtime_clear(fd));
	close(fd);
	FYAI_TCHECK(!stat(link, &st) && !rmdir(link));
	FYAI_TCHECK(view_is(dir, "kept", "data"));
	FYAI_TCHECK(fyai_fsview_runtime_clear(-1) == -1 && errno == EBADF);

#ifdef __linux__
	FYAI_TCHECK(fyai_fsview_sessions_supported());
	FYAI_TCHECK(!fyai_fsview_needs_confine());
	/* Linux has nothing to prepare. */
	FYAI_TCHECK(!fyai_fsview_prepare(gb, NULL, NULL, NULL, NULL, 0));
	FYAI_TCHECK(fyai_fsview_namespace_usable() == fyai_ns_usable());
	FYAI_TCHECK(!fyai_fsview_sync_backing(dir, dir));
	FYAI_TCHECK(fyai_fsview_sync_backing("/no/such", dir) == -1 &&
		    errno == ENOENT);
#endif
	fy_generic_builder_destroy(gb);
	return 0;
}

int fsview_arena(void)
{
	struct fyai_fsview_state state = { .arena_fd = -1 };
	struct fy_generic_builder *gb = view_builder();
	const char *dir = fyai_test_scratch_dir("fsview-arena");
	const char *arena_dir = "/kept", *first;
	char want[64];
	int fd, other;

#ifndef __linux__
	printf("skip: no arena descriptor here\n");
	return FYAI_TEST_SKIP;
#endif
	/* Nothing to pass or to drop. */
	FYAI_TCHECK(!fyai_fsview_arena_pass(&state));
	fyai_fsview_arena_drop(&state);
	FYAI_TCHECK(fyai_fsview_arena_adopt(&state, gb, &arena_dir, -1) == -1 &&
		    errno == EBADF);
	FYAI_TCHECK(state.arena_fd == -1 && !state.arena);

	fd = open(dir, O_RDONLY | O_DIRECTORY);
	FYAI_TCHECK(fd >= 0);
	FYAI_TCHECK(!fyai_fsview_arena_adopt(&state, gb, &arena_dir, fd));
	fyai_test_path(want, sizeof(want), "/proc/self/fd/%d", fd);
	FYAI_TCHECK(state.arena_fd == fd && !strcmp(state.arena, want));
	FYAI_TCHECK(fcntl(fd, F_GETFD) & FD_CLOEXEC);
	/* A name of another directory stays. */
	FYAI_TCHECK(!strcmp(arena_dir, "/kept"));
	/* One that named the earlier descriptor names the new one. */
	arena_dir = first = state.arena;
	other = open(dir, O_RDONLY | O_DIRECTORY);
	FYAI_TCHECK(other >= 0);
	FYAI_TCHECK(!fyai_fsview_arena_adopt(&state, gb, &arena_dir, other));
	FYAI_TCHECK(strcmp(arena_dir, first) && arena_dir == state.arena);
	close(fd);
	FYAI_TCHECK(!fyai_fsview_arena_pass(&state));
	FYAI_TCHECK(!(fcntl(other, F_GETFD) & FD_CLOEXEC));
	fyai_fsview_arena_drop(&state);
	FYAI_TCHECK(state.arena_fd == -1 && !state.arena);
	FYAI_TCHECK(fcntl(other, F_GETFD) == -1 && errno == EBADF);
	fy_generic_builder_destroy(gb);
	return 0;
}

int fsview_announce(void)
{
	char big[600], got[64];
	int sv[2], pidfd = -1;
	ssize_t n;

#ifndef __linux__
	printf("skip: no announcement here\n");
	return FYAI_TEST_SKIP;
#endif
	FYAI_TCHECK(!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv));
	memset(big, 'v', sizeof(big) - 1);
	big[sizeof(big) - 1] = '\0';
	errno = 0;
	FYAI_TCHECK(fyai_fsview_init_release(sv[0], "N", big) == -1 &&
		    errno == E2BIG);
	FYAI_TCHECK(!fyai_fsview_init_release(sv[0], NULL, NULL));
	n = recv(sv[1], got, sizeof(got), 0);
	FYAI_TCHECK(n == 1 && got[0] == 1);
	FYAI_TCHECK(!fyai_fsview_init_release(sv[0], "NAME", "val"));
	n = recv(sv[1], got, sizeof(got), 0);
	FYAI_TCHECK(n == 10 && !memcmp(got, "\1NAME\0val\0", 10));
	/* A message with no descriptor is not an announcement. */
	FYAI_TCHECK(send(sv[1], "x", 1, 0) == 1);
	FYAI_TCHECK(fyai_fsview_init_pidfd(sv[0], &pidfd) == -1 &&
		    errno == EPROTO);
	close(sv[1]);
	FYAI_TCHECK(fyai_fsview_init_pidfd(sv[0], &pidfd) == -1 &&
		    errno == ECONNRESET);
	FYAI_TCHECK(fyai_fsview_init_release(sv[0], NULL, NULL) == -1);
	FYAI_TCHECK(pidfd == -1);
	close(sv[0]);
	FYAI_TCHECK(fyai_fsview_init_pidfd(-1, &pidfd) == -1 && errno == EBADF);
	return 0;
}

struct enter_box {
	struct viewbox *b;
	int announce[2];
};

/* The program of a view: what it sees and what it may change. */
static void child_view(void *arg)
{
	struct enter_box *e = arg;
	struct viewbox *b = e->b;
	struct fyai_fsview_state state = { .arena_fd = -1 };
	const char *arena_dir = b->arena;
	char cwd[PATH_MAX], path[PATH_MAX];
	const char *env;
	int rc;

	rc = fyai_fsview_enter(&state, b->gb, &arena_dir, &b->view, -1,
			       e->announce[1], NULL, 0);
	if (rc) {
		perror("enter");
		_exit(2);
	}
	/* The release carried this. */
	env = getenv("FYT_RELEASE");
	FYAI_TCHECK(env && !strcmp(env, "yes"));
	FYAI_TCHECK(!strcmp(state.project, b->project));
	FYAI_TCHECK(!strcmp(state.scratch, b->scratch));
	FYAI_TCHECK(state.arena_fd == -1);
	FYAI_TCHECK(getcwd(cwd, sizeof(cwd)) && !strcmp(cwd, b->project));
	/* A PID namespace: the program is one of the first of it. */
	FYAI_TCHECK(getpid() < 10);
	FYAI_TCHECK(view_is(b->project, "file", "one"));
	FYAI_TCHECK(view_is(b->project, "sub/kept", "three"));
	/* The arena of the project and the files of the storage are not there. */
	FYAI_TCHECK(view_open(b->project, ".fyai/arena", O_RDONLY) == ENOENT);
	FYAI_TCHECK(view_open(b->arena, "secret", O_RDONLY) == EACCES);
	FYAI_TCHECK(view_open(b->storage, "views/view-test/baseline/file",
			      O_RDONLY) == EACCES);
	FYAI_TCHECK(view_open(b->storage, "made", O_WRONLY | O_CREAT));
	/* Outside is read-only. */
	FYAI_TCHECK(view_is(b->outside, "file", "outside"));
	FYAI_TCHECK(view_open(b->outside, "new", O_WRONLY | O_CREAT));
	FYAI_TCHECK(!view_open(b->scratch, "tmp", O_WRONLY | O_CREAT));
	view_put(b->project, "file", "changed");
	view_put(b->project, "added", "new");
	fyai_test_path(path, sizeof(path), "%s/gone", b->project);
	FYAI_TCHECK(!unlink(path));
	_exit(6);
}

/* Enter the view of @b as a supervisor does, and return the status. */
static int enter_supervised(struct viewbox *b)
{
	struct enter_box e = { .b = b };
	int status, pidfd = -1;
	pid_t pid;

	FYAI_TCHECK(!socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0,
				e.announce));
	fflush(NULL);
	pid = fork();
	FYAI_TCHECK(pid >= 0);
	if (!pid) {
		close(e.announce[0]);
		child_view(&e);
		_exit(3);
	}
	close(e.announce[1]);
	if (!fyai_fsview_init_pidfd(e.announce[0], &pidfd)) {
		FYAI_TCHECK(pidfd >= 0);
		FYAI_TCHECK(!fyai_fsview_init_release(e.announce[0],
						      "FYT_RELEASE", "yes"));
		close(pidfd);
	}
	close(e.announce[0]);
	FYAI_TCHECK(waitpid(pid, &status, 0) == pid);
	return WIFEXITED(status) ? WEXITSTATUS(status) :
				   128 + WTERMSIG(status);
}

static bool diff_has(fy_generic rows, const char *path, const char *status)
{
	fy_generic row;

	fy_foreach(row, rows)
		if (!strcmp(fy_get(row, "path", ""), path) &&
		    !strcmp(fy_get(row, "status", ""), status))
			return true;
	return false;
}

int fsview_enter(void)
{
	struct viewbox b;
	struct fyai_manifest base = { 0 }, result = { 0 };
	char error[PATH_MAX] = "";
	fy_generic snapshot, rows;

	if (!viewbox_open(&b))
		return FYAI_TEST_SKIP;
	FYAI_TCHECK(!fyai_fsview_verify(&b.view, error, sizeof(error)));
	FYAI_TCHECK(enter_supervised(&b) == 6);
	/* The host is as it was. */
	FYAI_TCHECK(view_is(b.project, "file", "one"));
	FYAI_TCHECK(view_is(b.project, "gone", "two"));
	FYAI_TCHECK(view_open(b.project, "added", O_RDONLY) == ENOENT);
	FYAI_TCHECK(view_is(b.project, ".fyai/arena", "state"));

	b.view.verify = true;
	snapshot = fyai_fsview_snapshot(b.gb, &b.view, error, sizeof(error));
	if (!fy_is_mapping(snapshot))
		fprintf(stderr, "snapshot %s: %s\n", error, strerror(errno));
	FYAI_TCHECK(fy_is_mapping(snapshot));
	FYAI_TCHECK(!fyai_fsview_manifest_open(b.storage, b.reference, &base));
	FYAI_TCHECK(!fyai_fsview_manifest_open(b.storage, snapshot, &result));
	FYAI_TCHECK(!fyai_manifest_equal(&base, &result));
	rows = fyai_manifest_diff(b.gb, &base, &result);
	/* The root has the new timestamp of its changed entries. */
	FYAI_TCHECK(fy_len(rows) == 4);
	FYAI_TCHECK(diff_has(rows, ".", "modified"));
	FYAI_TCHECK(diff_has(rows, "file", "modified"));
	FYAI_TCHECK(diff_has(rows, "added", "added"));
	FYAI_TCHECK(diff_has(rows, "gone", "deleted"));

	/* After a reboot the retained result is checked. */
	FYAI_TCHECK(!fyai_fsview_recover(b.gb, &b.view, snapshot, error,
					 sizeof(error)));
	errno = 0;
	FYAI_TCHECK(fyai_fsview_recover(b.gb, &b.view, b.reference, error,
					sizeof(error)) == -1 && errno == EIO);
	/* A second view of the same runtime continues where the first ended. */
	b.view.lazy = true;
	b.view.verify = false;
	snapshot = fyai_fsview_snapshot(b.gb, &b.view, error, sizeof(error));
	FYAI_TCHECK(fy_is_mapping(snapshot));
	fyai_manifest_close(&result);
	fyai_manifest_close(&base);
	viewbox_close(&b);
	return 0;
}

/* The runtime of an agent: the arena by a descriptor, and its grants. */
static void child_agent(void *arg)
{
	struct viewbox *b = arg;
	struct fyai_fsview_state state = { .arena_fd = -1 };
	const char *arena_dir = b->arena, *before;
	char counts[PATH_MAX + 16], cwd[PATH_MAX], covered[PATH_MAX];
	char rw[PATH_MAX], ro[PATH_MAX], gone[PATH_MAX];
	struct fyai_sandbox_path grants[] = {
		{ .path = rw, .mode = FYAI_SB_RW },
		{ .path = ro, .mode = FYAI_SB_RO },
		{ .path = gone, .mode = FYAI_SB_RW },
		/* The counts of a coverage build. */
		{ .path = counts, .mode = FYAI_SB_RW },
		/* What the view controls is never granted. */
		{ .path = b->storage, .mode = FYAI_SB_RW },
		{ .path = "relative", .mode = FYAI_SB_RW },
	};
	const struct fyai_sandbox_path tmpfs = {
		.path = covered, .mode = FYAI_SB_RW,
	};

	FYAI_TCHECK(getcwd(cwd, sizeof(cwd)));
	fyai_test_path(counts, sizeof(counts), "%s/CMakeFiles", cwd);
	fyai_test_path(rw, sizeof(rw), "%s/rw", b->outside);
	fyai_test_path(ro, sizeof(ro), "%s/ro", b->outside);
	fyai_test_path(gone, sizeof(gone), "%s/gone", b->outside);
	fyai_test_path(covered, sizeof(covered), "%s/covered", b->outside);
	b->view.agent = true;
	b->view.grant = grants;
	b->view.grant_n = 6;
	before = arena_dir;
	if (fyai_fsview_enter(&state, b->gb, &arena_dir, &b->view, -1, -1,
			      &tmpfs, 1)) {
		perror("enter agent");
		_exit(2);
	}
	FYAI_TCHECK(state.arena_fd >= 0 && state.arena);
	/* The caller named no earlier descriptor. */
	FYAI_TCHECK(arena_dir == before);
	FYAI_TCHECK(view_is(state.arena, "secret", "arena"));
	FYAI_TCHECK(!view_open(state.arena, "new", O_WRONLY | O_CREAT));
	/* At its path the arena is covered. */
	FYAI_TCHECK(view_open(b->arena, "secret", O_RDONLY));
	FYAI_TCHECK(!view_open(rw, "made", O_WRONLY | O_CREAT));
	FYAI_TCHECK(view_is(ro, "file", "ro"));
	FYAI_TCHECK(view_open(ro, "made", O_WRONLY | O_CREAT));
	FYAI_TCHECK(view_open(b->storage, "made", O_WRONLY | O_CREAT));
	FYAI_TCHECK(view_open(covered, "old", O_RDONLY) == ENOENT);
	FYAI_TCHECK(!view_open(covered, "new", O_WRONLY | O_CREAT));
	fyai_test_coverage_flush();
	_exit(0);
}

int fsview_agent(void)
{
	struct viewbox b;
	char error[PATH_MAX] = "";
	fy_generic snapshot;

	if (!viewbox_open(&b))
		return FYAI_TEST_SKIP;
	view_mkdir(b.outside, "rw");
	view_mkdir(b.outside, "ro");
	view_mkdir(b.outside, "covered");
	view_put(b.outside, "ro/file", "ro");
	view_put(b.outside, "covered/old", "old");
	FYAI_TCHECK(!view_run(child_agent, &b));
	/* A grant is the host directory; the tmpfs and the arena are too. */
	FYAI_TCHECK(!view_open(b.outside, "rw/made", O_RDONLY));
	FYAI_TCHECK(!view_open(b.arena, "new", O_RDONLY));
	FYAI_TCHECK(view_open(b.outside, "covered/new", O_RDONLY) == ENOENT);
	/* The view changed no file of the project. */
	snapshot = fyai_fsview_snapshot(b.gb, &b.view, error, sizeof(error));
	FYAI_TCHECK(fy_is_mapping(snapshot));
	FYAI_TCHECK(!strcmp(fy_get(snapshot, "root", ""),
			    fy_get(b.reference, "root", "x")));
	viewbox_close(&b);
	return 0;
}

/* A terminal view takes the foreground of the terminal. */
static void child_terminal(void *arg)
{
	struct viewbox *b = arg;
	struct fyai_fsview_state state = { .arena_fd = -1 };
	const char *arena_dir = b->arena;
	const char *name;
	int master, slave;

	FYAI_TCHECK(setsid() >= 0);
	master = posix_openpt(O_RDWR | O_NOCTTY);
	FYAI_TCHECK(master >= 0 && !grantpt(master) && !unlockpt(master));
	name = ptsname(master);
	FYAI_TCHECK(name);
	slave = open(name, O_RDWR);
	FYAI_TCHECK(slave >= 0 && dup2(slave, STDIN_FILENO) == STDIN_FILENO);
	FYAI_TCHECK(tcgetpgrp(STDIN_FILENO) == getpgrp());
	b->view.terminal = true;
	if (fyai_fsview_enter(&state, b->gb, &arena_dir, &b->view, -1, -1,
			      NULL, 0)) {
		perror("enter terminal");
		_exit(2);
	}
	FYAI_TCHECK(tcgetpgrp(STDIN_FILENO) == getpgrp());
	_exit(0);
}

int fsview_terminal(void)
{
	struct viewbox b;

	if (!viewbox_open(&b))
		return FYAI_TEST_SKIP;
	FYAI_TCHECK(!view_run(child_terminal, &b));
	viewbox_close(&b);
	return 0;
}

static void child_mounted(void *arg)
{
	struct viewbox *b = arg;
	struct fyai_fsview_mount id = { 0 }, wrong;
	char target[PATH_MAX], cwd[PATH_MAX], now[PATH_MAX];
	int rc;

	fyai_test_path(target, sizeof(target), "%s/target", b->outside);
	FYAI_TCHECK(getcwd(cwd, sizeof(cwd)));
	FYAI_TCHECK(!fyai_ns_unshare(false));
	rc = fyai_fsview_mount(&b->view, target, &id);
	if (rc)
		perror("mount");
	FYAI_TCHECK(!rc);
	FYAI_TCHECK(getcwd(now, sizeof(now)) && !strcmp(now, cwd));
	FYAI_TCHECK(id.mount_id && id.root_inode && id.namespace_inode);
	FYAI_TCHECK(view_is(target, "file", "one"));
	FYAI_TCHECK(view_open(target, "new", O_WRONLY | O_CREAT) == EROFS);
	/* The empty .fyai of the baseline has a cover of its own. */
	FYAI_TCHECK(id.cover_id && id.cover_id != id.mount_id);
	FYAI_TCHECK(view_open(target, ".fyai/new", O_WRONLY | O_CREAT) == EROFS);
	wrong = id;
	wrong.mount_id++;
	errno = 0;
	FYAI_TCHECK(fyai_fsview_unmount(&b->view, target, &wrong) == -1 &&
		    errno == ESTALE);
	/* Busy: a descriptor inside holds the mount. */
	rc = open(target, O_RDONLY | O_DIRECTORY);
	FYAI_TCHECK(rc >= 0);
	errno = 0;
	FYAI_TCHECK(fyai_fsview_unmount(&b->view, target, &id) == -1 &&
		    errno == EBUSY);
	close(rc);
	FYAI_TCHECK(!fyai_fsview_unmount(&b->view, target, &id));
	FYAI_TCHECK(view_open(target, "file", O_RDONLY) == ENOENT);
	FYAI_TCHECK(fyai_fsview_unmount(&b->view, "/no/such", &id) == -1 &&
		    errno == ENOENT);
	FYAI_TCHECK(fyai_fsview_mount(&b->view, "/no/such", &id) == -1 &&
		    errno == ENOENT);
}

int fsview_mounting(void)
{
	struct viewbox b;

	if (!viewbox_open(&b))
		return FYAI_TEST_SKIP;
	view_mkdir(b.outside, "target");
	FYAI_TCHECK(!view_run(child_mounted, &b));
	viewbox_close(&b);
	return 0;
}

int fsview_damage(void)
{
	struct viewbox b;
	char error[PATH_MAX] = "", path[PATH_MAX];
	struct fyai_fsview view;
	fy_generic snapshot;

	if (!viewbox_open(&b))
		return FYAI_TEST_SKIP;
	/* A storage without the manifest, or without the objects. */
	view = b.view;
	view.storage = b.outside;
	FYAI_TCHECK(fyai_fsview_verify(&view, error, sizeof(error)) == -1 &&
		    errno == ENOENT);
	snapshot = fyai_fsview_snapshot(b.gb, &view, error, sizeof(error));
	FYAI_TCHECK(fy_is_invalid(snapshot));
	FYAI_TCHECK(fyai_fsview_recover(b.gb, &view, b.reference, error,
					sizeof(error)) == -1);
	/* A runtime that is not there is reported by the capture child. */
	view = b.view;
	view.runtime = "/no/such/runtime";
	errno = 0;
	snapshot = fyai_fsview_snapshot(b.gb, &view, error, sizeof(error));
	FYAI_TCHECK(fy_is_invalid(snapshot) && errno == ENOENT);
	FYAI_TCHECK(fyai_fsview_recover(b.gb, &view, b.reference, error,
					sizeof(error)) == -1 && errno == ENOENT);
	/* A lower layer that changed is not the baseline. */
	fyai_test_path(path, sizeof(path), "%s/baseline/extra", b.runtime);
	view_put(b.runtime, "baseline/extra", "x");
	errno = 0;
	FYAI_TCHECK(fyai_fsview_recover(b.gb, &b.view, b.reference, error,
					sizeof(error)) == -1 && errno == EIO);
	viewbox_close(&b);
	return 0;
}
