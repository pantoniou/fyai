/* SPDX-License-Identifier: MIT */
#ifndef FYAI_COVER_H
#define FYAI_COVER_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>
#include <libfyaml/libfyaml-util.h>

struct fyai_sandbox_mount;
struct fyai_sandbox_path;

/*
 * How a tool hides the paths that the sandbox denies and the project arena.
 *
 * Landlock cannot deny a path under a directory that it grants whole, and the
 * carve-out that stands in for the denial leaves each directory above the
 * denied path only the right to list. A tool then cannot create an entry in the
 * project root. A cover hides the path in a mount namespace instead, and
 * Landlock gets no denial for it.
 *
 *  USERNS  the tool makes user, mount and PID namespaces itself.
 *  BWRAP   a holder owns the namespaces, and the tool joins them with setns().
 *          The holder is the scope of an exchange (doc/exchange-scope.md): a
 *          process that this process or an ancestor started, either an init
 *          that this program makes where it may make namespaces, or a
 *          bubblewrap process. Ubuntu lets bubblewrap make a user namespace
 *          when it does not let an unconfined program do so.
 *  NONE    no cover: Landlock denies the path, with the cost above.
 */
enum fyai_cover_method {
	FYAI_COVER_NONE,
	FYAI_COVER_USERNS,
	FYAI_COVER_BWRAP,
};

/*
 * What an invocation knows about covers. A process that started a holder owns
 * it: it keeps the write end of the pipe that the holder reads, and the holder
 * ends when that process does. A process that was started by one that owns a
 * holder, by exec or by fork, only uses it.
 */
struct fyai_ns_exit;
struct fyai_cover;

/*
 * The variables that carry a holder into a child program: their names, or the
 * values that this process inherited. The names are those of the caller and
 * live as long as the cover.
 */
struct fyai_cover_vars {
	const char *holder;	/* the process id of the holder */
	const char *paths;	/* the paths that it covers */
	const char *tmpfs;	/* its required tmpfs */
};

/* A new cover with no holder. NULL: no memory. */
struct fyai_cover *fyai_cover_create(void)
	FY_EXPORT;
/* Free @cover; the holder that it owns ends with its pipe. NULL is permitted. */
void fyai_cover_destroy(struct fyai_cover *cover)
	FY_EXPORT;
/* The holder in use, 0 when none. */
pid_t fyai_cover_holder(const struct fyai_cover *cover)
	FY_EXPORT;
/* Whether this process started the holder. */
bool fyai_cover_owner(const struct fyai_cover *cover)
	FY_EXPORT;

/* Who may start the holder of a scope when a tool chooses its cover. */
enum fyai_cover_start {
	FYAI_COVER_JOIN_ONLY,	/* a tool child: use a holder that exists */
	FYAI_COVER_START_SCOPE,	/* the invocation: start a holder for the exchange */
	FYAI_COVER_START_CALL,	/* the tool: its own holder, for one call */
};

/*
 * Set up @cover for a process that has just started. A holder that an ancestor
 * started is in @inherited, the values of the variables @names, which a tool
 * clears later: the caller reads them now.
 */
void fyai_cover_init(struct fyai_cover *cover, const struct fyai_cover_vars *names,
		     const struct fyai_cover_vars *inherited)
	FY_EXPORT;

/* A forked child does not own the holder of its parent: close its copy of the pipe. */
void fyai_cover_abandon(struct fyai_cover *cover)
	FY_EXPORT;

/* End the holder that this process started, and forget the one that it uses. */
void fyai_cover_release(struct fyai_cover *cover)
	FY_EXPORT;

/*
 * Wait until the holders that fyai_cover_release() ended are gone, and with them
 * the mounts of their namespaces. A holder gives its processes a grace time, so
 * this can take that long. A caller removes a mount point only after it.
 */
void fyai_cover_drain(struct fyai_cover *cover)
	FY_EXPORT;

/*
 * Non-blocking reap of exited cover holder processes. Returns true if any
 * released holder is still running and requires a later reap call.
 */
bool fyai_cover_reap(struct fyai_cover *cover)
	FY_EXPORT;

/*
 * Choose the cover for the @n existing @paths. @mode is `sandbox_cover`: auto
 * (USERNS, else BWRAP, else NONE), userns, bwrap or none. A holder that an
 * ancestor started is used before a new one is started. With BWRAP, *@holder is
 * the process id whose namespaces to join with fyai_cover_join().
 */
enum fyai_cover_method fyai_cover_select(struct fyai_cover *cover, const char *mode,
				  const char *const *paths, size_t n, pid_t *holder,
				  enum fyai_cover_start start, const struct fyai_sandbox_path *tmpfs, size_t tmpfs_n)
	FY_EXPORT;

/*
 * The processes that the holder of this process holds, by pid in the namespace
 * of this process: the ones with the PID namespace of the holder. Returns how
 * many it wrote to @pids, at most @max. The holder itself is not one.
 */
size_t fyai_cover_members(const struct fyai_cover *cover, pid_t *pids, size_t max)
	FY_EXPORT;

/* True when the holder of this process covers @path. */
bool fyai_cover_covers(const struct fyai_cover *cover, const char *path)
	FY_EXPORT;

/* Set the time that the init of a new holder gives its processes after SIGTERM. */
void fyai_cover_set_grace(struct fyai_cover *cover, long ms)
	FY_EXPORT;

/*
 * Join the namespaces of @holder, make the @mount_n mounts that it lacks,
 * and drop the capabilities of this process. The
 * call forks: the caller never returns, and ends with the status of the program
 * that returns. Call it from a process that has one thread, before it confines
 * itself. @parent_exit is as for fyai_ns_outer(). Returns 0 in the program, or
 * -1 with errno set before the fork.
 */
int fyai_cover_join(pid_t holder, const struct fyai_sandbox_mount *mount,
		    size_t mount_n, const struct fyai_sandbox_path *tmpfs, size_t tmpfs_n,
		    struct fyai_ns_exit *parent_exit)
	FY_EXPORT;

/*
 * Say whether a cover is possible on this host now, without keeping a holder:
 * @userns for a user namespace of the process, @bwrap for a holder. @bwrap is
 * asked only when @userns is false, and is false otherwise.
 */
void fyai_cover_probe(struct fyai_cover *cover, bool *userns, bool *bwrap)
	FY_EXPORT;

/*
 * True when this host backend can make a cover at all. Elsewhere the sandbox
 * denies the arena itself, and the namespace setup advice does not apply.
 */
bool fyai_cover_supported(void)
	FY_EXPORT;

#endif
