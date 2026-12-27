/* SPDX-License-Identifier: MIT */
#ifndef FYAI_FSVIEW_H
#define FYAI_FSVIEW_H

#include "fyai_manifest.h"
#include "fyai_sandbox.h"
#include "fyai_project.h"
#include <libfyaml/libfyaml-util.h>

/*
 * The view that this process runs in. A process outside every view has
 * arena_fd -1 and NULL strings.
 */
struct fyai_fsview_state {
	/* The arena of an agent runtime in a view, and its /proc/self/fd name. */
	int arena_fd;
	const char *arena;
	/* The project and scratch directories that fyai_fsview_enter() mounted. */
	const char *project;
	const char *scratch;
};

/* Mount point of the backing runtime tree below the scratch directory. */
#define FYAI_FSVIEW_BACKING_NAME ".fyai-view-runtime"

/*
 * Make @fd, a directory of the arena, the arena of an agent runtime in a view:
 * close-on-exec, named /proc/self/fd/@fd, and in a process that is not
 * dumpable, so another process of the view cannot open it through /proc. An
 * *@arena_dir that named the previous descriptor names the new one. The name
 * belongs to @gb.
 */
int fyai_fsview_arena_adopt(struct fyai_fsview_state *state, struct fy_generic_builder *gb,
			    const char **arena_dir, int fd)
	FY_EXPORT;
/* Close the arena descriptor in a process that runs no agent runtime. */
void fyai_fsview_arena_drop(struct fyai_fsview_state *state)
	FY_EXPORT;
/* Keep the arena descriptor across the next execution of this program. */
int fyai_fsview_arena_pass(const struct fyai_fsview_state *state)
	FY_EXPORT;

struct fyai_fsview {
	const char *project;
	/* Physical project directory of a native materialized view; NULL on Linux. */
	const char *execution;
	/* Absolute directory that the child replaces with a private tmpfs. */
	const char *scratch;
	const char *runtime;
	const char *storage;
	const char *arena;
	/* Reference to the borrowed immutable lower manifest, for result capture. */
	fy_generic baseline;
	bool metacopy;
	bool terminal;
	bool verify;
	bool lazy;
	/* Ask the caller to give fyai_fsview_enter() the tmpfs of the profile. */
	bool profile_mounts;
	/*
	 * An agent runtime keeps the arena as a detached mount behind a
	 * descriptor. No projection mounts the arena at a path.
	 */
	bool agent;
	/*
	 * Outside paths that an agent runtime needs with the access of @mode,
	 * where the view would leave them read-only: the sandbox grants of the
	 * model connection that it runs (fyai_grammar_sandbox_grants()). A
	 * path that does not exist is left out.
	 */
	const struct fyai_sandbox_path *grant;
	size_t grant_n;
};

/* The most grants that a view applies; the rest are left out. */
#define FYAI_FSVIEW_GRANT_MAX	8

struct fyai_fsview_mount {
	uint64_t namespace_device;
	uint64_t namespace_inode;
	uint64_t mount_id;
	uint64_t cover_id;
	uint64_t root_inode;
};

/*
 * Resolve the scratch directory: the configured path, else $TMPDIR, else
 * /tmp. The result is absolute and canonical; the caller frees it.
 */
char *fyai_fsview_scratch(const char *configured)
	FY_EXPORT;

/*
 * A view keeps its baseline and its result as manifest files in the manifests
 * directory of the project storage, and holds a reference to each: a mapping
 * with the version, the root, the name of the file and the number of objects.
 */
#define FYAI_FSVIEW_SNAPSHOT_VERSION 3

/* Build a reference in gb. */
fy_generic fyai_fsview_reference(struct fy_generic_builder *gb,
				 const unsigned char root[FYAI_CAS_HASH_SIZE], uint64_t objects,
				 const char *name)
	FY_EXPORT;

/*
 * Open the manifest that a reference names and check that it holds the root
 * of the reference. Return 0, or -1 with errno set.
 */
int fyai_fsview_manifest_open(const char *storage, fy_generic reference,
			      struct fyai_manifest *manifest)
	FY_EXPORT;

/* Publish a manifest and return the name of its file. */
int fyai_fsview_manifest_publish(const char *storage, const struct fyai_manifest *manifest,
				 bool durable, char name[FYAI_MANIFEST_NAME_SIZE])
	FY_EXPORT;

/*
 * Reject a project that the scratch tmpfs or the backing tree would hide, and a
 * scratch directory that the project mount would hide.
 */
bool fyai_fsview_project_usable(const char *project, const char *scratch)
	FY_EXPORT;

/* Probe rootless CAS reads, metadata, and isolated write copy-up. */
int fyai_fsview_metacopy_check(const char *runtime)
	FY_EXPORT;
/* Whether this process may enter the user, mount and PID namespaces of a view. */
bool fyai_fsview_namespace_usable(void)
	FY_EXPORT;

/* Read-only inspection mounts persist in the caller's mount namespace. */
int fyai_fsview_mount(const struct fyai_fsview *view, const char *target,
		      struct fyai_fsview_mount *identity)
	FY_EXPORT;
/* On a busy unmount, identity records any cover already removed. */
int fyai_fsview_unmount(const struct fyai_fsview *view, const char *target,
			struct fyai_fsview_mount *identity)
	FY_EXPORT;

/* Verify borrowed CAS provenance and bytes; error is a caller-owned buffer. */
int fyai_fsview_verify(const struct fyai_fsview *view, char *error, size_t error_size)
	FY_EXPORT;

/*
 * Validate the retained lower, CAS bytes, and latest merged snapshot after
 * reboot.
 */
int fyai_fsview_recover(struct fy_generic_builder *gb, const struct fyai_fsview *view,
			fy_generic expected, char *error, size_t error_size)
	FY_EXPORT;

/*
 * Called only in a prepared tool child. Parent waits for the PID-namespace
 * init. A non-negative @announce_fd is a sequenced-packet socket. The process
 * that runs tool code sends one byte with a pidfd of itself, then waits for the
 * release of the supervisor and returns. The pidfd names the process in every
 * namespace, so a supervisor in an ancestor namespace, and the credential
 * transport, take its PID there. The release can carry one environment variable.
 * Every process closes the descriptor.
 * The @tmpfs_n directories of @tmpfs become private tmpfs mounts.
 * On macOS this prepares the native directory and environment, with no
 * announcement protocol; see fyai_fsview_needs_confine().
 *
 * @state records the view. Its strings belong to @gb. @arena_dir is as for
 * fyai_fsview_arena_adopt().
 */
int fyai_fsview_enter(struct fyai_fsview_state *state, struct fy_generic_builder *gb,
		      const char **arena_dir, const struct fyai_fsview *view,
		      int status_fd, int announce_fd,
		      const struct fyai_sandbox_path *tmpfs, size_t tmpfs_n)
	FY_EXPORT;

/*
 * Supervisor side of @announce_fd. Receive the announcement and return the pidfd
 * of the process in @pidfd, which the caller closes.
 */
int fyai_fsview_init_pidfd(int fd, int *pidfd)
	FY_EXPORT;

/*
 * Release the announced process, with one environment variable for it when @name
 * and @value are given. Not releasing it, and closing @fd, makes it fail.
 */
int fyai_fsview_init_release(int fd, const char *name, const char *value)
	FY_EXPORT;

/*
 * Ingest a frozen upper through a trusted private overlay mount on Linux, or
 * scan the native execution directory on macOS. The caller owns the writer
 * lifetime. The result belongs to gb.
 */
fy_generic fyai_fsview_snapshot(struct fy_generic_builder *gb, const struct fyai_fsview *view,
				char *error, size_t error_size)
	FY_EXPORT;

/*
 * Remove the contents of the runtime tree @fd, a directory of this process, and
 * leave the directory. Only private entries: it never changes the metadata of a
 * shared blob. Returns 0, or -1 with errno set.
 */
int fyai_fsview_runtime_clear(int fd)
	FY_EXPORT;

/*
 * Whether a view can run what the Linux views run: terminal sessions, agents,
 * the transport, a confinement profile and the program itself again. A platform
 * without it runs standalone commands only.
 */
bool fyai_fsview_sessions_supported(void)
	FY_EXPORT;

/*
 * Make the data of a view that the runtime and the storage directories hold
 * durable. Returns 0, or -1 with errno set.
 */
int fyai_fsview_sync_backing(const char *runtime, const char *storage)
	FY_EXPORT;

/*
 * Make a stored view ready to run. A backend that runs the view in a physical
 * directory checks the baseline and makes that directory, or finds it again,
 * and sets spec->execution; *@execution is then the string that spec names, which
 * the caller frees, and *@view, in @gb, records it. A platform that needs
 * nothing does nothing. Returns 0, or -1 with errno set or the cause in @error.
 */
int fyai_fsview_prepare(struct fy_generic_builder *gb, struct fyai_fsview *spec,
			fy_generic *view, char **execution, char *error, size_t error_size)
	FY_EXPORT;

/*
 * Whether the caller must confine the child to the physical directory of the
 * view before it runs untrusted code. The policy of that confinement is of the
 * caller.
 */
bool fyai_fsview_needs_confine(void)
	FY_EXPORT;

#endif
