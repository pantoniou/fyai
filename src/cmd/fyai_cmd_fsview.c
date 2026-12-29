/*
 * fyai_cmd_fsview.c - commands of the filesystem views
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 *
 * SPDX-License-Identifier: MIT
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "fyai.h"
#include "fyai_shell_capture.h"
#include "fyai_cmd.h"
#include "fyai_cmd_int.h"

#define FYAI_MODULE FYAIEM_UNKNOWN

#include <errno.h>
#include <poll.h>

#include "fyai_view.h"
#include "fyai_fsview_backend.h"
#include "fyai_stat.h"
#include "fyai_host.h"

#ifndef FYAI_FSVIEW_BACKEND_NONE
#include <ctype.h>
#include <dirent.h>
#include <pthread.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <signal.h>
#include <termios.h>
#include <unistd.h>
#include <time.h>

#include "fyai_branch.h"
#include "fyai_config.h"
#include "fyai_cas.h"
#include "fyai_fsview.h"
#include "fyai_agent.h"
#include "fyai_sandbox.h"
#include "fyai_sandbox_profile.h"
#include "fyai_view_apply.h"
#include "fyai_view_fs.h"
#include "fyai_diff.h"
#include "fyai_display.h"
#include "fyai_event.h"
#include "fyai_project_capture.h"
#include "fyai_storage.h"
#include "fyai_sink.h"
#include "fyai_tools.h"
#include "fyai_transport_boot.h"
#include "fyai_transport_ctl.h"
#include "fyai_transport_sock.h"



static fy_generic view_store(struct fyai_ctx *ctx)
{
	struct fyai_branch branch;

	fyai_branch_decode(ctx->bstate->prev, &branch);
	return fy_is_mapping(branch.store) ? branch.store : fy_map_empty;
}

static fy_generic view_find(struct fyai_ctx *ctx, const char *name)
{
	fy_generic views;

	views = fy_get(view_store(ctx), "views", fy_map_empty);
	return fy_get(views, name, fy_invalid);
}

static int view_save(struct fyai_ctx *ctx, const char *name, fy_generic view)
{
	fy_generic store, views;
	const char *unstored;
	int rc;

	store = view_store(ctx);
	views = fy_get(store, "views", fy_map_empty);
	views = fy_is_valid(view) ? fy_assoc(ctx->arena->gb, views, fy_value(ctx->arena->gb, name), view) :
				    fy_disassoc(ctx->arena->gb, views, fy_value(ctx->arena->gb, name));
	ctx->bstate->store = fy_assoc(ctx->arena->gb, store, "views", views);
	if (!fy_is_valid(ctx->bstate->store)) {
		errno = ENOMEM;
		return -1;
	}
	fyai_branch_op_set(ctx, FYAI_BRANCH_OP_COMMAND, NULL);
	/* View references must be published before a terminal child opens the
	 * branch. */
	unstored = ctx->bstate->session_unstored;
	ctx->bstate->session_unstored = NULL;
	rc = fyai_publish_root(ctx, fy_invalid, fy_invalid, fy_invalid);
	if (rc)
		ctx->bstate->session_unstored = unstored;
	return rc;
}

static fy_generic view_summary(struct fy_generic_builder *gb, const char *name, fy_generic view)
{
	fy_generic baseline, result, summary;

	baseline = fy_get(view, "baseline", fy_invalid);
	result = fy_get(view, "result", baseline);

	summary = fy_mapping(
		gb, "name", fy_value(gb, name), "project", fy_get(view, "project", ""), "baseline",
		fy_get(baseline, "root", ""), "root", fy_get(result, "root", ""), "durability",
		fy_get(view, "durability", "durable"), "synchronized",
		fy_get(view, "synchronized", true), "materialization",
		fy_get(view, "materialization", "copy"), "state", fy_get(view, "state", "ready"));
	if (fy_is_mapping(fy_get(view, "capture", fy_invalid)))
		summary = fy_assoc(gb, summary, "capture", fy_get(view, "capture", fy_invalid));
	if (fy_is_valid(fy_get(view, "mount", fy_invalid)))
		summary = fy_assoc(gb, summary, "mount", fy_get(view, "mount", fy_invalid));
	return summary;
}

static int view_writable(struct fyai_ctx *ctx)
{
	if (ctx->cfg->root_spec || ctx->arena->gb != ctx->arena->durable_gb) {
		fyai_error(ctx, "view: a writable durable arena is required; --root "
				      "and --transient are read-only for views");
		return -1;
	}
	return 0;
}

static char *view_scratch(struct fyai_ctx *ctx)
{
	fy_generic section = fy_get(ctx->cfg->config_doc, "view", fy_invalid);

	return fyai_fsview_scratch(fy_get(section, "scratch_dir", ""));
}

static int view_storage(const char *project, char **storage, char **objects, char **views)
{
	int rc;

	rc = asprintf(storage, "%s/.fyai", project);
	if (rc < 0)
		return -1;
	rc = mkdir_private(*storage);
	if (rc)
		return -1;
	rc = asprintf(objects, "%s/objects", *storage);
	if (rc < 0)
		return -1;
	rc = mkdir_private(*objects);
	if (rc)
		return -1;
	free(*objects);
	*objects = NULL;
	rc = asprintf(objects, "%s/objects/blake3", *storage);
	if (rc < 0)
		return -1;
	rc = mkdir_private(*objects);
	if (rc)
		return -1;
	rc = asprintf(views, "%s/views", *storage);
	if (rc < 0)
		return -1;
	return mkdir_private(*views);
}

static bool view_storage_beneath(const char *project, const char *storage)
{
	size_t length = strlen(project);

	return !strncmp(project, storage, length) && storage[length] == '/' &&
	       strncmp(storage + length + 1, ".fyai/", 6) && strcmp(storage + length + 1, ".fyai");
}

static int view_recover(struct fyai_ctx *ctx, fy_generic *view, const struct fyai_fsview *spec,
			char *error, size_t error_size)
{
	fy_generic expected;
	char boot[37];
	int rc;

	rc = fyai_host_boot_id(boot);
	if (rc)
		return -1;
	if (fy_equal(fy_get(*view, "validated_boot", fy_invalid), boot))
		return 0;
	expected = fy_get(*view, "result", fy_get(*view, "baseline", fy_invalid));
	rc = fyai_fsview_recover(ctx->arena->gb, spec, expected, error, error_size);
	if (rc) {
		if (error && error_size)
			snprintf(error, error_size,
				 "reboot recovery validation failed; view may "
				 "be lost or corrupted; update or recreate it");
		return -1;
	}
	*view = fy_assoc(ctx->arena->gb, *view, "validated_boot", fy_value(ctx->arena->gb, boot));
	if (!fy_is_mapping(*view)) {
		errno = ENOMEM;
		return -1;
	}
	return 0;
}

static int view_initialize_upper(int runtime, int baseline)
{
	struct stat st;
	struct timespec times[2];
	int fd, rc, saved;

	rc = fstat(baseline, &st);
	if (rc)
		return -1;
	fd = openat(runtime, "upper", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return -1;
	times[0] = (struct timespec){ .tv_nsec = UTIME_OMIT };
	times[1] = fyai_st_mtime(&st);
	rc = fchown(fd, st.st_uid, st.st_gid);
	if (!rc)
		rc = fchmod(fd, st.st_mode & 07777);
	if (!rc)
		rc = futimens(fd, times);
	saved = errno;
	close(fd);
	errno = saved;
	return rc;
}

static const char *view_copy_backend(enum fyai_cas_method backend)
{
	switch (backend) {
	case FYAI_CAS_METHOD_REFLINK:
		return "reflink";
	case FYAI_CAS_METHOD_COPY_RANGE:
		return "copy_file_range";
	case FYAI_CAS_METHOD_SENDFILE:
		return "sendfile";
	default:
		return "none";
	}
}

static fy_generic view_capture_statistics(struct fy_generic_builder *gb,
					  const struct fyai_project_capture_stats *stats)
{
	uint64_t total = stats->copies + stats->reflinks + stats->hardlinks + stats->metacopies;
	double unit = total ? 100.0 / total : 0.0;

	return fy_mapping(gb, "elapsed_ms", (long long)stats->elapsed_ms, "files",
			  (long long)stats->files, "directories", (long long)stats->directories,
			  "symlinks", (long long)stats->symlinks, "logical_bytes",
			  (long long)stats->logical_bytes, "copied_bytes",
			  (long long)stats->copied_bytes, "reflinked_bytes",
			  (long long)stats->reflinked_bytes, "borrowed_bytes",
			  (long long)stats->borrowed_bytes, "borrowed_files",
			  (long long)stats->borrowed_files, "workers", (long long)stats->workers,
			  "copy_backend", view_copy_backend(stats->copy_backend), "storage",
			  fy_mapping(gb, "copy",
				     fy_mapping(gb, "files", (long long)stats->copies, "percent",
						stats->copies * unit),
				     "reflink",
				     fy_mapping(gb, "files", (long long)stats->reflinks, "percent",
						stats->reflinks * unit),
				     "hardlink",
				     fy_mapping(gb, "files", (long long)stats->hardlinks, "percent",
						stats->hardlinks * unit),
				     "metacopy",
				     fy_mapping(gb, "files", (long long)stats->metacopies,
						"percent", stats->metacopies * unit)));
}

struct view_capture_progress {
	struct fyai_ctx *ctx;
	const char *name;
	struct fyai_sink_band *band;
	uint64_t last_ms;
	enum fyai_project_capture_phase phase;
	bool shown;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *view_capture_progress_ctx(const struct view_capture_progress *o)
{
	return o->ctx;
}

static void view_capture_progress(void *arg, const struct fyai_project_capture_stats *stats)
{
	static const char *const phases[] = { "scanning",  "capturing",		 "materializing",
					      "verifying", "building manifests", "complete" };
	struct view_capture_progress *progress = arg;
	char title[160], body[320];
	uint64_t total = stats->copies + stats->reflinks + stats->hardlinks + stats->metacopies;
	double unit = total ? 100.0 / total : 0.0;
	int length;

	if (progress->shown && progress->phase == stats->phase &&
	    stats->elapsed_ms - progress->last_ms < 500)
		return;
	progress->shown = true;
	progress->phase = stats->phase;
	progress->last_ms = stats->elapsed_ms;
	snprintf(title, sizeof(title), "view %s: %s", progress->name, phases[stats->phase]);
	if (stats->phase == FYAI_PROJECT_SCAN || stats->phase == FYAI_PROJECT_MANIFEST)
		length = snprintf(body, sizeof(body), "%llu files discovered; %.2f s",
				  (unsigned long long)stats->files, stats->elapsed_ms / 1000.0);
	else
		length = snprintf(
			body, sizeof(body),
			"%llu/%llu files, %.1f%%; %.2f s; materialized: copy "
			"%.1f%%, reflink %.1f%%, hardlink %.1f%%, metacopy "
			"%.1f%%; borrowed Git %llu files; %s",
			(unsigned long long)stats->completed, (unsigned long long)stats->files,
			stats->files ? 100.0 * stats->completed / stats->files : 0.0,
			stats->elapsed_ms / 1000.0, stats->copies * unit, stats->reflinks * unit,
			stats->hardlinks * unit, stats->metacopies * unit,
			(unsigned long long)stats->borrowed_files,
			view_copy_backend(stats->copy_backend));
	if (progress->band)
		fyai_sink_band_paint(progress->band, title, NULL, body, length, NULL);
	else
		fyai_report(view_capture_progress_ctx(progress), "%s: %s\n", title, body);
}


/* The state of one capture of a view, over its attempts. */
struct view_capture {
	const struct fyai_view_request *request;
	struct fyai_ctx *ctx;
	const char *name;
	const char *project;
	const char *durability;
	bool replace;
	fy_generic *record;
	struct fyai_project_capture_stats statistics;
	struct view_capture_progress progress;
	struct fyai_project_capture_opts opts;
	struct fyai_manifest manifest, previous_manifest;
	fy_generic previous, stored_project, stored_runtime;
	char *resolved, *storage, *objects, *views, *runtime, *scratch;
	char error[PATH_MAX], boot[37];
	int root, lock, gc_lock;
	unsigned int attempt;
	bool complete, unstable;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *view_capture_ctx(const struct view_capture *o)
{
	return o->ctx;
}

/*
 * Check the request, and lock the view that is updated. Returns 1 when the
 * request is refused with nothing to release, -1 on a failure.
 */
static int view_capture_prepare(struct view_capture *c)
{
	const struct fyai_view_request *request = c->request;
	struct fyai_ctx *ctx = view_capture_ctx(c);
	const char *name = c->name;
	bool replace = c->replace;
	const char *lockpath;
	int rc;

	if (view_writable(ctx))
		return 1;
	if (!request->progress)
		c->opts.progress = NULL;
	c->previous = view_find(ctx, name);
	if (!c->durability)
		c->durability = replace ?
				     fy_get(c->previous, "durability", "durable") :
				     fy_get(fy_get(ctx->cfg->config_doc, "view", fy_invalid),
					    "durability", "durable");
	rc = fyai_host_boot_id(c->boot);
	if (rc)
		return -1;
	if (!replace && fy_is_valid(c->previous)) {
		fyai_error(ctx, "view '%s' already exists", name);
		return 1;
	}
	if (replace && fy_is_valid(fy_get(c->previous, "mount", fy_invalid))) {
		fyai_error(ctx, "view '%s' is mounted; unmount it before updating", name);
		return 1;
	}
	if (replace) {
		if (!fy_is_mapping(c->previous)) {
			fyai_error(ctx, "view '%s' does not exist", name);
			return 1;
		}
		c->stored_project = fy_get(c->previous, "project", fy_invalid);
		c->stored_runtime = fy_get(c->previous, "runtime", fy_invalid);
		if (!fy_is_string(c->stored_project) ||!fy_is_string(c->stored_runtime)) {
			fyai_error(ctx, "view '%s': invalid stored paths", name);
			return 1;
		}
		c->project = fy_castp(&c->stored_project, "");
		lockpath = fy_sprintfa("%s/lock", fy_castp(&c->stored_runtime, ""));
		c->lock = open(lockpath, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
		if (c->lock < 0)
			return -1;
		rc = flock(c->lock, LOCK_EX | LOCK_NB);
		if (rc)
			return -1;
	}
	return 0;
}

/* Resolve the project and the storage, and hold the collection lock. */
static int view_capture_paths(struct view_capture *c)
{
	struct fyai_ctx *ctx = view_capture_ctx(c);
	int rc;

	c->resolved = realpath(c->project, NULL);
	if (!c->resolved)
		return -1;
	c->scratch = view_scratch(ctx);
	if (!c->scratch)
		return -1;
	if (!fyai_fsview_project_usable(c->resolved, c->scratch)) {
		errno = EINVAL;
		return -1;
	}
	rc = view_storage(c->resolved, &c->storage, &c->objects, &c->views);
	if (rc)
		return -1;
	if (view_storage_beneath(c->resolved, c->storage) ||
	    view_storage_beneath(c->resolved, ctx->cfg->arena_dir)) {
		errno = EINVAL;
		return -1;
	}
	/* The capture and its record in the arena are not collected while it runs. */
	c->gc_lock = fyai_view_storage_lock_shared(c->storage);
	if (c->gc_lock < 0) {
		rc = -1;
		return -1;
	}
	return 0;
}

/* One attempt: 0 when the manifest was captured, 1 to retry, -1 on a failure. */
static int view_capture_attempt(struct view_capture *c)
{
	const struct fyai_view_request *request = c->request;
	struct fyai_ctx *ctx = view_capture_ctx(c);
	const char *name = c->name;
	bool replace = c->replace;
	const char *lockpath;
	const char *const directories[] = {
		"baseline", "data", "upper", "work", "cover", "merged"
	};
	size_t i;
	int rc;

	c->attempt++;
	c->unstable = false;
	c->progress.shown = false;
	rc = asprintf(&c->runtime, "%s/view-XXXXXX", c->views);
	if (rc < 0)
		return -1;
	if (!mkdtemp(c->runtime))
		return -1;
	c->root = open(c->runtime, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (c->root < 0)
		return -1;
	for (i = 0; i < sizeof(directories) / sizeof(directories[0]); i++) {
		rc = mkdirat(c->root, directories[i], 0700);
		if (rc)
			return -1;
	}
	rc = fyai_fsview_metacopy_check(c->runtime);
	if (rc && errno != ENOTSUP)
		return -1;
	c->opts.metacopy = !rc;
	c->opts.data_fd = openat(c->root, "data", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (c->opts.data_fd < 0)
		return -1;
	c->opts.verify = request->verify;
	c->opts.borrow_git = !request->copy_git_objects;
	c->opts.source_fd = open(c->resolved, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	c->opts.objects_fd = open(c->objects, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	c->opts.baseline_fd =
		openat(c->root, "baseline", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (c->opts.source_fd < 0 || c->opts.objects_fd < 0 || c->opts.baseline_fd < 0)
		return -1;
	if (replace && fy_equal(fy_get(c->previous, "validated_boot", fy_invalid), c->boot) &&
	    !c->opts.reuse_baseline && !c->opts.metacopy &&
	    fy_equal(fy_get(c->previous, "materialization", fy_invalid), "copy") &&
	    fy_equal(fy_get(fy_get(c->previous, "baseline", fy_invalid), "version", fy_invalid),
		     (long long)FYAI_FSVIEW_SNAPSHOT_VERSION)) {
		lockpath = fy_sprintfa("%s/baseline",       fy_castp(&c->stored_runtime, ""));
		c->opts.previous_baseline_fd =
			open(lockpath, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (c->opts.previous_baseline_fd < 0)
			return -1;
		c->opts.reuse_baseline = true;
		rc = fyai_fsview_manifest_open(fy_get(c->previous, "storage", ""),
					       fy_get(c->previous, "baseline", fy_invalid),
					       &c->previous_manifest);
		if (rc)
			return -1;
		c->opts.baseline_manifest = &c->previous_manifest;
	}
	if (c->opts.progress && !c->progress.band && fyai_sink_bands_available(ctx->out->sink))
		c->progress.band =
			fyai_sink_band_open(ctx->out->sink, false, "Capturing project view", NULL);
	rc = fyai_project_capture_manifest(&c->opts, &c->manifest, c->error, sizeof(c->error));
	if (rc) {
		c->unstable = errno == EAGAIN;
		if (errno != EAGAIN || c->attempt >= 3)
			return -1;
		if (c->opts.progress) {
			if (c->progress.band)
				fyai_sink_band_paint(c->progress.band,
						     "Project changed during "
						     "capture; retrying",
						     NULL, c->error, strlen(c->error), NULL);
			else
				fyai_report(ctx,
					    "view %s: project changed during "
					    "capture at %s; retrying (%u/3)\n",
					    name, *c->error ? c->error : ".", c->attempt + 1);
		}
		close(c->opts.source_fd);
		close(c->opts.objects_fd);
		close(c->opts.baseline_fd);
		close(c->opts.data_fd);
		c->opts.source_fd = c->opts.objects_fd = c->opts.baseline_fd = c->opts.data_fd = -1;
		rc = fyai_fsview_runtime_clear(c->root);
		if (rc)
			return -1;
		close(c->root);
		c->root = -1;
		rc = rmdir(c->runtime);
		if (rc)
			return -1;
		free(c->runtime);
		c->runtime = NULL;
		return 1;
	}
	return 0;
}

/* Publish the manifest, make the upper layer and save the record. */
static int view_capture_publish(struct view_capture *c)
{
	struct fyai_ctx *ctx = view_capture_ctx(c);
	const char *name = c->name;
	char manifest_name[FYAI_MANIFEST_NAME_SIZE];
	fy_generic snapshot;
	fy_generic *record = c->record;
	int rc;

	rc = fyai_fsview_manifest_publish(c->storage, &c->manifest, !strcmp(c->durability, "durable"),
					  manifest_name);
	if (rc)
		return -1;
	snapshot = fyai_fsview_reference(ctx->arena->gb, c->manifest.root, c->manifest.object_count,
					 manifest_name);
	fyai_manifest_close(&c->manifest);
	rc = view_initialize_upper(c->root, c->opts.baseline_fd);
	if (!rc && !strcmp(c->durability, "durable"))
		rc = fyai_fsview_sync_backing(c->runtime, c->storage);
	if (rc)
		return -1;
	*record = fy_mapping(ctx->arena->gb,
		"version", 1LL,
		"name", fy_value(ctx->arena->gb, name),
		"project", fy_value(ctx->arena->gb, c->resolved),
		"storage", fy_value(ctx->arena->gb, c->storage),
		"runtime", fy_value(ctx->arena->gb, c->runtime),
		"baseline", snapshot,
		"durability", fy_value(ctx->arena->gb, c->durability),
		"synchronized", (bool)!strcmp(c->durability, "durable"),
		"validated_boot", fy_value(ctx->arena->gb, c->boot),
		"state", "ready",
		"materialization", c->opts.metacopy ? "metacopy" : "copy",
		"capture", fy_assoc(ctx->arena->gb, view_capture_statistics(ctx->arena->gb, &c->statistics),
				    "attempts", (long long)c->attempt));
	rc = view_save(ctx, name, *record);
	if (rc)
		return -1;
	return 0;
}

/* Release what the capture holds, and say why it failed. */
static void view_capture_release(struct view_capture *c)
{
	struct fyai_ctx *ctx = view_capture_ctx(c);
	const char *name = c->name;
	int rc, saved;

	saved = errno;
	if (c->progress.band) {
		if (!c->complete)
			fyai_sink_band_paint(c->progress.band, "Project view capture failed", NULL,
					     strerror(saved), strlen(strerror(saved)), NULL);
		fyai_sink_band_commit(c->progress.band);
		fyai_sink_band_destroy(c->progress.band);
	}

	if (!c->complete && c->root >= 0) {
		rc = fyai_fsview_runtime_clear(c->root);
		if (!rc)
			rc = rmdir(c->runtime);
		if (rc)
			fyai_warning(ctx,
				     "view '%s': cannot remove failed runtime "
				     "'%s': %s",
				     name, c->runtime, strerror(errno));
	}

	if (c->opts.reuse_baseline)
		close(c->opts.previous_baseline_fd);
	fyai_manifest_close(&c->manifest);
	fyai_manifest_close(&c->previous_manifest);
	if (c->opts.source_fd >= 0)
		close(c->opts.source_fd);
	if (c->opts.objects_fd >= 0)
		close(c->opts.objects_fd);
	if (c->opts.baseline_fd >= 0)
		close(c->opts.baseline_fd);
	if (c->opts.data_fd >= 0)
		close(c->opts.data_fd);
	if (c->root >= 0)
		close(c->root);
	if (c->lock >= 0)
		close(c->lock);
	if (c->gc_lock >= 0)
		close(c->gc_lock);
	if (!c->complete && c->unstable && saved == EAGAIN)
		fyai_error(ctx,
			   "view '%s': project changed during capture at %s after "
			   "%u attempts; retry when project activity stops",
			   name, *c->error ? c->error : ".", c->attempt);
	else if (!c->complete)
		fyai_error(ctx, "view '%s': cannot capture '%s'%s%s: %s", name, c->project,
			   *c->error ? " at " : "", c->error, fyai_project_strerror(saved));
	free(c->resolved);
	free(c->storage);
	free(c->objects);
	free(c->views);
	free(c->runtime);
	free(c->scratch);
}

int fyai_view_capture(const struct fyai_view_request *request, fy_generic *record)
{
	struct view_capture c = { .request = request,
				  .ctx = fyai_view_request_ctx(request),
				  .name = request->name,
				  .project = request->project,
				  .durability = request->durability,
				  .replace = request->replace,
				  .record = record,
				  .root = -1,
				  .lock = -1,
				  .gc_lock = -1 };
	int rc;

	c.progress = (struct view_capture_progress){ .ctx = c.ctx,
						     .name = c.name };
	c.opts = (struct fyai_project_capture_opts){
		.stats = &c.statistics,
		.progress = view_capture_progress,
		.progress_arg = &c.progress,
		.source_fd = -1,
		.objects_fd = -1,
		.baseline_fd = -1,
		.data_fd = -1,
		.metacopy = true,
		.defer_sync = true };
	rc = view_capture_prepare(&c);
	if (rc > 0)
		return -1;
	if (rc || view_capture_paths(&c))
		goto out;
	do {
		rc = view_capture_attempt(&c);
	} while (rc > 0);
	if (rc || view_capture_publish(&c))
		goto out;
	c.complete = true;
out:
	view_capture_release(&c);
	return c.complete ? 0 : -1;
}

/* A file larger than this is compared by its digest and never read. */
#define VIEW_DIFF_READ_LIMIT ((uint64_t)64 << 20)

struct view_diff_side {
	bool present;
	bool opaque;
	unsigned int mode;
	unsigned char *data;
	size_t length;
	const struct fyai_mobject *object;
};

static void view_diff_side_free(struct view_diff_side *side)
{
	free(side->data);
	memset(side, 0, sizeof(*side));
}

/* Load the bytes of a file or the target of a symlink; a directory is absent. */
static int view_diff_side_load(struct view_diff_side *side, int objects,
			       const struct fyai_mobject *object)
{
	struct stat st;
	size_t done = 0;
	ssize_t n;
	int source;

	memset(side, 0, sizeof(*side));
	side->object = object;
	if (object->kind == FYAI_PROJECT_SYMLINK) {
		side->present = true;
		side->mode = 0120000;
		side->length = object->target_length;
		side->data = malloc(side->length ? side->length : 1);
		if (!side->data)
			return -1;
		memcpy(side->data, object->target, side->length);
		return 0;
	}
	if (object->kind != FYAI_PROJECT_FILE)
		return 0;
	side->present = true;
	side->mode = object->meta.mode & 0111 ? 0100755 : 0100644;
	if (object->blob.size > VIEW_DIFF_READ_LIMIT) {
		side->opaque = true;
		return 0;
	}
	source = fyai_cas_open(objects, &object->blob);
	if (source < 0)
		return -1;
	if (fstat(source, &st) || !S_ISREG(st.st_mode) || (uint64_t)st.st_size != object->blob.size) {
		close(source);
		errno = EIO;
		return -1;
	}
	side->length = (size_t)object->blob.size;
	side->data = malloc(side->length ? side->length : 1);
	if (!side->data) {
		close(source);
		return -1;
	}
	while (done < side->length) {
		n = read(source, side->data + done, side->length - done);
		if (n <= 0) {
			close(source);
			errno = n < 0 ? errno : EIO;
			return -1;
		}
		done += (size_t)n;
	}
	close(source);
	return 0;
}

static bool view_diff_side_same(const struct view_diff_side *a, const struct view_diff_side *b)
{
	if (a->opaque || b->opaque)
		return a->opaque && b->opaque &&
		       !memcmp(a->object->blob.digest, b->object->blob.digest, FYAI_CAS_HASH_SIZE);
	return a->length == b->length && (!a->length || !memcmp(a->data, b->data, a->length));
}

static bool view_diff_side_binary(const struct view_diff_side *side)
{
	size_t probe = side->length < 8000 ? side->length : 8000;

	return side->opaque || (probe && memchr(side->data, '\0', probe));
}

/* Append the diff of one path in the extended git format; a side may be absent. */
static int view_diff_part(struct fyai_buf *out, const char *path,
			  const struct view_diff_side *a, const struct view_diff_side *b)
{
	char line[PATH_MAX * 2 + 64], *text = NULL;
	char aname[PATH_MAX + 8], bname[PATH_MAX + 8];
	int rc = -1;

	snprintf(aname, sizeof(aname), a->present ? "a/%s" : "/dev/null", path);
	snprintf(bname, sizeof(bname), b->present ? "b/%s" : "/dev/null", path);
	if (a->present && b->present && a->mode == b->mode && view_diff_side_same(a, b))
		return 0;
	snprintf(line, sizeof(line), "diff --git a/%s b/%s\n", path, path);
	if (fyai_buf_append(out, line))
		return -1;
	if (!a->present)
		snprintf(line, sizeof(line), "new file mode %06o\n", b->mode);
	else if (!b->present)
		snprintf(line, sizeof(line), "deleted file mode %06o\n", a->mode);
	else if (a->mode != b->mode)
		snprintf(line, sizeof(line), "old mode %06o\nnew mode %06o\n", a->mode, b->mode);
	else
		line[0] = '\0';
	if (fyai_buf_append(out, line))
		return -1;
	if (a->present && b->present && view_diff_side_same(a, b))
		return 0;
	if (view_diff_side_binary(a) || view_diff_side_binary(b)) {
		snprintf(line, sizeof(line), "Binary files %s and %s differ\n", aname, bname);
		return fyai_buf_append(out, line);
	}
	if (fyai_diff_unified(a->data ? (const char *)a->data : "", a->length,
			      b->data ? (const char *)b->data : "", b->length, aname, bname, 3,
			      &text))
		return -1;
	rc = fyai_buf_append(out, text);
	free(text);
	return rc;
}

static int view_diff_path(struct fyai_buf *out, struct fyai_manifest manifests[2],
			  int objects[2], const char *path)
{
	struct view_diff_side side[2] = { { 0 }, { 0 } };
	struct view_diff_side none = { 0 };
	struct fyai_mobject object[2];
	size_t i, length = strlen(path);
	int rc = -1, saved;

	for (i = 0; i < 2; i++) {
		if (!fyai_manifest_lookup(&manifests[i], (const unsigned char *)path, length,
					  &object[i], NULL))
			continue;
		if (view_diff_side_load(&side[i], objects[i], &object[i]))
			goto out;
	}
	if (side[0].present && side[1].present &&
	    (side[0].mode & 0170000) != (side[1].mode & 0170000)) {
		/* A change of type is a removal and an addition, as git writes it. */
		if (view_diff_part(out, path, &side[0], &none) ||
		    view_diff_part(out, path, &none, &side[1]))
			goto out;
	} else if (side[0].present || side[1].present) {
		if (view_diff_part(out, path, &side[0], &side[1]))
			goto out;
	}
	rc = 0;
out:
	saved = errno;
	view_diff_side_free(&side[0]);
	view_diff_side_free(&side[1]);
	errno = saved;
	return rc;
}

static int view_diff_recover(struct fyai_ctx *ctx, const char *name, fy_generic *view)
{
	struct fyai_fsview spec = { 0 };
	char boot[37], error[PATH_MAX] = "";
	const char *lockpath;
	int lock = -1, rc, saved;

	if (fyai_host_boot_id(boot))
		return -1;
	if (fy_equal(fy_get(*view, "validated_boot", fy_invalid), boot))
		return 0;
	spec.project = fy_get(*view, "project", "");
	spec.runtime = fy_get(*view, "runtime", "");
	spec.storage = fy_get(*view, "storage", "");
	spec.baseline = fy_get(*view, "baseline", fy_invalid);
	spec.metacopy = fy_equal(fy_get(*view, "materialization", ""), "metacopy");
	lockpath = fy_sprintfa("%s/lock", spec.runtime);
	lock = open(lockpath, O_RDWR | O_NOFOLLOW | O_CLOEXEC);
	if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB)) {
		rc = -1;
		goto out;
	}
	rc = view_recover(ctx, view, &spec, error, sizeof(error));
	if (!rc && !ctx->cfg->root_spec && ctx->arena->gb == ctx->arena->durable_gb)
		rc = view_save(ctx, name, *view);
out:
	saved = errno;
	if (lock >= 0)
		close(lock);
	if (rc)
		fyai_error(ctx, "view '%s': cannot validate after reboot%s%s: %s", name,
			   *error ? ": " : "", error, strerror(saved));
	return rc ? -1 : 0;
}

#define view_state_error(quiet, ctx, ...) \
	do { \
		if (!(quiet)) \
			fyai_error(ctx, __VA_ARGS__); \
	} while (0)

/* A snapshot that a command compares: a view, or the project state of a reference. */
struct view_state {
	fy_generic reference;
	fy_generic baseline;
	char storage[PATH_MAX];
	/* The directory that the snapshot is of, and that an apply writes. */
	char project[PATH_MAX];
	bool is_view;
};

static int view_state_set(struct fyai_ctx *ctx, struct view_state *state, fy_generic reference,
			  const char *storage, const char *what, bool quiet)
{
	size_t length;

	if (!fy_is_mapping(reference) || fy_str_empty(storage) || strlen(storage) >= PATH_MAX) {
		view_state_error(quiet, ctx, "no project state is recorded at '%s'", what);
		return -1;
	}
	state->reference = reference;
	strcpy(state->storage, storage);
	/* The storage of a project is its .fyai directory. */
	if (!state->project[0]) {
		length = strlen(storage);
		if (length > 6 && !strcmp(storage + length - 6, "/.fyai"))
			snprintf(state->project, sizeof(state->project), "%.*s", (int)(length - 6),
				 storage);
	}
	return 0;
}

/* The oldest entry of the run that holds the head, so the state is that of the turn's end. */
static fy_generic view_entry_of_head(struct fyai_ctx *ctx, struct fyai_branch *b, fy_generic head)
{
	struct fyai_branch cur = *b, next;
	fy_generic found = fy_invalid;

	while (fy_is_valid(cur.entry)) {
		if (cur.head.v == head.v)
			found = cur.entry;
		else if (fy_is_valid(found))
			break;
		if (!fyai_branch_entry_contained(ctx->arena->durable_allocator, cur.prev, 1) ||
		    !fyai_branch_decode(cur.prev, &next))
			break;
		cur = next;
	}
	return found;
}

/*
 * Resolve a name to a snapshot. A view gives its result, and its baseline for
 * the comparison with one name. A reference (BRANCH, BRANCH~N, BRANCH@{N}, HEAD)
 * gives the project state that its ref-log entry recorded, or the nearest earlier
 * entry that recorded one.
 */
static int view_state_find(struct fyai_ctx *ctx, const char *spec, struct view_state *state,
			   bool quiet)
{
	char parsed[256];
	struct fyai_branch b, e;
	fy_generic view, cur, entry;
	const char *name;
	long long n, i;
	int kind;

	memset(state, 0, sizeof(*state));
	view = view_find(ctx, spec);
	if (fy_is_mapping(view)) {
		if (view_diff_recover(ctx, spec, &view))
			return -1;
		state->is_view = true;
		state->baseline = fy_get(view, "baseline", fy_invalid);
		snprintf(state->project, sizeof(state->project), "%s", fy_get(view, "project", ""));
		return view_state_set(ctx, state, fy_get(view, "result", state->baseline),
				      fy_get(view, "storage", ""), spec, quiet);
	}
	kind = fyai_ref_parse(spec, parsed, sizeof(parsed), &n);
	if (kind < 0) {
		view_state_error(quiet, ctx, "'%s' is not a view or a reference; use a view name, <branch>, "
				"<branch>~N or <branch>@{N}", spec);
		return -1;
	}
	name = !strcmp(parsed, "HEAD") ? fyai_ctx_branch(ctx) : parsed;
	if (!fyai_branch_name_ref_valid(name) ||
	    !fyai_branch_lookup(ctx->bstate->branches, name, &b)) {
		view_state_error(quiet, ctx, "'%s' is not a view, and there is no branch '%s'", spec, name);
		return -1;
	}
	entry = b.entry;
	if (kind == '@') {
		for (i = 0; i < n; i++) {
			if (!fyai_branch_entry_contained(ctx->arena->durable_allocator, b.prev, 1) ||
			    !fyai_branch_decode(b.prev, &b)) {
				view_state_error(quiet, ctx, "%s: the ref log has no entry %lld", name, n);
				return -1;
			}
		}
		entry = b.entry;
	} else if (kind == '~') {
		cur = b.head;
		for (i = 0; i < n; i++) {
			if (!fy_is_valid(cur) || fy_is_null(cur)) {
				view_state_error(quiet, ctx, "%s: only %lld turns, cannot go back %lld", name, i, n);
				return -1;
			}
			cur = fy_get(cur, "previous");
		}
		entry = view_entry_of_head(ctx, &b, cur);
		if (!fy_is_valid(entry)) {
			view_state_error(quiet, ctx, "%s: no ref-log entry holds that turn", spec);
			return -1;
		}
	}
	/* An entry that recorded no state is at the state of the entry before it. */
	for (i = 0; fy_is_valid(entry) && i < 4096; i++) {
		if (!fyai_branch_decode(entry, &e))
			break;
		if (fy_is_mapping(e.project))
			return view_state_set(ctx, state, e.project,
					      fy_get(e.project, "storage", ""), spec, quiet);
		if (!fyai_branch_entry_contained(ctx->arena->durable_allocator, e.prev, 1))
			break;
		entry = e.prev;
	}
	view_state_error(quiet, ctx, "no project state is recorded at '%s'; set view/track_project", spec);
	return -1;
}

static int view_state_resolve(struct fyai_ctx *ctx, const char *spec, struct view_state *state)
{
	return view_state_find(ctx, spec, state, false);
}

/*
 * A path argument that names a view is NAME:PATH, as scp names a host. The name is
 * the name of a view, or agent/NAME for the view of a sub-agent. An argument with
 * no valid name before its first colon is a path of the project; "./a:b" keeps a
 * colon in a project path.
 */
static bool view_spec_name_valid(const char *name, size_t length)
{
	size_t i, prefix = sizeof(FYAI_VIEW_AGENT_PREFIX) - 1;

	if (length > prefix && !strncmp(name, FYAI_VIEW_AGENT_PREFIX, prefix)) {
		name += prefix;
		length -= prefix;
	}
	if (!length || !isalnum((unsigned char)name[0]))
		return false;
	for (i = 0; i < length; i++)
		if (!isalnum((unsigned char)name[i]) && name[i] != '_' && name[i] != '.' &&
		    name[i] != '-')
			return false;
	return true;
}

static bool view_spec_split(const char *arg, char *view, size_t size, const char **path)
{
	const char *colon = strchr(arg, ':');
	size_t length;

	if (!colon)
		return false;
	length = (size_t)(colon - arg);
	if (length >= size || !view_spec_name_valid(arg, length))
		return false;
	memcpy(view, arg, length);
	view[length] = '\0';
	*path = colon + 1;
	return true;
}

static char *project_state_root(struct fyai_ctx *ctx);

/*
 * The paths that the project ignores are kept out of what faces the user and the
 * project: a diff, a list of changes and an apply. A view holds the whole project,
 * build artifacts included, because the agent that works in it needs them; the
 * rules apply when its changes are shown or written back. They are the rules of
 * view/ignore, then the .gitignore files of the project on disk, as git reads them.
 * NULL when no rule applies or the project cannot be read.
 */
static struct fyai_ignore_tree *view_ignore_tree(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
						 const char *project, struct fyai_ignore_spec *spec)
{
	struct fyai_ignore_tree *tree;
	int root;

	if (fy_str_empty(project))
		return NULL;
	fyai_ignore_spec_load(spec, fyai_ignore_record(gb, ctx->cfg->config_doc, NULL, fy_invalid));
	/* A view holds the members of a fleet; their changes are theirs, not the project's. */
	spec->projects = true;
	root = open(project, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (root < 0)
		return NULL;
	tree = fyai_ignore_tree_open(spec, root);
	close(root);
	return tree;
}

static bool view_ignore_skip(void *arg, const char *path, bool is_dir)
{
	return fyai_ignore_tree_match(arg, path, is_dir);
}

/* The rows of a list of changes that the project does not ignore. */
static fy_generic view_changes_visible(struct fy_generic_builder *gb, struct fyai_ignore_tree *tree,
				       fy_generic changes)
{
	fy_generic kept, row;
	bool is_dir;

	if (!tree)
		return changes;
	kept = fy_sequence(gb);
	fy_foreach(row, changes) {
		is_dir = fy_equal(fy_get(fy_get(row, "before", fy_invalid), "kind", ""), "directory") ||
			 fy_equal(fy_get(fy_get(row, "after", fy_invalid), "kind", ""), "directory");
		if (!fyai_ignore_tree_match(tree, fy_get(row, "path", ""), is_dir))
			kept = fy_append(gb, kept, row);
	}
	return kept;
}

/*
 * Split NAME[:PATH] into the name of a snapshot and the scope of the path. A name
 * that is a view takes a scope, in the way that the other commands of a view
 * address a file; any other argument, such as a reference, is a name with no
 * scope. The scope is normalized and empty for the whole tree.
 */
static int view_scope_split(struct fyai_ctx *ctx, const char *argument, char *name, size_t size,
			    char *scope, size_t scope_size)
{
	const char *tail;

	*scope = '\0';
	if (!view_spec_split(argument, name, size, &tail)) {
		if (strlen(argument) >= size) {
			fyai_error(ctx, "'%s' is too long", argument);
			return -1;
		}
		strcpy(name, argument);
		return 0;
	}
	if (*tail && !fyai_view_fs_path(tail, scope, scope_size)) {
		fyai_error(ctx, "'%s' is not a path of a view", tail);
		return -1;
	}
	return 0;
}

/* Whether a changed path is the scope or below it; the empty scope is every path. */
static bool view_scope_has(const char *scope, const char *path)
{
	size_t length = strlen(scope);

	return !length || (!strncmp(path, scope, length) && (!path[length] || path[length] == '/'));
}

/* Format the same change rows for the command and model tool. */
static int view_format_diff(struct fy_generic_builder *gb, struct fyai_manifest manifests[2],
			    const char *const stores[2], fy_generic changes, bool stat,
			    struct fyai_buf *listing, const char **error_path)
{
	fy_generic row, before, after, note;
	const char *objects, *path;
	int cas[2] = { -1, -1 }, rc = -1, saved;
	size_t i;

	if (!fy_len(changes))
		return 0;
	if (stat) {
		fy_foreach(row, changes) {
			if (fyai_buf_append(listing, fy_get(row, "status", "")) ||
			    fyai_buf_append(listing, " ") ||
			    fyai_buf_append(listing, fy_get(row, "path", "")) ||
			    fyai_buf_append(listing, "\n"))
				goto out;
		}
		rc = 0;
		goto out;
	}
	for (i = 0; i < 2; i++) {
		objects = fy_sprintfa("%s/objects/blake3", stores[i]);
		cas[i] = open(objects, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (cas[i] < 0)
			goto out;
	}
	fy_foreach(row, changes) {
		path = fy_get(row, "path", "");
		if (!strcmp(path, "."))
			continue;
		*error_path = path;
		if (view_diff_path(listing, manifests, cas, path))
			goto out;
	}
	*error_path = "";
	fy_foreach(row, changes) {
		before = fy_get(row, "before", fy_invalid);
		after = fy_get(row, "after", fy_invalid);
		if (!fy_equal(fy_get(before, "kind", ""), "directory") &&
		    !fy_equal(fy_get(after, "kind", ""), "directory") &&
		    (!fy_is_mapping(before) || !fy_is_mapping(after) ||
		     !fy_equal(fy_get(before, "kind", ""), fy_get(after, "kind", "")) ||
		     !fy_equal(fy_get(before, "digest", fy_null),
			       fy_get(after, "digest", fy_null)) ||
		     !fy_equal(fy_get(before, "target_hex", fy_null),
			       fy_get(after, "target_hex", fy_null))))
			continue;
		*error_path = "formatting metadata";
		note = fy_emit(gb, row,
			       FYOPEF_DISABLE_DIRECTORY | FYOPEF_NO_ENDING_NEWLINE |
				       FYOPEF_MODE_JSON | FYOPEF_STYLE_COMPACT | FYOPEF_WIDTH_INF,
			       NULL);
		if (!fy_is_string(note) || fyai_buf_append(listing, "# metadata ") ||
		    fyai_buf_append(listing, fy_castp(&note, "")) ||
		    fyai_buf_append(listing, "\n")) {
			goto out;
		}
	}
	*error_path = "";
	rc = 0;
out:
	saved = errno;
	for (i = 0; i < 2; i++)
		if (cas[i] >= 0)
			close(cas[i]);
	errno = saved;
	return rc;
}

int fyai_cmd_view_diff(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *given = fyai_cmd_arg_str(call, "name");
	const char *given_other = fyai_cmd_arg_str(call, "other");
	const char *name, *other = NULL;
	char names[2][PATH_MAX], scopes[2][PATH_MAX];
	struct fyai_buf listing = { 0 };
	struct fyai_manifest manifests[2] = { { 0 }, { 0 } };
	struct view_state left = { 0 }, right = { 0 };
	struct fyai_mobject probe;
	struct fyai_ignore_spec ignore;
	struct fyai_ignore_tree *tree;
	char *root;
	fy_generic snapshots[2], changes, row, patch, scoped;
	const char *stores[2], *error_path = "";
	int rc = -1, saved;
	size_t i;

	/* One scope narrows both sides; two that differ name two different things. */
	if (view_scope_split(fyai_cmd_call_ctx(call), given, names[0], sizeof(names[0]), scopes[0], sizeof(scopes[0])) ||
	    (given_other && view_scope_split(fyai_cmd_call_ctx(call), given_other, names[1], sizeof(names[1]),
					     scopes[1], sizeof(scopes[1]))))
		return -1;
	if (!given_other)
		*scopes[1] = '\0';
	if (*scopes[0] && *scopes[1] && strcmp(scopes[0], scopes[1])) {
		fyai_error(fyai_cmd_call_ctx(call), "view diff: the paths '%s' and '%s' differ; name one", scopes[0],
			   scopes[1]);
		return -1;
	}
	if (!*scopes[0])
		strcpy(scopes[0], scopes[1]);
	name = names[0];
	other = given_other ? names[1] : NULL;
	if (view_state_resolve(fyai_cmd_call_ctx(call), name, &left) ||
	    (other && view_state_resolve(fyai_cmd_call_ctx(call), other, &right)))
		return -1;
	if (!other && !left.is_view) {
		/* A reference alone is compared with the head of the branch. */
		if (view_state_resolve(fyai_cmd_call_ctx(call), "HEAD", &right))
			return -1;
	} else if (!other) {
		right = left;
		left.reference = left.baseline;
	}
	snapshots[0] = left.reference;
	snapshots[1] = right.reference;
	stores[0] = left.storage;
	stores[1] = right.storage;
	if (fyai_fsview_manifest_open(stores[0], snapshots[0], &manifests[0]) ||
	    fyai_fsview_manifest_open(stores[1], snapshots[1], &manifests[1]))
		goto out;
	changes = fyai_manifest_diff(call->gb, &manifests[0], &manifests[1]);
	if (!fy_is_sequence(changes))
		goto out;
	/*
	 * The scope selects changes, not files: a path that one side lacks, because
	 * it was added or removed, is in the change list and is selected as any other.
	 */
	if (*scopes[0]) {
		scoped = fy_sequence(call->gb);
		fy_foreach(row, changes)
			if (view_scope_has(scopes[0], fy_get(row, "path", "")))
				scoped = fy_append(call->gb, scoped, row);
		changes = scoped;
		/* An unchanged path is an empty diff; a path that neither side has is a mistake. */
		if (!fy_len(changes) && !fyai_manifest_lookup(&manifests[0],
							      (const unsigned char *)scopes[0],
							      strlen(scopes[0]), &probe, NULL) &&
		    !fyai_manifest_lookup(&manifests[1], (const unsigned char *)scopes[0],
					  strlen(scopes[0]), &probe, NULL)) {
			fyai_error(fyai_cmd_call_ctx(call), "view diff: no path '%s' in either side", scopes[0]);
			goto out;
		}
	}
	/* What the project ignores is not a change that the user is asked about. */
	/* A state of the ref log names no project: the project of the session is it. */
	root = *right.project ? NULL : *left.project ? NULL : project_state_root(fyai_cmd_call_ctx(call));
	tree = view_ignore_tree(fyai_cmd_call_ctx(call), call->gb,
				root ? root : *right.project ? right.project : left.project, &ignore);
	free(root);
	changes = view_changes_visible(call->gb, tree, changes);
	fyai_ignore_tree_close(tree);
	*result = fy_mapping(call->gb, "changes", changes);
	if (!fy_len(changes)) {
		*result = call->format == FYAI_CMD_OUT_MARKDOWN ?
				  fy_invalid :
				  fy_assoc(call->gb, *result, "patch", "");
		rc = 0;
		goto out;
	}
	if (view_format_diff(call->gb, manifests, stores, changes,
			     fyai_cmd_arg_bool(call, "stat"), &listing, &error_path))
		goto out;
	patch = fy_value(call->gb, listing.data ? listing.data : "");
	*result = fy_assoc(call->gb, *result, "patch", patch);
	rc = 0;
	if (call->format == FYAI_CMD_OUT_MARKDOWN && !fyai_cmd_arg_bool(call, "stat")) {
		rc = fyai_present_diff(fyai_cmd_call_ctx(call), fy_castp(&patch, ""),
				       fyai_cmd_arg_bool(call, "unified"));
		*result = fy_invalid;
	}
out:
	saved = errno;
	for (i = 0; i < 2; i++)
		fyai_manifest_close(&manifests[i]);
	free(listing.data);
	if (rc)
		fyai_error(fyai_cmd_call_ctx(call), "view '%s': cannot diff%s%s: %s", name,
			   *error_path ? " at " : "", error_path, fyai_project_strerror(saved));
	return rc ? -1 : 0;
}

fy_generic fyai_view_list(struct fyai_ctx *ctx, struct fy_generic_builder *gb)
{
	(void)gb;
	return fy_get(view_store(ctx), "views", fy_map_empty);
}

/*
 * The changes of a pull with the unified diff of each, for the project_view tool.
 * paths narrows the changes to those paths and what is beneath them; none selects
 * every change. The result is {changes, patch}.
 */
static int view_pull_diff(struct fy_generic_builder *gb, struct fyai_manifest manifests[2],
			  const char *left_store, const char *right_store, fy_generic rows,
			  const char *const *paths, size_t count, bool stat, fy_generic *result)
{
	struct fyai_buf listing = { 0 };
	const char *stores[2] = { left_store, right_store }, *path, *error_path = "";
	char scope[PATH_MAX];
	fy_generic kept, row;
	int rc;
	size_t i;
	bool wanted;

	kept = fy_sequence(gb);
	fy_foreach(row, rows) {
		path = fy_get(row, "path", "");
		wanted = !count;
		for (i = 0; i < count && !wanted; i++)
			wanted = fyai_view_fs_path(paths[i], scope, sizeof(scope)) &&
				 view_scope_has(scope, path);
		if (wanted)
			kept = fy_append(gb, kept, row);
	}
	rc = view_format_diff(gb, manifests, stores, kept, stat, &listing, &error_path);
	if (!rc)
		*result = fy_mapping(gb, "changes", kept, "patch",
				     fy_value(gb, listing.data ? listing.data : ""));
	free(listing.data);
	return rc;
}

/*
 * Record that a result was applied. The project now holds files that the next
 * entry of the ref log should record, so with track_project it takes the state
 * that the project has after the apply. A view keeps the result that was
 * applied, which `view list` shows; its baseline stays, because the baseline
 * tree is the lower layer of the mounts (view update takes a new one). A
 * failure is a warning: the files are written.
 */
static void view_applied_record(struct fyai_ctx *ctx, const char *name,
				const struct view_state *target,
				const struct fyai_apply_summary *summary)
{
	fy_generic view, captured, applied;

	if (ctx->cfg->root_spec || ctx->arena->gb != ctx->arena->durable_gb)
		return;
	if (fyai_project_state_enabled(ctx) && !fyai_project_state_capture(ctx, &captured) &&
	    fy_is_mapping(captured))
		ctx->bstate->project_state = captured;
	view = target->is_view ? view_find(ctx, name) : fy_invalid;
	if (fy_is_mapping(view)) {
		applied = fy_mapping(ctx->arena->gb, "root", fy_get(target->reference, "root", ""), "at",
				     (long long)fyai_branch_timestamp(), "applied",
				     (long long)summary->applied, "conflicts",
				     (long long)summary->conflicts);
		view_save(ctx, name, fy_assoc(ctx->arena->gb, view, "applied", applied));
	} else if (fy_is_mapping(ctx->bstate->project_state)) {
		fyai_branch_op_set(ctx, FYAI_BRANCH_OP_COMMAND, NULL);
		fyai_publish_state(ctx);
	}
	ctx->bstate->project_state = fy_invalid;
}

int fyai_view_pull(struct fyai_ctx *ctx, struct fy_generic_builder *gb, const char *name,
		   const char *base, const char *const *paths, size_t count, const char *to,
		   enum fyai_view_pull_mode mode, fy_generic *result)
{
	struct view_state target = { 0 }, from = { 0 };
	struct fyai_apply_summary summary;
	struct fyai_manifest manifests[2] = { { 0 }, { 0 } };
	struct fyai_ignore_spec ignore;
	struct fyai_ignore_tree *tree = NULL;
	fy_generic rows;
	const char *objects;
	int root = -1, cas = -1, rc = -1, saved;

	if (view_state_find(ctx, name, &target, false))
		return -1;
	/*
	 * The change is from the base to the target. A view has its baseline for a
	 * base, and a reference has the head of the branch.
	 */
	if (base) {
		if (view_state_find(ctx, base, &from, false))
			return -1;
	} else if (target.is_view) {
		from = target;
		from.reference = target.baseline;
	} else if (view_state_find(ctx, "HEAD", &from, false)) {
		return -1;
	}
	if (fyai_fsview_manifest_open(from.storage, from.reference, &manifests[0]) ||
	    fyai_fsview_manifest_open(target.storage, target.reference, &manifests[1]))
		goto out;
	tree = view_ignore_tree(ctx, gb, target.project, &ignore);
	if (mode == FYAI_VIEW_PULL_CHANGES || mode == FYAI_VIEW_PULL_DIFF ||
	    mode == FYAI_VIEW_PULL_STAT) {
		rows = fyai_manifest_diff(gb, &manifests[0], &manifests[1]);
		if (!fy_is_sequence(rows))
			goto out;
		rows = view_changes_visible(gb, tree, rows);
		if (mode != FYAI_VIEW_PULL_CHANGES) {
			rc = view_pull_diff(gb, manifests, from.storage, target.storage,
					    rows, paths, count, mode == FYAI_VIEW_PULL_STAT, result);
		} else {
			*result = fy_mapping(gb, "changes", rows);
			rc = 0;
		}
		goto out;
	}
	if (!to && !target.project[0]) {
		errno = EINVAL;
		goto out;
	}
	root = open(to ? to : target.project, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	objects = fy_sprintfa("%s/objects/blake3", target.storage);
	cas = open(objects, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (root < 0 || cas < 0)
		goto out;
	rc = fyai_view_apply_filtered(gb, root, cas, &manifests[0], &manifests[1], paths, count,
				      mode == FYAI_VIEW_PULL_DRY_RUN, tree ? view_ignore_skip : NULL, tree,
				      &rows, &summary);
	if (rc)
		goto out;
	*result = fy_mapping(gb, "applied", (long long)summary.applied, "satisfied",
			     (long long)summary.satisfied, "conflicts", (long long)summary.conflicts,
			     "skipped", (long long)summary.skipped, "changes", rows);
	if (summary.conflicts)
		ctx->cfg->exit_status = 1;
	/* A directory other than the project is not what the view records as applied. */
	if (mode == FYAI_VIEW_PULL_APPLY && summary.applied && !to)
		view_applied_record(ctx, name, &target, &summary);
out:
	saved = errno;
	fyai_ignore_tree_close(tree);
	if (root >= 0)
		close(root);
	if (cas >= 0)
		close(cas);
	fyai_manifest_close(&manifests[0]);
	fyai_manifest_close(&manifests[1]);
	if (rc)
		fyai_error(ctx, "view '%s': cannot %s '%s': %s", name,
			   mode == FYAI_VIEW_PULL_CHANGES || mode == FYAI_VIEW_PULL_DIFF ||
					   mode == FYAI_VIEW_PULL_STAT ? "read the changes of" : "apply to",
			   to ? to : target.project, strerror(saved));
	errno = saved;
	return rc ? -1 : 0;
}

int fyai_cmd_view_apply(struct fyai_cmd_call *call, fy_generic *result)
{
	fy_generic paths = fy_get(call->args, "paths", fy_seq_empty);
	const char *path, **selected;
	size_t count = fy_len(paths), index = 0;
	int rc;

	selected = calloc(count + 1, sizeof(*selected));
	if (!selected) {
		fyai_error(fyai_cmd_call_ctx(call), "could not allocate the path list");
		return -1;
	}
	fy_foreach(path, paths)
		selected[index++] = path;
	rc = fyai_view_pull(fyai_cmd_call_ctx(call), call->gb, fyai_cmd_arg_str(call, "name"),
			    fyai_cmd_arg_str(call, "base"), selected, count,
			    fyai_cmd_arg_str(call, "to"),
			    fyai_cmd_arg_bool(call, "dry_run") ? FYAI_VIEW_PULL_DRY_RUN :
								 FYAI_VIEW_PULL_APPLY,
			    result);
	free(selected);
	return rc;
}

int fyai_view_pull_agent(struct fyai_ctx *ctx, struct fy_generic_builder *gb, const char *child,
			 const char *const *paths, size_t count,
			 enum fyai_view_pull_mode mode, fy_generic *result)
{
	char name[FYAI_BRANCH_NAME_MAX + sizeof(FYAI_VIEW_AGENT_PREFIX)];

	/*
	 * A child is one name: a separator, a marker or a reference character
	 * would address another branch, a user view or a reference.
	 */
	if (fy_str_empty(child) || strlen(child) > FYAI_BRANCH_NAME_MAX ||
	    !fyai_branch_name_valid(child) || strchr(child, '/')) {
		fyai_error(ctx, "'%s' is not the name of a sub-agent", child ? child : "");
		return -1;
	}
	snprintf(name, sizeof(name), FYAI_VIEW_AGENT_PREFIX "%s", child);
	/* The view is looked up first, so a name that is not one never reaches the references. */
	if (!fy_is_mapping(view_find(ctx, name))) {
		fyai_error(ctx, "no sub-agent '%s' of this agent left a view", child);
		return -1;
	}
	return fyai_view_pull(ctx, gb, name, NULL, paths, count, NULL, mode, result);
}

static int view_capture(struct fyai_cmd_call *call, fy_generic *result, bool replace)
{
	struct fyai_view_request request = {
		.ctx = fyai_cmd_call_ctx(call),
		.name = fyai_cmd_arg_str(call, "name"),
		.project = fyai_cmd_arg_str(call, "project"),
		.durability = fyai_cmd_arg_str(call, "durability"),
		.replace = replace,
		.verify = fyai_cmd_arg_bool(call, "verify"),
		.copy_git_objects = fyai_cmd_arg_bool(call, "copy_git_objects"),
		.progress = fyai_cmd_arg_bool(call, "debug") && !fyai_cmd_arg_bool(call, "quiet"),
	};
	fy_generic record;
	int rc;

	/* The views of sub-agents are made by the agent tool, never by a user. */
	if (!replace && fyai_view_name_is_agent(request.name)) {
		fyai_error(fyai_cmd_call_ctx(call), "view '%s': the name is reserved for sub-agent views",
			   request.name);
		return -1;
	}
	rc = fyai_view_capture(&request, &record);
	if (rc)
		return -1;
	*result = call->format != FYAI_CMD_OUT_MARKDOWN || request.progress ?
			  view_summary(call->gb, request.name, record) :
			  fy_invalid;
	return 0;
}

int fyai_cmd_view_create(struct fyai_cmd_call *call, fy_generic *result)
{
	return view_capture(call, result, false);
}

int fyai_cmd_view_update(struct fyai_cmd_call *call, fy_generic *result)
{
	return view_capture(call, result, true);
}

int fyai_cmd_view_show(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *name = fyai_cmd_arg_str(call, "name");
	fy_generic view;

	view = view_find(fyai_cmd_call_ctx(call), name);
	if (!fy_is_mapping(view)) {
		fyai_error(fyai_cmd_call_ctx(call), "view '%s' does not exist", name);
		return -1;
	}
	*result = view_summary(call->gb, name, view);
	return 0;
}

int fyai_cmd_view_list(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *name;
	fy_generic view, views, row, yaml;

	views = fy_get(view_store(fyai_cmd_call_ctx(call)), "views", fy_map_empty);
	*result = fy_sequence(call->gb);
	fy_foreach_key_value(name, view, views) {
		row = fyai_cmd_arg_bool(call, "full") ?
			      fy_assoc(call->gb, view, "name", fy_value(call->gb, name)) :
			      fy_mapping(call->gb, "name", name, "project",
					 fy_get(view, "project", ""), "state",
					 fy_get(view, "state", "ready"));
		*result = fy_append(call->gb, *result, row);
	}
	if (fyai_cmd_arg_bool(call, "full") && call->format == FYAI_CMD_OUT_MARKDOWN) {
		yaml = fy_emit(call->gb, *result,
			       FYOPEF_DISABLE_DIRECTORY | FYOPEF_MODE_YAML_1_2 |
				       FYOPEF_STYLE_PRETTY,
			       NULL);
		*result = fy_is_string(yaml) ?
				  fy_stringf(call->gb, "```yaml\n%s\n```\n", fy_castp(&yaml, "")) :
				  fy_invalid;
	}
	return fy_is_valid(*result) ? 0 : -1;
}

struct view_wait {
	struct fyai_event_source *child_source;
	pid_t child;
	int status;
	int cancelled;
	bool done;
};

static enum fyai_event_action view_exited(const struct fyai_event *event)
{
	struct view_wait *wait = event->userdata;

	wait->child_source = NULL;
	wait->status = event->status;
	wait->done = true;
	return FYAIEA_CONTINUE;
}

static enum fyai_event_action view_terminated(const struct fyai_event *event)
{
	struct view_wait *wait = event->userdata;

	wait->cancelled = event->signo;
	fyai_kill_group(wait->child, SIGKILL);
	return FYAIEA_CONTINUE;
}

static int view_wait_child(struct fyai_ctx *ctx, pid_t child, int *status, int *cancelled)
{
	struct fyai_event_loop *loop = fyai_ctx_loop(ctx);
	struct fyai_event_source *termination = NULL;
	struct view_wait wait = { .child = child };
	int rc = -1, saved;
	pid_t waited;

	if (!loop)
		goto out;
	rc = fyai_event_add_child(loop, child, view_exited, &wait, &wait.child_source);
	if (rc)
		goto out;
	rc = fyai_event_add_signal(loop, SIGTERM, view_terminated, &wait, &termination);
	if (rc)
		goto out;
	while (!wait.done) {
		if (fyai_interrupt_pending(ctx)) {
			fyai_event_interrupt_ack(ctx->loop);
			if (!wait.cancelled)
				wait.cancelled = SIGINT;
			fyai_kill_group(child, SIGKILL);
		}
		rc = fyai_event_loop_step(loop, -1);
		if (rc < 0)
			goto out;
	}
	rc = 0;
out:
	saved = errno;
	if (termination)
		fyai_event_source_remove(termination);
	if (wait.child_source)
		fyai_event_source_remove(wait.child_source);
	if (!wait.done) {
		fyai_kill_group(child, SIGKILL);
		do {
			waited = waitpid(child, &wait.status, 0);
		} while (waited < 0 && errno == EINTR);
	}
	*status = wait.status;
	*cancelled = wait.cancelled;
	errno = saved;
	return rc;
}

/*
 * What a session in a view needs to run with the credential transport: its data
 * channel, which the transport serves, and the descriptor on which it announces
 * itself. The session shares the primary control connection of the supervisor.
 */
struct view_session_transport {
	int agent_child;	/* the end that the session keeps */
	int agent_transport;	/* the end that the transport serves */
	int announce[2];	/* the supervisor end, then the session end */
};

#define VIEW_SESSION_AGENT_FD 5
#define VIEW_SESSION_CTL_FD 6
#define VIEW_SESSION_ANNOUNCE_FD 7
#define VIEW_SESSION_LINK_FD 8
#define VIEW_SESSION_OBJECTS_FD 9

struct fyai_view_run;

/*
 * The requests of a session in a view to its supervisor. The session cannot reach
 * the project, which its view covers: it asks the supervisor, which stays outside,
 * to apply its changes (push) or to start it again on a fresh view (pull).
 */
struct view_session_link {
	struct fyai_ctx *ctx;
	struct fyai_view_run *run;
	int fd[2];			/* the supervisor end, then the session end */
	struct fyai_event_source *source;
	bool restart;			/* the session asked for a fresh view */
	bool leave;			/* the restart is outside any view */
	/*
	 * Pending rollback state for an unrecovered view: apply diff from
	 * @held (current view state) to @kept (last checkpoint) inside the
	 * child before exec. @objects is an open fd to the project's CAS
	 * objects directory, which is unreachable from inside the view.
	 */
	bool restore;
	struct fyai_manifest held, kept;
	int objects;
};

/* The context that this object stands on. */
static inline struct fyai_ctx *view_session_link_ctx(const struct view_session_link *o)
{
	return o->ctx;
}

static enum fyai_event_action view_session_request(const struct fyai_event *ev);

/*
 * Admit the session that has just entered its view: take its pidfd, give the
 * transport the channel, and release it with the id of its execution. The
 * session sends no request before the release. The caller closes the
 * announcement end, which fails a session that is not released.
 */
static int view_session_admit(struct fyai_ctx *ctx, struct view_session_transport *tp)
{
	char id[24];
	uint64_t exec = 0;
	int pidfd = -1, rc;

	rc = fyai_fsview_init_pidfd(tp->announce[0], &pidfd);
	if (rc) {
		fyai_error(ctx, "view: the session did not announce itself: %s", strerror(errno));
		return -1;
	}
	rc = fyai_transport_admit_child(ctx->transport, 0, pidfd, tp->agent_transport, -1, &exec);
	close(pidfd);
	if (rc)
		return -1;
	snprintf(id, sizeof(id), "%llu", (unsigned long long)exec);
	fyai_transport_ctl_lend(ctx->transport);
	rc = fyai_fsview_init_release(tp->announce[0], "FYAI_TRANSPORT_EXEC", id);
	if (rc) {
		fyai_error(ctx, "view: cannot release the session: %s", strerror(errno));
		return -1;
	}
	return 0;
}

/*
 * Execute this program again in the view. An agent runtime holds its arena
 * behind a descriptor, and passes that descriptor on: only this execution
 * receives it. Returns only on failure, with errno set.
 */
static void view_exec_self(struct fyai_ctx *ctx, char *const argv[])
{
	const char **child_argv;
	char arena_text[32];
	size_t argc = 0, i;

	if (ctx->cfg->view.arena_fd < 0) {
		fyai_exec_self((const char *const *)argv);
		return;
	}
	while (argv[argc])
		argc++;
	child_argv = calloc(argc + 3, sizeof(*child_argv));
	if (!child_argv)
		return;
	snprintf(arena_text, sizeof(arena_text), "%d", ctx->cfg->view.arena_fd);
	child_argv[0] = argv[0];
	child_argv[1] = "--view-arena-fd";
	child_argv[2] = arena_text;
	for (i = 1; i < argc; i++)
		child_argv[i + 2] = argv[i];
	if (!fyai_fsview_arena_pass(&ctx->cfg->view))
		fyai_exec_self(child_argv);
	free(child_argv);
}

/*
 * With @confine the command runs under the tool sandbox of this invocation,
 * applied in the view, as a tool call of a session in the view would.
 */
/*
 * Roll back the view's project tree from link->held to link->kept before the
 * session execs. Runs in the view_exec() child (no parent loop or builder);
 * closes VIEW_SESSION_OBJECTS_FD. Any conflict or skipped path is treated as
 * an internal error (EBUSY) since the view is private.
 */
static int view_session_restore_apply(const struct fyai_fsview *view,
				      const struct view_session_link *link)
{
	struct fy_generic_builder *gb;
	struct fyai_apply_summary summary;
	fy_generic rows;
	int project, rc, saved;

	gb = fy_generic_builder_create(NULL);
	if (!gb) {
		errno = ENOMEM;
		return -1;
	}
	project = open(view->project, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (project < 0) {
		saved = errno;
		fy_generic_builder_destroy(gb);
		errno = saved;
		return -1;
	}
	rc = fyai_view_apply(gb, project, VIEW_SESSION_OBJECTS_FD, &link->held, &link->kept,
			     NULL, 0, false, &rows, &summary);
	if (!rc && (summary.conflicts || summary.skipped)) {
		errno = EBUSY;
		rc = -1;
	}
	saved = errno;
	close(project);
	close(VIEW_SESSION_OBJECTS_FD);
	fy_generic_builder_destroy(gb);
	errno = saved;
	return rc;
}

static int view_exec(struct fyai_ctx *ctx, struct fyai_fsview *view, char *const argv[],
		     bool self, bool confine, int in_fd, int out_fd, struct view_session_transport *tp,
		     struct view_session_link *link, struct shell_command_result *result)
{
	struct fyai_child_spec spec = { .in_fd = in_fd,
					.out_fd = out_fd,
					.err_fd = -1,
					.ctty_fd = -1,
					.status_fd = -1,
					.inherit_env = view->agent,
					.view = view };
	struct sigaction ignore = { .sa_handler = SIG_IGN }, previous;
	struct termios terminal;
	const char *shell = getenv("SHELL");
	pid_t child, foreground = -1;
	int status_pipe[2], gate[2], status, rc, saved, cancelled = 0, waited;
	int armed;
	char ready;
	bool tty = isatty(STDIN_FILENO), term_saved = false;

	if (!fyai_fsview_sessions_supported() && (self || confine || view->agent || tp || link)) {
		errno = ENOTSUP;
		return -1;
	}
	if (tty) {
		foreground = tcgetpgrp(STDIN_FILENO);
		if (foreground < 0)
			return -1;
		term_saved = !tcgetattr(STDIN_FILENO, &terminal);
	}
	rc = fyai_host_pipe(status_pipe);
	if (rc)
		return -1;
	rc = fyai_host_pipe(gate);
	if (rc) {
		close(status_pipe[0]);
		close(status_pipe[1]);
		return -1;
	}
	view->terminal = tty;
	child = fork();
	if (child < 0) {
		close(status_pipe[0]);
		close(status_pipe[1]);
		close(gate[0]);
		close(gate[1]);
		return -1;
	}
	if (!child) {
		close(status_pipe[0]);
		close(gate[1]);
		do {
			rc = read(gate[0], &ready, 1);
		} while (rc < 0 && errno == EINTR);
		close(gate[0]);
		if (rc != 1)
			_exit(FYAI_SHELL_EXIT_EXEC);
		spec.status_fd = status_pipe[1];
		if (link) {
			close(link->fd[0]);
			spec.pass_fd[spec.pass_n] = link->fd[1];
			spec.pass_as[spec.pass_n++] = VIEW_SESSION_LINK_FD;
			if (setenv("FYAI_SESSION_FD", "8", 1))
				_exit(FYAI_SHELL_EXIT_EXEC);
			if (link->restore) {
				spec.pass_fd[spec.pass_n] = link->objects;
				spec.pass_as[spec.pass_n++] = VIEW_SESSION_OBJECTS_FD;
			}
		}
		if (tp) {
			close(tp->announce[0]);
			/*
			 * The session is an execution of its own: the channel, the
			 * control connection of the supervisor, and its place in the
			 * environment. The id comes with the release, once the
			 * transport has registered the process; it owns nothing.
			 */
			spec.pass_fd[spec.pass_n] = tp->agent_child;
			spec.pass_as[spec.pass_n++] = VIEW_SESSION_AGENT_FD;
			spec.pass_fd[spec.pass_n] = ctx->transport->ctl;
			spec.pass_as[spec.pass_n++] = VIEW_SESSION_CTL_FD;
			spec.pass_fd[spec.pass_n] = tp->announce[1];
			spec.pass_as[spec.pass_n++] = VIEW_SESSION_ANNOUNCE_FD;
			spec.announce_as = VIEW_SESSION_ANNOUNCE_FD;
			if (setenv("FYAI_TRANSPORT_FD", "5", 1) ||
			    setenv("FYAI_TRANSPORT_CTL", "6", 1) ||
			    setenv("FYAI_TRANSPORT_OWNER", "0", 1))
				_exit(FYAI_SHELL_EXIT_EXEC);
		}
		rc = fyai_child_exec_prepare(ctx, &spec);
		if (rc)
			_exit(rc);
		if (fyai_fsview_needs_confine() && fyai_tools_confine_native_view(ctx, view)) {
			fyai_child_status_report(3, FYAI_CHILD_STAGE_SANDBOX, errno);
			_exit(FYAI_SHELL_EXIT_SANDBOX);
		}
		if (confine && fyai_tools_confine(ctx)) {
			fyai_child_status_report(3, FYAI_CHILD_STAGE_SANDBOX, errno);
			_exit(FYAI_SHELL_EXIT_SANDBOX);
		}
		if (link && link->restore && view_session_restore_apply(view, link)) {
			fyai_child_status_report(3, FYAI_CHILD_STAGE_EXEC, errno);
			_exit(FYAI_SHELL_EXIT_EXEC);
		}
		if (self) {
			view_exec_self(ctx, argv);
			fyai_child_status_report(3, FYAI_CHILD_STAGE_EXEC, errno);
		} else if (argv && argv[0]) {
			execvp(argv[0], argv);
			fyai_child_status_report(3, FYAI_CHILD_STAGE_EXEC, errno);
		} else {
			fyai_exec_shell_command(3, NULL, shell, false);
		}
		_exit(FYAI_SHELL_EXIT_EXEC);
	}
	close(status_pipe[1]);
	close(gate[0]);
	if (link)
		close(link->fd[1]);
	rc = setpgid(child, child);
	if (!rc && tty) {
		sigaction(SIGTTOU, &ignore, &previous);
		rc = tcsetpgrp(STDIN_FILENO, child);
		sigaction(SIGTTOU, &previous, NULL);
	}
	if (!rc) {
		ready = 1;
		rc = write(gate[1], &ready, 1) == 1 ? 0 : -1;
	}
	saved = errno;
	close(gate[1]);
	if (tp) {
		/* The session enters its view, then announces itself. */
		close(tp->announce[1]);
		tp->announce[1] = -1;
		if (!rc && view_session_admit(ctx, tp)) {
			rc = -1;
			saved = errno;
		}
		/* Not released, the session ends: the end of its channel says so. */
		close(tp->announce[0]);
		tp->announce[0] = -1;
	}
	/* The requests of the session are served while the loop waits for it. */
	if (link) {
		armed = fyai_ctx_loop(ctx) ?
			fyai_event_add_fd(fyai_ctx_loop(ctx), link->fd[0],
					  FYAIEV_READ, view_session_request,
					  link, &link->source) : -1;
		if (armed) {
			link->source = NULL;
			fyai_error(ctx, "view: cannot serve the requests of the session");
		}
	}
	waited = view_wait_child(ctx, child, &status, &cancelled);
	if (tp)
		fyai_transport_ctl_reclaim(ctx->transport);
	if (link && link->source) {
		fyai_event_source_remove(link->source);
		link->source = NULL;
	}
	if (tty) {
		sigaction(SIGTTOU, &ignore, &previous);
		if (tcsetpgrp(STDIN_FILENO, foreground) && !rc) {
			rc = -1;
			saved = errno;
		}
		if (term_saved)
			tcsetattr(STDIN_FILENO, TCSADRAIN, &terminal);
		sigaction(SIGTTOU, &previous, NULL);
	}
	fyai_child_status_read(status_pipe[0], &result->start);
	close(status_pipe[0]);
	if (waited < 0) {
		rc = -1;
		saved = errno;
	} else {
		result->signaled = WIFSIGNALED(status);
		result->signal = result->signaled ? WTERMSIG(status) : 0;
		result->exit_code = cancelled	      ? 128 + cancelled :
				    WIFEXITED(status) ? WEXITSTATUS(status) :
							128 + result->signal;
	}
	errno = saved;
	return rc;
}

static void view_terminal_exited(void *userdata, int exit_code, int signal)
{
	struct fyai_ctx *ctx = userdata;

	if (fyai_branches_refresh(ctx))
		fyai_error(ctx, "view: cannot refresh references after the "
				"terminal exited");
	if (exit_code || signal)
		fyai_error(ctx, "view command failed; its output is in its "
				"terminal tile");
}

static int view_enter_terminal(struct fyai_cmd_call *call)
{
	struct fyai_buf line = { 0 };
	struct fyai_shell_session *session;
	const char *argument;
	fy_generic arena;
	char executable[PATH_MAX];
	ssize_t length;
	int rc;

	if (view_writable(fyai_cmd_call_ctx(call)))
		return -1;
	length = fyai_host_executable(executable, sizeof(executable) - 1);
	if (length <= 0 || length == sizeof(executable) - 1) {
		fyai_error(fyai_cmd_call_ctx(call), "view: cannot locate the executable for "
				      "the terminal child");
		return -1;
	}
	executable[length] = '\0';
	arena = fy_emit(call->gb, fy_value(call->gb, fyai_cmd_call_ctx(call)->cfg->arena_dir),
			FYOPEF_DISABLE_DIRECTORY | FYOPEF_MODE_JSON | FYOPEF_NO_ENDING_NEWLINE,
			NULL);
	if (!fy_is_string(arena)) {
		fyai_error(fyai_cmd_call_ctx(call), "view: cannot encode the terminal child's arena path");
		return -1;
	}
	rc = fyai_shell_quote(&line, executable) || fyai_buf_append(&line, " --set ") ||
	     fyai_shell_quote(&line, fy_sprintfa("arena_dir=%s", fy_castp(&arena, ""))) ||
	     fyai_buf_append(&line, " --branch ") ||
	     fyai_shell_quote(&line, fyai_ctx_branch(fyai_cmd_call_ctx(call))) ||
	     fyai_buf_append(&line, " view enter ");
	if (!rc && fyai_cmd_arg_bool(call, "verify"))
		rc = fyai_buf_append(&line, "--verify ");
	if (!rc && fyai_cmd_arg_bool(call, "lockdown"))
		rc = fyai_buf_append(&line, "--lockdown ");
	if (!rc && fyai_cmd_arg_str(call, "profile"))
		rc = fyai_buf_append(&line, "--profile ") ||
		     fyai_shell_quote(&line, fyai_cmd_arg_str(call, "profile")) ||
		     fyai_buf_append(&line, " ");
	if (!rc)
		rc = fyai_shell_quote(&line, fyai_cmd_arg_str(call, "name")) ||
		     fyai_buf_append(&line, " --");
	fy_foreach(argument, fy_get(call->args, "command", fy_seq_empty))
		if (!rc)
			rc = fyai_buf_append(&line, " ") ||
			     fyai_shell_quote(&line, argument);
	if (rc) {
		fyai_error(fyai_cmd_call_ctx(call), "view: cannot allocate the terminal command");
		free(line.data);
		return -1;
	}
	session = fyai_tools_config_program(fyai_cmd_call_ctx(call), line.data, "view", fy_seq_empty,
					    view_terminal_exited, fyai_cmd_call_ctx(call));
	free(line.data);
	return session ? 0 : -1;
}

#define VIEW_RUN_LISTED 20

struct fyai_view_run {
	struct fyai_fsview spec;
	fy_generic view;
	char *name;
	/*
	 * The strings that spec names. The paths are held as generics of the
	 * view record, so spec points into this structure and the record.
	 */
	fy_generic project, runtime, storage;
	char *scratch, *execution;
	struct fyai_sandbox_path *grant;	/* what spec.grant names */
	int lock;
	bool started;
};

static void view_run_release(struct fyai_view_run *run)
{
	if (run->lock >= 0)
		close(run->lock);
	free(run->name);
	free(run->scratch);
	free(run->execution);
	fyai_agent_runtime_grants_free(run->grant, run->spec.grant_n);
	run->grant = NULL;
	run->spec.grant = NULL;
	run->spec.grant_n = 0;
}


/*
 * Open the stored view for execution: check its paths and baseline, take the
 * lock of its runtime, validate it after a reboot and mark it running. The
 * strings of spec belong to the view and to scratch; the lock is held until
 * the caller closes it. Return 0, or -1 with the cause reported or, for a
 * failure with errno set, in error and errno.
 */
static int view_open_run(struct fyai_ctx *ctx, const char *name, struct fyai_view_run *run,
			 char *error, size_t error_size)
{
	struct fyai_fsview *spec = &run->spec;
	fy_generic *view = &run->view, project, runtime, storage;
	const char *lockpath;
	char *resolved;
	int rc;

	*view = view_find(ctx, name);
	if (!fy_is_mapping(*view)) {
		fyai_error(ctx, "view '%s' does not exist", name);
		return -1;
	}
	if (fy_is_valid(fy_get(*view, "mount", fy_invalid))) {
		fyai_error(ctx, "view '%s' is mounted; unmount it before entering", name);
		return -1;
	}
	project = fy_get(*view, "project", fy_invalid);
	runtime = fy_get(*view, "runtime", fy_invalid);
	storage = fy_get(*view, "storage", fy_invalid);
	if (!fy_is_string(project) || !fy_is_string(runtime) || !fy_is_string(storage)) {
		fyai_error(ctx, "view '%s': invalid stored paths", name);
		return -1;
	}
	run->project = project;
	run->runtime = runtime;
	run->storage = storage;
	spec->project = fy_castp(&run->project, "");
	spec->runtime = fy_castp(&run->runtime, "");
	spec->storage = fy_castp(&run->storage, "");
	spec->arena = ctx->cfg->arena_dir;
	spec->lazy = fy_equal(fy_get(*view, "durability", "durable"), "lazy");
	spec->baseline = fy_get(*view, "baseline", fy_invalid);
	if (!fy_equal(fy_get(spec->baseline, "version", fy_invalid),
		      (long long)FYAI_FSVIEW_SNAPSHOT_VERSION)) {
		fyai_error(ctx, "view '%s': unsupported snapshot version; recreate the view", name);
		return -1;
	}
	spec->metacopy = fy_equal(fy_get(*view, "materialization", fy_invalid), "metacopy");
	run->scratch = view_scratch(ctx);
	if (!run->scratch)
		return -2;
	spec->scratch = run->scratch;
	resolved = realpath(spec->runtime, NULL);
	if (!resolved)
		return -2;
	rc = strcmp(resolved, spec->runtime);
	free(resolved);
	if (rc || strncmp(spec->runtime, spec->storage, strlen(spec->storage)) ||
	    strncmp(spec->runtime + strlen(spec->storage), "/views/view-", 12)) {
		errno = EINVAL;
		return -2;
	}
	lockpath = fy_sprintfa("%s/lock", spec->runtime);
	run->lock = open(lockpath, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (run->lock < 0)
		return -2;
	rc = flock(run->lock, LOCK_EX | LOCK_NB);
	if (rc)
		return -2;
	rc = fyai_fsview_prepare(ctx->arena->gb, spec, view, &run->execution, error, error_size);
	if (rc)
		return -2;
	rc = view_recover(ctx, view, spec, error, error_size);
	if (rc)
		return -2;
	*view = fy_assoc(ctx->arena->gb, *view, "state", "running");
	rc = view_save(ctx, name, *view);
	return rc ? -2 : 0;
}

int fyai_cmd_view_enter(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *name = fyai_cmd_arg_str(call, "name");
	fy_generic arguments = fy_get(call->args, "command", fy_seq_empty);
	const char *argument;
	char **argv = NULL;
	size_t argc = fy_len(arguments), index = 0;
	struct fyai_view_run run = { .lock = -1 };
	struct shell_command_result output = { 0 };
	fy_generic snapshot, updated, udp;
	char error[PATH_MAX] = "", startup[FYAI_CHILD_START_TEXT_MAX];
	const char *why;
	int rc = -1, saved;
	bool complete = false, lockdown;
	const char *profile = fyai_cmd_arg_str(call, "profile");

	if (!fyai_fsview_sessions_supported() &&
	    (call->surface == FYAI_CMD_SESSION || (profile && *profile) ||
	     fyai_cmd_arg_bool(call, "lockdown"))) {
		fyai_error(fyai_cmd_call_ctx(call), "view enter: this system supports standalone "
			   "commands without --profile or --lockdown only");
		return -1;
	}
	if (call->surface == FYAI_CMD_SESSION)
		return view_enter_terminal(call);
	if (view_writable(fyai_cmd_call_ctx(call)))
		return -1;
	/* What a tool of a session under that profile gets in its view. */
	if (fyai_cmd_arg_bool(call, "lockdown"))
		profile = "lockdown";
	lockdown = profile && *profile;
	if (lockdown) {
		if (!fyai_sandbox_available()) {
			fyai_error(fyai_cmd_call_ctx(call), "view '%s': --profile needs Landlock, which this "
				   "kernel lacks", name);
			return -1;
		}
		if (fyai_config_sandbox_select(fyai_cmd_call_ctx(call)->cfg, profile))
			return -1;
		if (!fyai_sandbox_net_restrictable(-1))
			fyai_warning(fyai_cmd_call_ctx(call), "view '%s': this kernel cannot restrict network "
				     "egress: it stays open", name);
		udp = fy_get(fy_get(fyai_cmd_call_ctx(call)->cfg->sandbox, "network", fy_invalid), "udp",
			     fy_invalid);
		if (fyai_sandbox_udp_open(udp))
			fyai_warning(fyai_cmd_call_ctx(call),
				     "view '%s': UDP egress remains open; %s",
				     name, fyai_sandbox_udp_limit());
	}
	run.spec.verify = fyai_cmd_arg_bool(call, "verify");
	rc = view_open_run(fyai_cmd_call_ctx(call), name, &run, error, sizeof(error));
	if (rc == -1) {
		view_run_release(&run);
		return -1;
	}
	run.started = rc == 0;
	if (rc)
		goto out;
	run.spec.profile_mounts = lockdown;
	argv = calloc(argc + 1, sizeof(*argv));
	if (!argv)
		goto out;
	fy_foreach(argument, arguments)
		argv[index++] = (char *)argument;
	rc = view_exec(fyai_cmd_call_ctx(call), &run.spec, argv, false, lockdown, -1, -1, NULL, NULL, &output);
	if (rc)
		goto out;
	why = fyai_child_start_text(&output.start, NULL, run.spec.project, startup, sizeof(startup));
	if (why) {
		rc = fyai_fsview_verify(&run.spec, error, sizeof(error));
		if (!rc || !*error)
			fyai_error(fyai_cmd_call_ctx(call), "view '%s': %s", name, why);
		rc = -1;
		goto out;
	}
	snapshot = fyai_fsview_snapshot(fyai_cmd_call_ctx(call)->arena->gb, &run.spec, error, sizeof(error));
	if (!fy_is_valid(snapshot)) {
		rc = -1;
		goto out;
	}
	updated = fy_assoc(fyai_cmd_call_ctx(call)->arena->gb, run.view, "result", snapshot);
	updated = fy_assoc(fyai_cmd_call_ctx(call)->arena->gb, updated, "state", "ready");
	updated = fy_assoc(fyai_cmd_call_ctx(call)->arena->gb, updated, "synchronized", (bool)!run.spec.lazy);
	rc = view_save(fyai_cmd_call_ctx(call), name, updated);
	if (rc)
		goto out;
	fyai_cmd_call_ctx(call)->cfg->exit_status = output.exit_code;
	*result = fy_invalid;
	complete = true;
out:
	saved = errno;
	if (run.started && !complete) {
		updated = fy_assoc(fyai_cmd_call_ctx(call)->arena->gb, run.view, "state", "incomplete");
		view_save(fyai_cmd_call_ctx(call), name, updated);
	}
	free(argv);
	view_run_release(&run);
	shell_command_result_cleanup(&output);
	if (!complete)
		fyai_error(fyai_cmd_call_ctx(call), "view '%s': cannot complete execution%s%s: %s", name,
			   *error ? " at " : "", error, fyai_project_strerror(saved));
	return complete ? 0 : -1;
}

/*
 * What a command runs in a view, and what it does around the run. The view is
 * entered for the command and left when it ends. start runs when the view is
 * ready, and can give the command its standard input and output; finish runs when
 * the command has ended, whatever became of it.
 */
struct view_job {
	char *const *argv;
	bool record;
	int (*start)(void *arg, const struct fyai_fsview *spec, int *in_fd, int *out_fd);
	int (*finish)(void *arg);
	void *arg;
	int exit_code;
};

/*
 * Run a job in the view NAME. The program runs again in the view, as it does for a
 * session, so a verb of its own does the work with the project as its directory.
 * With record the result is captured and stored: the view holds what the job
 * changed, even when the job failed half way.
 */
static int view_run_job(struct fyai_ctx *ctx, const char *name, struct view_job *job)
{
	struct fyai_view_run run = { .lock = -1 };
	struct shell_command_result output = { 0 };
	fy_generic snapshot, updated;
	char error[PATH_MAX] = "", startup[FYAI_CHILD_START_TEXT_MAX];
	const char *why;
	int rc, finished = 0, saved, in_fd = -1, out_fd = -1;
	bool complete = false, reported = false;

	if (!fyai_fsview_sessions_supported()) {
		fyai_error(ctx, "view: internal command execution is not supported on this system");
		return -1;
	}
	if (view_writable(ctx))
		return -1;
	if (!fyai_exec_self_available()) {
		fyai_error(ctx, "view: this system cannot run the program again");
		return -1;
	}
	rc = view_open_run(ctx, name, &run, error, sizeof(error));
	if (rc == -1) {
		view_run_release(&run);
		return -1;
	}
	run.started = rc == 0;
	if (rc)
		goto out;
	if (job->start && job->start(job->arg, &run.spec, &in_fd, &out_fd)) {
		/* Nothing ran in the view, so it is as it was. */
		run.started = false;
		reported = true;
		rc = -1;
		goto out;
	}
	rc = view_exec(ctx, &run.spec, job->argv, true, false, in_fd, out_fd, NULL, NULL, &output);
	saved = errno;
	if (job->finish)
		finished = job->finish(job->arg);
	errno = saved;
	if (rc)
		goto out;
	why = fyai_child_start_text(&output.start, NULL, run.spec.project, startup, sizeof(startup));
	if (why) {
		rc = fyai_fsview_verify(&run.spec, error, sizeof(error));
		if (!rc || !*error)
			fyai_error(ctx, "view '%s': %s", name, why);
		reported = true;
		rc = -1;
		goto out;
	}
	if (job->record) {
		snapshot = fyai_fsview_snapshot(ctx->arena->gb, &run.spec, error, sizeof(error));
		if (!fy_is_valid(snapshot)) {
			rc = -1;
			goto out;
		}
		updated = fy_assoc(ctx->arena->gb, run.view, "result", snapshot);
		updated = fy_assoc(ctx->arena->gb, updated, "state", "ready");
		updated = fy_assoc(ctx->arena->gb, updated, "synchronized", (bool)!run.spec.lazy);
		rc = view_save(ctx, name, updated);
		if (rc)
			goto out;
	}
	job->exit_code = output.exit_code;
	complete = true;
out:
	saved = errno;
	if (run.started && !complete) {
		updated = fy_assoc(ctx->arena->gb, run.view, "state", "incomplete");
		view_save(ctx, name, updated);
	}
	view_run_release(&run);
	shell_command_result_cleanup(&output);
	if (!complete && !reported)
		fyai_error(ctx, "view '%s': cannot complete execution%s%s: %s", name,
			   *error ? " at " : "", error, fyai_project_strerror(saved));
	return complete && !finished ? 0 : -1;
}

/* The standard output of the helper verb, which another process reads as a stream. */
static int view_fs_emit_sink(void *arg, const void *data, size_t length)
{
	struct fyai_ctx *ctx = arg;

	if (fyai_sink_write(ctx->out->sink, FYAI_SINK_MACHINE, data, length)) {
		errno = EIO;
		return -1;
	}
	return 0;
}

static long view_fs_fill_stdin(void *arg, void *data, size_t length)
{
	ssize_t n;

	(void)arg;
	do {
		n = read(STDIN_FILENO, data, length);
	} while (n < 0 && errno == EINTR);
	return n;
}

/*
 * The helper that runs in a view: `rm` removes the paths, `pack` writes them to
 * its standard output as a stream, in pairs of a path and the name that the
 * stream gives it, and `unpack` writes a stream from its standard input. The
 * project is its current directory. It is not a command for a person.
 */
int fyai_cmd_view_fs(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	const char *op = fyai_cmd_arg_str(call, "op"), *argument, **paths, **names;
	fy_generic list = fy_get(call->args, "paths", fy_seq_empty);
	char error[PATH_MAX] = "", clean[PATH_MAX];
	size_t count = fy_len(list), i = 0;
	int root, rc = -1, saved;

	*result = fy_invalid;
	paths = calloc(count + 1, sizeof(*paths));
	fyai_error_check(ctx, paths, err, "view: could not allocate the path list");
	fy_foreach(argument, list)
		paths[i++] = argument;
	for (i = 0; i < count; i++)
		if (!fyai_view_fs_path(paths[i], clean, sizeof(clean)) || strcmp(paths[i], clean)) {
			fyai_error(ctx, "'%s' is not a path of the project", paths[i]);
			goto out;
		}
	root = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	fyai_error_check(ctx, root >= 0, out, "view: cannot open the project: %s", strerror(errno));
	if (!strcmp(op, "rm")) {
		rc = fyai_view_fs_remove(root, paths, count, fyai_cmd_arg_bool(call, "force"), error,
					 sizeof(error));
	} else if (!strcmp(op, "unpack")) {
		rc = fyai_view_fs_unpack(root, view_fs_fill_stdin, NULL, error, sizeof(error));
	} else if (!strcmp(op, "pack") && !(count & 1)) {
		names = calloc(count / 2 + 1, sizeof(*names));
		fyai_error_check(ctx, names, close_root, "view: could not allocate the path list");
		for (i = 0; i < count / 2; i++) {
			names[i] = paths[2 * i + 1];
			paths[i] = paths[2 * i];
		}
		rc = fyai_view_fs_pack(root, paths, names, count / 2, view_fs_emit_sink, ctx, error,
				       sizeof(error));
		free(names);
	} else {
		fyai_error(ctx, "view: '%s' is not an operation of the helper", op);
	}
	saved = errno;
	if (rc && *error)
		fyai_error(ctx, "%s: %s", error, strerror(saved));
	else if (rc)
		fyai_error(ctx, "%s failed: %s", op, strerror(saved));
close_root:
	close(root);
out:
	free(paths);
	return rc ? -1 : 0;
err:
	return -1;
}

struct view_cp {
	struct fyai_ctx *ctx;
	/* The stream goes from the project into the view; else from the view into the project. */
	bool to_view;
	const char *const *sources;
	const char *const *names;
	size_t count;
	int project_fd;
	int pipe_fd[2];
	pthread_t thread;
	bool threaded;
	int rc, error_number;
	char error[PATH_MAX];
};

/* The context that this object stands on. */
static inline struct fyai_ctx *view_cp_ctx(const struct view_cp *o)
{
	return o->ctx;
}

static int view_cp_emit(void *arg, const void *data, size_t length)
{
	struct view_cp *cp = arg;
	const char *p = data;
	ssize_t n;

	while (length) {
		n = write(cp->pipe_fd[1], p, length);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return -1;
		p += n;
		length -= (size_t)n;
	}
	return 0;
}

static long view_cp_fill(void *arg, void *data, size_t length)
{
	struct view_cp *cp = arg;
	ssize_t n;

	do {
		n = read(cp->pipe_fd[0], data, length);
	} while (n < 0 && errno == EINTR);
	return n;
}

/*
 * The side of the stream that is in this process, on its own thread: the other
 * side is the helper in the view, and the parent waits for it.
 */
static void *view_cp_thread(void *arg)
{
	struct view_cp *cp = arg;

	if (cp->to_view) {
		cp->rc = fyai_view_fs_pack(cp->project_fd, cp->sources, cp->names, cp->count,
					   view_cp_emit, cp, cp->error, sizeof(cp->error));
		cp->error_number = errno;
		/* The end of the stream is the end of the helper's input. */
		close(cp->pipe_fd[1]);
		cp->pipe_fd[1] = -1;
	} else {
		cp->rc = fyai_view_fs_unpack(cp->project_fd, view_cp_fill, cp, cp->error,
					     sizeof(cp->error));
		cp->error_number = errno;
		close(cp->pipe_fd[0]);
		cp->pipe_fd[0] = -1;
	}
	return NULL;
}

static int view_cp_start(void *arg, const struct fyai_fsview *spec, int *in_fd, int *out_fd)
{
	struct view_cp *cp = arg;
	int rc;

	cp->project_fd = open(spec->project, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (cp->project_fd < 0) {
		fyai_error(view_cp_ctx(cp), "view cp: cannot open the project %s: %s", spec->project,
			   strerror(errno));
		return -1;
	}
	/* Walk the sources first: a path that is absent fails before the view changes. */
	if (cp->to_view && fyai_view_fs_pack(cp->project_fd, cp->sources, cp->names, cp->count, NULL,
					     NULL, cp->error, sizeof(cp->error))) {
		fyai_error(view_cp_ctx(cp), "view cp: %s: %s", cp->error, strerror(errno));
		return -1;
	}
	if (fyai_host_pipe(cp->pipe_fd)) {
		fyai_error(view_cp_ctx(cp), "view cp: cannot make a pipe: %s", strerror(errno));
		return -1;
	}
	rc = pthread_create(&cp->thread, NULL, view_cp_thread, cp);
	if (rc) {
		fyai_error(view_cp_ctx(cp), "view cp: cannot start the copy: %s", strerror(rc));
		return -1;
	}
	cp->threaded = true;
	if (cp->to_view)
		*in_fd = cp->pipe_fd[0];
	else
		*out_fd = cp->pipe_fd[1];
	return 0;
}

static int view_cp_finish(void *arg)
{
	struct view_cp *cp = arg;

	/*
	 * Close the end that the helper used, so that this side sees its end: a writer
	 * of a helper that ended gets an error and a reader gets the end of the stream.
	 */
	if (cp->to_view) {
		close(cp->pipe_fd[0]);
		cp->pipe_fd[0] = -1;
	} else {
		close(cp->pipe_fd[1]);
		cp->pipe_fd[1] = -1;
	}
	if (cp->threaded)
		pthread_join(cp->thread, NULL);
	cp->threaded = false;
	if (cp->project_fd >= 0)
		close(cp->project_fd);
	cp->project_fd = -1;
	return cp->rc ? -1 : 0;
}

/* Whether @path names the top of the project or the view: "", ".", "./", "./.". */
static bool view_dest_is_top(const char *path)
{
	for (; *path; path++) {
		if (*path == '.' && path[1] && path[1] != '/')
			return false;
		if (*path != '.' && *path != '/')
			return false;
	}
	return true;
}

int fyai_cmd_view_cp(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	fy_generic list = fy_get(call->args, "paths", fy_seq_empty);
	struct view_cp cp = { .ctx = ctx, .project_fd = -1, .pipe_fd = { -1, -1 } };
	struct view_job job = { .record = true };
	const char **given = NULL, **argv = NULL, **sources = NULL, **names = NULL, *argument, *path,
		   *tail;
	char (*text)[PATH_MAX] = NULL, view[PATH_MAX], other[PATH_MAX], leaf[PATH_MAX], dest[PATH_MAX];
	size_t count = fy_len(list), nsrc, i = 0, length;
	bool named, directory;
	int rc = -1;

	*result = fy_invalid;
	if (count < 2) {
		fyai_error(ctx, "view cp: name a source and a destination");
		return -1;
	}
	nsrc = count - 1;
	given = calloc(count + 1, sizeof(*given));
	sources = calloc(nsrc + 1, sizeof(*sources));
	names = calloc(nsrc + 1, sizeof(*names));
	argv = calloc(2 * nsrc + 6, sizeof(*argv));
	text = calloc(2 * nsrc + 1, sizeof(*text));
	fyai_error_check(ctx, given && sources && names && argv && text, out,
			 "view cp: could not allocate the path list");
	fy_foreach(argument, list)
		given[i++] = argument;
	/* The side that names a view is the view; the other is the project. */
	cp.to_view = view_spec_split(given[nsrc], view, sizeof(view), &tail);
	if (!cp.to_view) {
		tail = given[nsrc];
		named = view_spec_split(given[0], view, sizeof(view), &path);
		if (!named) {
			fyai_error(ctx, "view cp: name the view as NAME:PATH on one side");
			goto out;
		}
	}
	for (i = 0; i < nsrc; i++) {
		named = view_spec_split(given[i], other, sizeof(other), &path);
		if (named == cp.to_view || (named && strcmp(view, other))) {
			fyai_error(ctx, "view cp: copy between one view and the project");
			goto out;
		}
		path = named ? path : given[i];
		if (!fyai_view_fs_path(path, text[i], sizeof(text[i]))) {
			fyai_error(ctx, "view cp: '%s' is not a path of %s", path,
				   named ? "a view" : "the project");
			goto out;
		}
		sources[i] = text[i];
	}
	/*
	 * A destination that ends in a slash, or is the top of the project or of the view
	 * (".", "./"), is a directory. So is "dir/.", as it is for cp.
	 */
	length = strlen(tail);
	directory = !length || tail[length - 1] == '/';
	if (view_dest_is_top(tail)) {
		directory = true;
		length = 0;
	} else if (length >= 2 && !strcmp(tail + length - 2, "/.")) {
		directory = true;
		if (length >= sizeof(dest)) {
			fyai_error(ctx, "view cp: '%s' is not a path", tail);
			goto out;
		}
		memcpy(dest, tail, length - 1);
		dest[length - 1] = '\0';
		tail = dest;
	}
	if (length && !fyai_view_fs_path(tail, leaf, sizeof(leaf))) {
		fyai_error(ctx, "view cp: '%s' is not a path", tail);
		goto out;
	}
	if (!length)
		*leaf = '\0';
	if (!directory && nsrc > 1) {
		fyai_error(ctx, "view cp: the destination of several paths ends in a slash");
		goto out;
	}
	for (i = 0; i < nsrc; i++) {
		if (directory) {
			path = strrchr(sources[i], '/');
			path = path ? path + 1 : sources[i];
			if (snprintf(text[nsrc + i], sizeof(text[0]), "%s%s%s", leaf, *leaf ? "/" : "",
				     path) >= (int)sizeof(text[0]) ||
			    !fyai_view_fs_path(text[nsrc + i], text[nsrc + i], sizeof(text[0]))) {
				fyai_error(ctx, "view cp: '%s' cannot be copied there", sources[i]);
				goto out;
			}
		} else {
			strcpy(text[nsrc + i], leaf);
		}
		names[i] = text[nsrc + i];
	}
	cp.sources = (const char *const *)sources;
	cp.names = (const char *const *)names;
	cp.count = nsrc;
	job.start = view_cp_start;
	job.finish = view_cp_finish;
	job.arg = &cp;
	i = 0;
	argv[i++] = "fyai";
	argv[i++] = "__view-fs";
	argv[i++] = cp.to_view ? "unpack" : "pack";
	if (!cp.to_view) {
		argv[i++] = "--";
		/* The helper packs from the view: a source and the name that the project gives it. */
		for (length = 0; length < nsrc; length++) {
			argv[i++] = sources[length];
			argv[i++] = names[length];
		}
		job.record = false;
	}
	job.argv = (char *const *)argv;
	if (view_run_job(ctx, view, &job)) {
		/* The side in this process is the cause only when the helper did not fail first. */
		if (job.exit_code)
			fyai_error(ctx, "view '%s': the copy failed", view);
		else if (cp.rc)
			fyai_error(ctx, "view cp: %s: %s", *cp.error ? cp.error : "the copy",
				   strerror(cp.error_number));
		goto out;
	}
	if (job.exit_code) {
		fyai_error(ctx, "view '%s': the copy failed", view);
		goto out;
	}
	rc = 0;
out:
	free(given);
	free(sources);
	free(names);
	free(argv);
	free(text);
	return rc;
}

int fyai_cmd_view_rm(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	fy_generic list = fy_get(call->args, "paths", fy_seq_empty);
	struct view_job job = { .record = true };
	const char **given = NULL, **argv = NULL, *argument, *path;
	char (*text)[PATH_MAX] = NULL, view[PATH_MAX], other[PATH_MAX];
	size_t count = fy_len(list), i = 0, j, n;
	bool *done = NULL;
	int rc = -1;

	*result = fy_invalid;
	given = calloc(count + 1, sizeof(*given));
	argv = calloc(count + 6, sizeof(*argv));
	text = calloc(count + 1, sizeof(*text));
	done = calloc(count + 1, sizeof(*done));
	fyai_error_check(ctx, given && argv && text && done, out,
			 "view rm: could not allocate the path list");
	fy_foreach(argument, list)
		given[i++] = argument;
	/* Every path names its view: a path with no view would be one of the project. */
	for (i = 0; i < count; i++) {
		if (!view_spec_split(given[i], view, sizeof(view), &path) ||
		    !fyai_view_fs_path(path, text[i], sizeof(text[i]))) {
			fyai_error(ctx, "view rm: '%s' is not NAME:PATH of a view", given[i]);
			goto out;
		}
	}
	for (i = 0; i < count; i++) {
		if (done[i])
			continue;
		view_spec_split(given[i], view, sizeof(view), &path);
		n = 0;
		argv[n++] = "fyai";
		argv[n++] = "__view-fs";
		argv[n++] = "rm";
		if (fyai_cmd_arg_bool(call, "force"))
			argv[n++] = "--force";
		argv[n++] = "--";
		/* The paths of one view go in one run. */
		for (j = i; j < count; j++) {
			if (done[j] || !view_spec_split(given[j], other, sizeof(other), &path) ||
			    strcmp(view, other))
				continue;
			argv[n++] = text[j];
			done[j] = true;
		}
		memset(&job, 0, sizeof(job));
		job.record = true;
		job.argv = (char *const *)argv;
		if (view_run_job(ctx, view, &job))
			goto out;
		if (job.exit_code) {
			fyai_error(ctx, "view '%s': the paths were not removed", view);
			goto out;
		}
	}
	rc = 0;
out:
	free(given);
	free(argv);
	free(text);
	free(done);
	return rc;
}

/* A row of `view ls`: the object that a directory entry names, in its manifest. */
static fy_generic view_ls_row(struct fy_generic_builder *gb, const char *view, const char *dir,
			      const char *name, const struct fyai_mobject *object)
{
	char mode[16];

	snprintf(mode, sizeof(mode), "%04o", object->meta.mode & 07777);
	return fy_mapping(gb, "view", fy_value(gb, view),
			  "dir", fy_value(gb, *dir ? dir : "/"),
			  "name", fy_value(gb, name),
			  "kind", object->kind == FYAI_PROJECT_DIRECTORY ? "dir" :
				  object->kind == FYAI_PROJECT_SYMLINK ? "link" : "file",
			  "mode", fy_value(gb, mode),
			  "size", (long long)(object->kind == FYAI_PROJECT_FILE ? object->blob.size :
					      object->kind == FYAI_PROJECT_SYMLINK ?
						      object->target_length : 0),
			  "mtime", object->meta.mtime_sec);
}

struct view_ls_entry {
	char name[NAME_MAX + 1];
	struct fyai_mobject object;
};

static int view_ls_compare(const void *a, const void *b)
{
	return strcmp(((const struct view_ls_entry *)a)->name, ((const struct view_ls_entry *)b)->name);
}

/*
 * The path of a view as ls reads it: the root is NAME, NAME:/, NAME:. and the paths
 * that lead to it. A leading slash is the root of the view, never of the host.
 */
static bool view_ls_path(const char *in, char *out, size_t size)
{
	while (*in == '/' || !strncmp(in, "./", 2))
		in += *in == '/' ? 1 : 2;
	if (!*in || !strcmp(in, "."))
		return !(*out = '\0') && size;
	return fyai_view_fs_path(in, out, size);
}

/* Append a name of a directory with its object, for the sort. */
static int view_ls_add(struct view_ls_entry **list, size_t *count, size_t *capacity,
		       const char *name, size_t length, const struct fyai_mobject *object)
{
	struct view_ls_entry *grown;

	if (length > NAME_MAX)
		return 0;
	if (*count == *capacity) {
		grown = realloc(*list, (*capacity ? *capacity * 2 : 32) * sizeof(**list));
		if (!grown)
			return -1;
		*list = grown;
		*capacity = *capacity ? *capacity * 2 : 32;
	}
	memcpy((*list)[*count].name, name, length);
	(*list)[*count].name[length] = '\0';
	(*list)[*count].object = *object;
	(*count)++;
	return 0;
}

/*
 * List what a view holds at the paths of its arguments, from the result that it
 * recorded: nothing is mounted. A directory lists its entries, sorted by name, and a
 * file is itself. A name that starts with a dot is listed only with --all, which also
 * lists . and .. as ls does.
 */
int fyai_cmd_view_ls(struct fyai_cmd_call *call, fy_generic *result)
{
	struct fyai_ctx *ctx = fyai_cmd_call_ctx(call);
	fy_generic list = fy_get(call->args, "paths", fy_seq_empty), rows;
	bool all = fyai_cmd_arg_bool(call, "all");
	struct fyai_manifest manifest;
	struct fyai_mobject object, child;
	struct fyai_mdir directory;
	struct fyai_project_entry entry;
	struct view_ls_entry *entries = NULL;
	struct view_state state;
	const char *argument, *tail, *slash;
	char view[PATH_MAX], path[PATH_MAX], parent[PATH_MAX], name[NAME_MAX + 2];
	size_t count, capacity, i;
	int rc = -1;

	rows = fy_sequence(call->gb);
	fy_foreach(argument, list) {
		memset(&state, 0, sizeof(state));
		memset(&manifest, 0, sizeof(manifest));
		count = capacity = 0;
		/* A name alone is the root of the view. */
		if (!view_spec_split(argument, view, sizeof(view), &tail)) {
			if (!view_spec_name_valid(argument, strlen(argument))) {
				fyai_error(ctx, "view ls: '%s' is not NAME[:PATH] of a view", argument);
				goto out;
			}
			snprintf(view, sizeof(view), "%s", argument);
			tail = "";
		}
		/* The root has the empty path in a manifest. */
		if (!view_ls_path(tail, path, sizeof(path))) {
			fyai_error(ctx, "view ls: '%s' is not a path of a view", tail);
			goto out;
		}
		if (view_state_resolve(ctx, view, &state))
			goto out;
		if (fyai_fsview_manifest_open(state.storage, state.reference, &manifest))
			goto out;
		if (!fyai_manifest_lookup(&manifest, (const unsigned char *)path, strlen(path), &object,
					  NULL)) {
			fyai_error(ctx, "view ls: '%s' has no %s", view, *path ? path : "files");
			goto out;
		}
		if (object.kind != FYAI_PROJECT_DIRECTORY) {
			slash = strrchr(path, '/');
			snprintf(parent, sizeof(parent), "%.*s", slash ? (int)(slash - path) : 0, path);
			rows = fy_append(call->gb, rows,
					 view_ls_row(call->gb, view, parent, slash ? slash + 1 : path, &object));
			fyai_manifest_close(&manifest);
			continue;
		}
		if (all) {
			slash = strrchr(path, '/');
			snprintf(parent, sizeof(parent), "%.*s", slash ? (int)(slash - path) : 0, path);
			child = object;
			/* The parent of the root is the root. */
			if (*path && !fyai_manifest_lookup(&manifest, (const unsigned char *)parent,
							   strlen(parent), &child, NULL))
				child = object;
			if (view_ls_add(&entries, &count, &capacity, ".", 1, &object) ||
			    view_ls_add(&entries, &count, &capacity, "..", 2, &child)) {
				fyai_error(ctx, "view ls: out of memory");
				goto out;
			}
		}
		if (!fyai_mdir_open(&object, &directory)) {
			while (fyai_mdir_next(&directory, &entry)) {
				if (!all && entry.name_length && entry.name[0] == '.')
					continue;
				if (!fyai_manifest_find(&manifest, entry.digest, &child))
					continue;
				if (view_ls_add(&entries, &count, &capacity, (const char *)entry.name,
						entry.name_length, &child)) {
					fyai_error(ctx, "view ls: out of memory");
					goto out;
				}
			}
		}
		qsort(entries, count, sizeof(*entries), view_ls_compare);
		for (i = 0; i < count; i++) {
			snprintf(name, sizeof(name), "%s%s", entries[i].name,
				 entries[i].object.kind == FYAI_PROJECT_DIRECTORY &&
				 strcmp(entries[i].name, ".") && strcmp(entries[i].name, "..") ?
					 "/" : "");
			rows = fy_append(call->gb, rows,
					 view_ls_row(call->gb, view, path, name, &entries[i].object));
		}
		free(entries);
		entries = NULL;
		fyai_manifest_close(&manifest);
		memset(&manifest, 0, sizeof(manifest));
	}
	*result = rows;
	rc = 0;
out:
	free(entries);
	if (rc)
		fyai_manifest_close(&manifest);
	return rc;
}

static fy_generic view_mount_record(struct fy_generic_builder *gb, const char *path,
				    const struct fyai_fsview_mount *identity)
{
	return fy_mapping(gb, "path", fy_value(gb, path), "readonly", true, "namespace_device",
			  (long long)identity->namespace_device, "namespace_inode",
			  (long long)identity->namespace_inode, "mount_id",
			  (long long)identity->mount_id, "cover_id", (long long)identity->cover_id,
			  "root_inode", (long long)identity->root_inode);
}

static int view_mount_paths(fy_generic view, struct fyai_fsview *spec)
{
	fy_generic project, runtime, storage;

	project = fy_get(view, "project", fy_invalid);
	runtime = fy_get(view, "runtime", fy_invalid);
	storage = fy_get(view, "storage", fy_invalid);
	if (!fy_is_string(project) || !fy_is_string(runtime) || !fy_is_string(storage)) {
		errno = EINVAL;
		return -1;
	}
	/* Cast pointers name arena members, not local generic copies. */
	spec->project = fy_get(view, "project", "");
	spec->runtime = fy_get(view, "runtime", "");
	spec->storage = fy_get(view, "storage", "");
	spec->baseline = fy_get(view, "baseline", fy_invalid);
	if (!fy_equal(fy_get(spec->baseline, "version", fy_invalid),
		      (long long)FYAI_FSVIEW_SNAPSHOT_VERSION)) {
		errno = ENOTSUP;
		return -1;
	}
	spec->lazy = fy_equal(fy_get(view, "durability", "durable"), "lazy");
	spec->metacopy = fy_equal(fy_get(view, "materialization", fy_invalid), "metacopy");
	return 0;
}

int fyai_cmd_view_remove(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *name = fyai_cmd_arg_str(call, "name");
	struct fyai_fsview spec = { 0 };
	fy_generic view;
	const char *lockpath;
	int lock = -1, rc, saved;

	if (view_writable(fyai_cmd_call_ctx(call)))
		return -1;
	view = view_find(fyai_cmd_call_ctx(call), name);
	if (!fy_is_mapping(view)) {
		fyai_error(fyai_cmd_call_ctx(call), "view '%s' does not exist", name);
		return -1;
	}
	if (fy_is_valid(fy_get(view, "mount", fy_invalid))) {
		fyai_error(fyai_cmd_call_ctx(call), "view '%s' is mounted; unmount it first", name);
		return -1;
	}
	rc = view_mount_paths(view, &spec);
	if (rc)
		goto out;
	lockpath = fy_sprintfa("%s/lock", spec.runtime);
	lock = open(lockpath, O_RDWR | O_NOFOLLOW | O_CLOEXEC);
	if (lock < 0 && errno != ENOENT) {
		rc = -1;
		goto out;
	}
	if (lock >= 0 && flock(lock, LOCK_EX | LOCK_NB)) {
		rc = -1;
		goto out;
	}
	/* Retained branch history can still name this runtime and its CAS
	 * objects. */
	rc = view_save(fyai_cmd_call_ctx(call), name, fy_invalid);
	if (!rc)
		*result = fy_mapping(call->gb, "name", fy_value(call->gb, name), "removed", true);
out:
	saved = errno;
	if (lock >= 0)
		close(lock);
	if (rc)
		fyai_error(fyai_cmd_call_ctx(call), "view '%s': cannot remove: %s", name, strerror(saved));
	return rc ? -1 : 0;
}

int fyai_cmd_view_sync(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *name = fyai_cmd_arg_str(call, "name");
	struct fyai_fsview spec = { 0 };
	fy_generic view;
	char error[PATH_MAX] = "";
	const char *lockpath;
	int lock = -1, rc, saved;

	if (view_writable(fyai_cmd_call_ctx(call)))
		return -1;
	view = view_find(fyai_cmd_call_ctx(call), name);
	if (!fy_is_mapping(view)) {
		fyai_error(fyai_cmd_call_ctx(call), "view '%s' does not exist", name);
		return -1;
	}
	rc = view_mount_paths(view, &spec);
	if (rc)
		goto out;
	lockpath = fy_sprintfa("%s/lock", spec.runtime);
	lock = open(lockpath, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (lock < 0) {
		rc = -1;
		goto out;
	}
	rc = flock(lock, LOCK_EX | LOCK_NB);
	if (rc)
		goto out;
	rc = view_recover(fyai_cmd_call_ctx(call), &view, &spec, error, sizeof(error));
	if (!rc)
		rc = fyai_fsview_sync_backing(spec.runtime, spec.storage);
	if (rc)
		goto out;
	view = fy_assoc(fyai_cmd_call_ctx(call)->arena->gb, view, "synchronized", true);
	rc = view_save(fyai_cmd_call_ctx(call), name, view);
	if (!rc)
		*result = view_summary(call->gb, name, view);
out:
	saved = errno;
	if (lock >= 0)
		close(lock);
	if (rc)
		fyai_error(fyai_cmd_call_ctx(call), "view '%s': cannot synchronize%s%s: %s", name,
			   *error ? " at " : "", error, fyai_project_strerror(saved));
	return rc ? -1 : 0;
}

static bool view_path_contains(const char *parent, const char *path)
{
	size_t length = strlen(parent);

	return !strncmp(parent, path, length) && (!path[length] || path[length] == '/');
}

int fyai_cmd_view_mount(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *name = fyai_cmd_arg_str(call, "name");
	const char *target = fyai_cmd_arg_str(call, "path");
	struct fyai_fsview spec = { 0 };
	struct fyai_fsview_mount identity = { 0 };
	fy_generic view, updated;
	char *resolved = NULL, error[PATH_MAX] = "";
	const char *lockpath;
	struct dirent *entry;
	DIR *directory = NULL;
	int lock = -1, rc = -1, saved;
	bool complete = false, mounted = false;

	if (view_writable(fyai_cmd_call_ctx(call)))
		return -1;
	view = view_find(fyai_cmd_call_ctx(call), name);
	if (!fy_is_mapping(view)) {
		fyai_error(fyai_cmd_call_ctx(call), "view '%s' does not exist", name);
		return -1;
	}
	if (fy_is_valid(fy_get(view, "mount", fy_invalid))) {
		fyai_error(fyai_cmd_call_ctx(call), "view '%s' is already mounted; unmount it first", name);
		return -1;
	}
	rc = view_mount_paths(view, &spec);
	if (rc)
		goto out;
	rc = mkdir(target, 0700);
	if (rc && errno != EEXIST)
		goto out;
	resolved = realpath(target, NULL);
	if (!resolved)
		goto out;
	if (view_path_contains(spec.project, resolved) ||
	    view_path_contains(resolved, spec.project) ||
	    view_path_contains(spec.storage, resolved) ||
	    view_path_contains(resolved, spec.storage) ||
	    view_path_contains(fyai_cmd_call_ctx(call)->cfg->arena_dir, resolved) ||
	    view_path_contains(resolved, fyai_cmd_call_ctx(call)->cfg->arena_dir)) {
		errno = EINVAL;
		goto out;
	}
	directory = opendir(resolved);
	if (!directory)
		goto out;
	for (;;) {
		errno = 0;
		entry = readdir(directory);
		if (!entry) {
			if (errno)
				goto out;
			break;
		}
		if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..")) {
			errno = ENOTEMPTY;
			goto out;
		}
	}
	closedir(directory);
	directory = NULL;
	lockpath = fy_sprintfa("%s/lock", spec.runtime);
	lock = open(lockpath, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (lock < 0)
		goto out;
	rc = flock(lock, LOCK_EX | LOCK_NB);
	if (rc)
		goto out;
	rc = view_recover(fyai_cmd_call_ctx(call), &view, &spec, error, sizeof(error));
	if (rc)
		goto out;
	rc = fyai_fsview_mount(&spec, resolved, &identity);
	if (rc)
		goto out;
	mounted = true;
	updated = fy_assoc(fyai_cmd_call_ctx(call)->arena->gb, view, "mount",
			   view_mount_record(fyai_cmd_call_ctx(call)->arena->gb, resolved, &identity));
	updated = fy_assoc(fyai_cmd_call_ctx(call)->arena->gb, updated, "state", "mounted");
	rc = view_save(fyai_cmd_call_ctx(call), name, updated);
	if (rc)
		goto out;
	*result = view_summary(call->gb, name, updated);
	complete = true;
out:
	saved = errno;
	if (mounted && !complete)
		fyai_fsview_unmount(&spec, resolved, &identity);
	if (directory)
		closedir(directory);
	if (lock >= 0)
		close(lock);
	if (!complete) {
		if (saved == EPERM || saved == EACCES)
			fyai_error(fyai_cmd_call_ctx(call),
				   "view '%s': mount at '%s' requires mount "
				   "privileges in the current namespace; for "
				   "rootless inspection start unshare -Urnm "
				   "sh: %s",
				   name, target, strerror(saved));
		else
			fyai_error(fyai_cmd_call_ctx(call), "view '%s': cannot mount at '%s'%s%s: %s", name,
				   target, *error ? " at " : "", error, fyai_project_strerror(saved));
	}
	free(resolved);
	return complete ? 0 : -1;
}

int fyai_cmd_view_unmount(struct fyai_cmd_call *call, fy_generic *result)
{
	const char *name = fyai_cmd_arg_str(call, "name");
	struct fyai_fsview spec = { 0 };
	struct fyai_fsview_mount identity;
	fy_generic view, mount, updated, path;
	const char *lockpath;
	int lock = -1, rc = -1, saved;
	bool complete = false;

	if (view_writable(fyai_cmd_call_ctx(call)))
		return -1;
	view = view_find(fyai_cmd_call_ctx(call), name);
	mount = fy_get(view, "mount", fy_invalid);
	path = fy_get(mount, "path", fy_invalid);
	if (!fy_is_mapping(view) || !fy_is_mapping(mount) || !fy_is_string(path)) {
		fyai_error(fyai_cmd_call_ctx(call), "view '%s' has no recorded mount", name);
		return -1;
	}
	rc = view_mount_paths(view, &spec);
	if (rc)
		goto out;
	identity = (struct fyai_fsview_mount){
		.namespace_device = fy_get(mount, "namespace_device", 0LL),
		.namespace_inode = fy_get(mount, "namespace_inode", 0LL),
		.mount_id = fy_get(mount, "mount_id", 0LL),
		.cover_id = fy_get(mount, "cover_id", 0LL),
		.root_inode = fy_get(mount, "root_inode", 0LL),
	};
	if (!identity.mount_id || !identity.namespace_inode || !identity.root_inode) {
		errno = EINVAL;
		goto out;
	}
	lockpath = fy_sprintfa("%s/lock", spec.runtime);
	lock = open(lockpath, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (lock < 0)
		goto out;
	rc = flock(lock, LOCK_EX | LOCK_NB);
	if (rc)
		goto out;
	rc = fyai_fsview_unmount(&spec, fy_castp(&path, ""), &identity);
	if (rc) {
		saved = errno;
		if (identity.cover_id != (uint64_t)fy_get(mount, "cover_id", 0LL)) {
			updated = fy_assoc(
				fyai_cmd_call_ctx(call)->arena->gb, view, "mount",
				view_mount_record(fyai_cmd_call_ctx(call)->arena->gb, fy_castp(&path, ""), &identity));
			view_save(fyai_cmd_call_ctx(call), name, updated);
		}
		errno = saved;
		goto out;
	}
	updated = fy_disassoc(fyai_cmd_call_ctx(call)->arena->gb, view, "mount");
	updated = fy_assoc(fyai_cmd_call_ctx(call)->arena->gb, updated, "state", "ready");
	rc = view_save(fyai_cmd_call_ctx(call), name, updated);
	if (rc)
		goto out;
	*result = view_summary(call->gb, name, updated);
	complete = true;
out:
	saved = errno;
	if (lock >= 0)
		close(lock);
	if (!complete)
		fyai_error(fyai_cmd_call_ctx(call),
			   "view '%s': cannot unmount the recorded inspection "
			   "mount: %s",
			   name, strerror(saved));
	return complete ? 0 : -1;
}

/* A short account of the change, for the parent of an isolated agent. */
static char *view_run_summary(struct fyai_ctx *ctx, const struct fyai_view_run *run, fy_generic result)
{
	struct fy_generic_builder_cfg builder_cfg = { 0 };
	struct fy_generic_builder *gb = NULL;
	struct fyai_manifest manifests[2] = { 0 };
	struct fyai_ignore_spec ignore;
	struct fyai_ignore_tree *tree;
	fy_generic changes, row;
	FILE *text;
	const char *path;
	char *out = NULL;
	size_t count = 0, listed = 0, size = 0;

	gb = fy_generic_builder_create(&builder_cfg);
	fyai_error_check(ctx, gb, out, "could not make a builder for the change summary");
	if (fyai_fsview_manifest_open(run->spec.storage, run->spec.baseline, &manifests[0]) ||
	    fyai_fsview_manifest_open(run->spec.storage, result, &manifests[1]))
		goto out;
	changes = fyai_manifest_diff(gb, &manifests[0], &manifests[1]);
	if (!fy_is_sequence(changes))
		goto out;
	/* The summary faces the user and the agent that started the run, as the diff does. */
	tree = view_ignore_tree(ctx, gb, run->spec.project, &ignore);
	changes = view_changes_visible(gb, tree, changes);
	fyai_ignore_tree_close(tree);
	fy_foreach(row, changes)
		count += strcmp(fy_get(row, "path", ""), ".") != 0;
	if (!count) {
		out = strdup("no files changed");
		goto out;
	}
	text = open_memstream(&out, &size);
	if (!text)
		goto out;
	fprintf(text, "%zu path%s changed:", count, count == 1 ? "" : "s");
	fy_foreach(row, changes) {
		path = fy_get(row, "path", "");
		if (!strcmp(path, "."))
			continue;
		if (listed == VIEW_RUN_LISTED)
			break;
		fprintf(text, "\n  %s %s", fy_get(row, "status", ""), path);
		listed++;
	}
	if (count > listed)
		fprintf(text, "\n  ... and %zu more", count - listed);
	if (fclose(text)) {
		free(out);
		out = NULL;
	}
out:
	if (gb)
		fy_generic_builder_destroy(gb);
	fyai_manifest_close(&manifests[0]);
	fyai_manifest_close(&manifests[1]);
	return out;
}

/* Open an already-stored view @name for execution without re-capturing. */
static int view_run_open_stored(struct fyai_ctx *ctx, const char *name, struct fyai_view_run **out)
{
	struct fyai_view_run *run;
	char error[PATH_MAX] = "";
	int rc, saved;

	run = calloc(1, sizeof(*run));
	if (!run) {
		fyai_error_check(ctx, run, err, "could not allocate the view run of '%s'", name);
err:
		return -1;
	}
	run->lock = -1;
	run->name = strdup(name);
	rc = view_open_run(ctx, name, run, error, sizeof(error));
	if (rc) {
		saved = errno;
		if (rc == -2)
			fyai_error(ctx, "view '%s': cannot prepare execution%s%s: %s", name,
				   *error ? " at " : "", error, fyai_project_strerror(saved));
		goto fail;
	}
	run->started = true;
	run->spec.agent = true;
	run->spec.profile_mounts = ctx->cfg->enable_sandbox;
	/*
	 * A runtime that runs its model connection itself gets what that needs.
	 * Under the credential transport the transport runs it.
	 */
	if (!ctx->transport->client &&
	    fyai_agent_runtime_grants(ctx, &run->grant, &run->spec.grant_n))
		goto fail;
	run->spec.grant = run->grant;
	*out = run;
	return 0;
fail:
	if (run->started)
		view_save(ctx, name, fy_assoc(ctx->arena->gb, run->view, "state", "incomplete"));
	view_run_release(run);
	free(run);
	return -1;
}

int fyai_view_run_begin(struct fyai_ctx *ctx, const char *name, struct fyai_view_run **out)
{
	struct fyai_view_request request = { .ctx = ctx, .name = name, .progress = false };
	fy_generic record;
	char *root = NULL;
	int rc;

	request.replace = fy_is_mapping(view_find(ctx, name));
	if (!request.replace) {
		root = ctx->cfg->view.project ? strdup(ctx->cfg->view.project) :
		       fyai_discover_project_root();
		request.project = root ? root : ".";
	}
	rc = fyai_view_capture(&request, &record);
	free(root);
	if (rc)
		return -1;
	return view_run_open_stored(ctx, name, out);
}

const struct fyai_fsview *fyai_view_run_spec(const struct fyai_view_run *run)
{
	return &run->spec;
}

const char *fyai_view_run_name(const struct fyai_view_run *run)
{
	return run->name;
}

int fyai_view_run_finish(struct fyai_ctx *ctx, struct fyai_view_run *run, char **summary)
{
	fy_generic snapshot, updated;
	char error[PATH_MAX] = "";
	int saved;

	*summary = NULL;
	snapshot = fyai_fsview_snapshot(ctx->arena->gb, &run->spec, error, sizeof(error));
	if (!fy_is_valid(snapshot)) {
		saved = errno;
		view_save(ctx, run->name, fy_assoc(ctx->arena->gb, run->view, "state", "incomplete"));
		fyai_error(ctx, "view '%s': cannot capture the result%s%s: %s", run->name,
			   *error ? " at " : "", error, fyai_project_strerror(saved));
		return -1;
	}
	updated = fy_assoc(ctx->arena->gb, run->view, "result", snapshot);
	updated = fy_assoc(ctx->arena->gb, updated, "state", "ready");
	updated = fy_assoc(ctx->arena->gb, updated, "synchronized", (bool)!run->spec.lazy);
	if (view_save(ctx, run->name, updated))
		return -1;
	*summary = view_run_summary(ctx, run, snapshot);
	return 0;
}

void fyai_view_run_free(struct fyai_view_run *run)
{
	if (!run)
		return;
	view_run_release(run);
	free(run);
}

/*
 * Record the result of the live view as it is now, for a command that compares or
 * applies it. The state of the record stays what it is: the session still runs.
 */
static int view_run_checkpoint(struct fyai_ctx *ctx, struct fyai_view_run *run)
{
	char error[PATH_MAX] = "";
	fy_generic snapshot, updated;
	int saved;

	snapshot = fyai_fsview_snapshot(ctx->arena->gb, &run->spec, error, sizeof(error));
	if (!fy_is_valid(snapshot)) {
		saved = errno;
		fyai_error(ctx, "view '%s': cannot capture the result%s%s: %s", run->name,
			   *error ? " at " : "", error, fyai_project_strerror(saved));
		return -1;
	}
	updated = fy_assoc(ctx->arena->gb, run->view, "result", snapshot);
	if (view_save(ctx, run->name, updated))
		return -1;
	run->view = updated;
	return 0;
}

/* Rows of a reply beyond this are counted, not sent: a datagram is bounded. */
#define VIEW_SESSION_ROWS 300

/* Reply to the session with the cause that the diagnostics hold, and clear them. */
static fy_generic view_session_failure(struct fyai_ctx *ctx, struct fy_generic_builder *gb, long long seq,
				       const char *fallback)
{
	char *why = fyai_diag_string(fyai_ctx_diag(ctx));
	fy_generic reply = fyai_ctl_reply_error(gb, seq, why && *why ? why : fallback);

	free(why);
	fyai_diag_reset(fyai_ctx_diag(ctx));
	return reply;
}

/* push: apply the changes of the view to the project, as `view apply` does. */
static fy_generic view_session_push(struct view_session_link *link, struct fy_generic_builder *gb,
				    fy_generic m)
{
	struct fyai_ctx *ctx = view_session_link_ctx(link);
	long long seq = fy_get(m, "seq", 0LL);
	fy_generic list = fy_get(m, "paths", fy_seq_empty), path, result, rows, kept;
	const char **paths = NULL;
	size_t count = 0, n = fy_len(list), i = 0;
	int status = ctx->cfg->exit_status;
	bool dry = fy_get(m, "dry_run", false);
	int rc;

	if (n) {
		paths = calloc(n, sizeof(*paths));
		if (!paths)
			return fyai_ctl_reply_error(gb, seq, "out of memory");
		fy_foreach(path, list)
			paths[count++] = fy_castp(&path, "");
	}
	rc = view_run_checkpoint(ctx, link->run);
	if (!rc)
		rc = fyai_view_pull(ctx, gb, link->run->name, NULL, paths, count,
				    NULL, dry ? FYAI_VIEW_PULL_DRY_RUN : FYAI_VIEW_PULL_APPLY, &result);
	free(paths);
	/* A conflict is an outcome to read; it does not end the supervisor with a status. */
	ctx->cfg->exit_status = status;
	if (rc)
		return view_session_failure(ctx, gb, seq, "cannot apply the view to the project");
	rows = fy_get(result, "changes", fy_seq_empty);
	if (fy_len(rows) > VIEW_SESSION_ROWS) {
		kept = fy_sequence(gb);
		fy_foreach(path, rows)
			if (i++ < VIEW_SESSION_ROWS)
				kept = fy_append(gb, kept, path);
		result = fy_assoc(gb, result, "changes", kept);
		result = fy_assoc(gb, result, "more", (long long)(fy_len(rows) - VIEW_SESSION_ROWS));
	}
	return fy_assoc(gb, fyai_ctl_reply_ok(gb, seq), "result", result);
}

/*
 * pull: replace the view with a fresh capture of the project, and start the session
 * again on it. The replacement drops what the view holds that the project does
 * not, so it is refused when a push would still write or conflict, unless the user
 * said to discard it. What is pushed already is not lost.
 */
static fy_generic view_session_pull(struct view_session_link *link, struct fy_generic_builder *gb,
				    fy_generic m)
{
	struct fyai_ctx *ctx = view_session_link_ctx(link);
	long long seq = fy_get(m, "seq", 0LL), pending;
	int status = ctx->cfg->exit_status;
	fy_generic result;
	int rc;

	if (!fy_get(m, "discard", false)) {
		rc = view_run_checkpoint(ctx, link->run);
		if (!rc)
			rc = fyai_view_pull(ctx, gb, link->run->name, NULL, NULL, 0,
					    NULL, FYAI_VIEW_PULL_DRY_RUN, &result);
		ctx->cfg->exit_status = status;
		if (rc)
			return view_session_failure(ctx, gb, seq, "cannot compare the view with the project");
		pending = fy_get(result, "applied", 0LL) + fy_get(result, "conflicts", 0LL);
		if (pending)
			return fyai_ctl_reply_error(gb, seq, fy_gb_intern_string(gb, fy_sprintfa(
				"%lld path%s of the session would be dropped, because the project does "
				"not have them: push them first, or pull --discard", pending,
				pending == 1 ? "" : "s")));
	}
	link->restart = true;
	fyai_diag_tracef(fyai_ctx_diag(ctx),
			 "session", "pull accepted: the session starts again");
	return fy_assoc(gb, fyai_ctl_reply_ok(gb, seq), "result", fy_mapping(gb, "restart", true));
}

/*
 * restart: the session changes its profile and starts again. The changes of the
 * view go into the project first, and only when none conflicts: a conflict
 * refuses the request and changes nothing. @view says whether the new session
 * runs in a view; without one the supervisor starts fyai again outside it.
 */
static fy_generic view_session_restart(struct view_session_link *link, struct fy_generic_builder *gb,
				       fy_generic m)
{
	struct fyai_ctx *ctx = view_session_link_ctx(link);
	long long seq = fy_get(m, "seq", 0LL), conflicts;
	int status = ctx->cfg->exit_status;
	fy_generic result;
	int rc, pass;

	rc = view_run_checkpoint(ctx, link->run);
	for (pass = 0; !rc && pass < 2; pass++) {
		/* Look first: a conflict must stop the request before anything is written. */
		rc = fyai_view_pull(ctx, gb, link->run->name, NULL, NULL, 0,
				    NULL, pass ? FYAI_VIEW_PULL_APPLY : FYAI_VIEW_PULL_DRY_RUN, &result);
		ctx->cfg->exit_status = status;
		if (rc)
			break;
		conflicts = fy_get(result, "conflicts", 0LL);
		if (conflicts)
			return fyai_ctl_reply_error(gb, seq, fy_gb_intern_string(gb, fy_sprintfa(
				"the view cannot apply cleanly: %lld path%s of the session conflict "
				"with the project; `/session push` shows them; resolve them first",
				conflicts, conflicts == 1 ? "" : "s")));
	}
	if (rc)
		return view_session_failure(ctx, gb, seq, "cannot apply the view to the project");
	link->restart = true;
	link->leave = !fy_get(m, "view", true);
	fyai_diag_tracef(fyai_ctx_diag(ctx),
			"session", "restart accepted: view %d", (int)!link->leave);
	return fy_assoc(gb, fyai_ctl_reply_ok(gb, seq), "result", fy_mapping(gb, "restart", true));
}

/*
 * Handle supervisor "checkpoint" request: snapshot the view and return its
 * manifest result, storage path, and runtime id ("view") so the branch
 * checkpoint pairs files with conversation state and detects view mismatch.
 */
static fy_generic view_session_checkpoint(struct view_session_link *link,
					  struct fy_generic_builder *gb, fy_generic m)
{
	struct fyai_ctx *ctx = view_session_link_ctx(link);
	long long seq = fy_get(m, "seq", 0LL);
	fy_generic state;

	if (view_run_checkpoint(ctx, link->run))
		return view_session_failure(ctx, gb, seq, "cannot capture the view");
	state = fy_get(link->run->view, "result", fy_invalid);
	state = fy_assoc(gb, state, "storage", fy_get(link->run->view, "storage", ""));
	state = fy_assoc(gb, state, "view", fy_get(link->run->view, "runtime", ""));
	return fy_assoc(gb, fyai_ctl_reply_ok(gb, seq), "result", state);
}

static enum fyai_event_action view_session_request(const struct fyai_event *ev)
{
	struct view_session_link *link = ev->userdata;
	struct fy_generic_builder_cfg cfg = { .flags = FYGBCF_SCOPE_LEADER };
	struct fy_generic_builder *gb;
	fy_generic m, reply, opv;
	const char *op;
	int rc;

	gb = fy_generic_builder_create(&cfg);
	if (!gb)
		return FYAIEA_CONTINUE;
	rc = fyai_ctl_recv(link->fd[0], gb, &m, NULL);
	if (rc == -EAGAIN) {
		fy_generic_builder_destroy(gb);
		return FYAIEA_CONTINUE;
	}
	if (rc) {
		/* The session ended or sent what is not a request: stop listening. */
		if (link->source) {
			fyai_event_source_remove(link->source);
			link->source = NULL;
		}
		fy_generic_builder_destroy(gb);
		return FYAIEA_CONTINUE;
	}
	opv = fy_get(m, "op", fy_invalid);
	op = fy_castp(&opv, "");
	fyai_diag_tracef(fyai_ctx_diag(view_session_link_ctx(link)), "session", "request %s", op);
	if (!strcmp(op, "push"))
		reply = view_session_push(link, gb, m);
	else if (!strcmp(op, "pull"))
		reply = view_session_pull(link, gb, m);
	else if (!strcmp(op, "restart"))
		reply = view_session_restart(link, gb, m);
	else if (!strcmp(op, "checkpoint"))
		reply = view_session_checkpoint(link, gb, m);
	else
		reply = fyai_ctl_reply_error(gb, fy_get(m, "seq", 0LL), "the supervisor has no such request");
	(void)fyai_ctl_send(link->fd[0], reply, -1, 0);
	fy_generic_builder_destroy(gb);
	return FYAIEA_CONTINUE;
}

/*
 * Run this program again on the branch of the session, outside any view, as a
 * session that has had its first prompt. Returns only on failure.
 */
static int view_session_leave(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	const char **argv;
	size_t argc = 0, i;
	int saved, env_rc;

	while (cfg->argv[argc])
		argc++;
	argv = calloc(argc + 4, sizeof(*argv));
	fyai_error_check(ctx, argv, err, "could not allocate the command line of the session");
	argv[0] = cfg->argv[0];
	argv[1] = "--branch";
	argv[2] = fyai_ctx_branch(ctx);
	for (i = 1; i < argc; i++)
		argv[i + 2] = cfg->argv[i];
	env_rc = setenv("FYAI_SESSION_RESTART", "1", 1);
	fyai_error_check(ctx, !env_rc, err_argv,
			 "view 'session': cannot mark the restart: %s", strerror(errno));
	fyai_exec_self(argv);
	saved = errno;
	fyai_error(ctx, "view 'session': cannot start the session again: %s", strerror(saved));
err_argv:
	free(argv);
err:
	return -1;
}

/*
 * Compare the recorded result of the view session with the project: the paths
 * that an apply would write, and those that the project and the view changed
 * differently. Returns 0, or -1 with the cause reported.
 */
static int view_session_pending(struct fyai_ctx *ctx, long long *applied, long long *conflicts)
{
	int status = ctx->cfg->exit_status;
	fy_generic result;
	int rc;

	rc = fyai_view_pull(ctx, ctx->arena->gb, "session", NULL, NULL, 0, NULL, FYAI_VIEW_PULL_DRY_RUN, &result);
	/* A conflict is an outcome to read; it does not end the run with a status. */
	ctx->cfg->exit_status = status;
	if (rc)
		return -1;
	*applied = fy_get(result, "applied", 0LL);
	*conflicts = fy_get(result, "conflicts", 0LL);
	return 0;
}

/*
 * A new session replaces the view of the last one with a capture of the project,
 * and what the old view held that the project does not is lost. Refuse to start
 * while it holds such a change, or when it did not end cleanly and may hold some
 * that it did not record.
 */
static int view_session_stale(struct fyai_ctx *ctx)
{
	fy_generic view = view_find(ctx, "session");
	long long applied = 0, conflicts = 0;
	const char *branch = fyai_ctx_branch(ctx);

	if (!fy_is_mapping(view))
		return 0;
	fyai_error_check(ctx, fy_equal(fy_get(view, "state", "ready"), "ready"), err,
			 "view 'session' did not end cleanly, and may hold changes that it did not "
			 "record: apply what it recorded with `fyai -b %s view apply session`, or drop "
			 "it with `fyai -b %s view remove session`, and start again", branch, branch);
	if (!fy_is_mapping(fy_get(view, "result", fy_invalid)))
		return 0;
	if (view_session_pending(ctx, &applied, &conflicts))
		return -1;
	fyai_error_check(ctx, !applied && !conflicts, err,
			 "view 'session' holds %lld change%s that the project does not have%s: apply "
			 "%s with `fyai -b %s view apply session`, or drop %s with `fyai -b %s view "
			 "remove session`, and start again", applied + conflicts,
			 applied + conflicts == 1 ? "" : "s",
			 conflicts ? " or has changed differently" : "",
			 applied + conflicts == 1 ? "it" : "them", branch,
			 applied + conflicts == 1 ? "it" : "them", branch);
	return 0;
err:
	return -1;
}

/* Release manifests and objects fd held for a pending view rollback. */
static void view_session_restore_release(struct view_session_link *link)
{
	if (!link->restore)
		return;
	fyai_manifest_close(&link->held);
	fyai_manifest_close(&link->kept);
	if (link->objects >= 0)
		close(link->objects);
	link->objects = -1;
	link->restore = false;
}

/*
 * Return true if no live session holds @view's runtime flock. The lock is
 * acquired when the view opens (before the first checkpoint), so an
 * uncheckpointed view may still be active.
 */
static bool view_runtime_idle(fy_generic view)
{
	fy_generic runtime = fy_get(view, "runtime", fy_invalid);
	int lock, rc;

	if (!fy_is_string(runtime))
		return true;
	lock = open(fy_sprintfa("%s/lock", fy_castp(&runtime, "")),
		    O_RDWR | O_NOFOLLOW | O_CLOEXEC);
	if (lock < 0)
		return errno == ENOENT;
	rc = flock(lock, LOCK_EX | LOCK_NB);
	close(lock);
	return !rc;
}

/*
 * Recover a dirty session view under `durable` mode. If the branch's last
 * checkpoint matches this view's runtime, open the view and stage a rollback
 * in @link to restore files to that checkpoint. Otherwise drop the view (if
 * its lock is idle) so the session starts fresh from the project.
 *
 * Returns 1 with @runp populated to resume the view, 0 to proceed with a
 * normal start, or -1 on error (diagnostic reported).
 */
static int view_session_resume(struct fyai_ctx *ctx, struct fyai_view_run **runp,
			       struct view_session_link *link)
{
	fy_generic view = view_find(ctx, "session"), recorded = fy_invalid, held;
	struct fyai_branch b;
	struct fyai_view_run *run;
	const char *storage;
	char *objects = NULL;
	int rc;

	if (!ctx->cfg->durable || !fy_is_mapping(view) ||
	    fy_equal(fy_get(view, "state", "ready"), "ready"))
		return 0;
	if (fy_is_valid(ctx->bstate->prev) && fyai_branch_decode(ctx->bstate->prev, &b))
		recorded = b.project;
	if (!fy_is_mapping(recorded) ||
	    !fy_equal(fy_get(recorded, "view", ""), fy_get(view, "runtime", ""))) {
		fyai_error_check(ctx, view_runtime_idle(view), err_busy,
				 "view 'session' is in use by a session of branch '%s': it "
				 "has no checkpoint yet, and is not dropped", fyai_ctx_branch(ctx));
		fyai_warning(ctx, "view 'session' was lost before its first checkpoint: it is "
				  "dropped, and the session starts on the project");
		return view_save(ctx, "session", fy_invalid) ? -1 : 0;
	}
	if (view_run_open_stored(ctx, "session", &run))
		return -1;
	/* Snapshot current view state as the base for the rollback diff. */
	if (view_run_checkpoint(ctx, run))
		goto err_run;
	held = fy_get(run->view, "result", fy_invalid);
	*runp = run;
	if (fy_equal(fy_get(held, "root", ""), fy_get(recorded, "root", "")))
		return 1;
	storage = run->spec.storage;
	rc = fyai_fsview_manifest_open(storage, held, &link->held);
	fyai_error_check(ctx, !rc, err_run, "view 'session': cannot open the state that it holds: %s",
			 strerror(errno));
	rc = fyai_fsview_manifest_open(storage, recorded, &link->kept);
	fyai_error_check(ctx, !rc, err_held, "view 'session': cannot open the state of its last "
			 "checkpoint: %s", strerror(errno));
	rc = asprintf(&objects, "%s/objects/blake3", storage);
	fyai_error_check(ctx, rc >= 0, err_kept, "view 'session': out of memory");
	link->objects = open(objects, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	free(objects);
	fyai_error_check(ctx, link->objects >= 0, err_kept,
			 "view 'session': cannot open its objects: %s", strerror(errno));
	link->restore = true;
	return 1;
err_kept:
	fyai_manifest_close(&link->kept);
err_held:
	fyai_manifest_close(&link->held);
err_run:
	fyai_view_run_free(run);
	*runp = NULL;
err_busy:
	return -1;
}

int fyai_view_session_bootstrap(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	fy_generic section = fy_get(cfg->config_doc, "view", fy_invalid);
	struct shell_command_result output = { 0 };
	struct view_session_transport tp = { -1, -1, { -1, -1 } }, *tpp = NULL;
	struct view_session_link link = { .fd = { -1, -1 }, .objects = -1 };
	struct fyai_view_run *run = NULL;
	int agent[2] = { -1, -1 };
	char **argv = NULL, startup[FYAI_CHILD_START_TEXT_MAX];
	char *summary = NULL;
	const char *why;
	long long applied, conflicts;
	fy_generic result;
	size_t argc = 0, i;
	int rc = -1, saved, status;

	if (!fy_get(section, "isolate_session", false) || ctx->cfg->view.project ||
	    cfg->tool_child || !cfg->argv || fyai_cfg_no_requests(cfg))
		return 0;
	if (!fyai_exec_self_available()) {
		fyai_error(ctx, "view: this system cannot run the program again");
		return -1;
	}
	while (cfg->argv[argc])
		argc++;
	argv = calloc(argc + 7, sizeof(*argv));
	fyai_error_check(ctx, argv, out, "could not allocate the command line of the view");
	argv[0] = cfg->argv[0];
	argv[1] = "--view-project";
	argv[3] = "--view-scratch";
	argv[5] = "--branch";
	for (i = 1; i < argc; i++)
		argv[i + 6] = cfg->argv[i];
	rc = view_session_resume(ctx, &run, &link);
	if (rc < 0)
		goto out;
	if (!rc && view_session_stale(ctx)) {
		rc = -1;
		goto out;
	}
restart:
	tpp = NULL;
	if (!run && fyai_view_run_begin(ctx, "session", &run))
		goto out;
	argv[2] = (char *)run->spec.project;
	argv[4] = (char *)run->spec.scratch;
	/*
	 * The record of the view is on this branch. The session continues on it,
	 * so the view and the conversation stay together, and a later command
	 * finds the view on the branch that it names.
	 */
	argv[6] = (char *)fyai_ctx_branch(ctx);
	/*
	 * With the credential transport the session is an agent of its own, and the
	 * supervisor admits it when it has entered the view. The session keeps its
	 * PID namespace: the transport names it by a pidfd.
	 */
	if (ctx->transport->client) {
		tp.agent_child = tp.agent_transport = tp.announce[0] = tp.announce[1] = -1;
		if (fyai_transport_socketpair(agent) ||
		    fyai_host_seqpacket_pair(tp.announce)) {
			saved = errno;
			fyai_error(ctx, "view 'session': cannot create its channels: %s", strerror(saved));
			if (agent[0] >= 0) {
				close(agent[0]);
				close(agent[1]);
			}
			rc = -1;
			goto out;
		}
		tp.agent_child = agent[0];
		tp.agent_transport = agent[1];
		tpp = &tp;
	}
	/* The session asks its supervisor to push its changes, or to replace its view. */
	link.ctx = ctx;
	link.run = run;
	link.restart = false;
	link.leave = false;
	if (fyai_host_seqpacket_pair(link.fd)) {
		saved = errno;
		fyai_error(ctx, "view 'session': cannot create its request channel: %s", strerror(saved));
		link.fd[0] = link.fd[1] = -1;
		rc = -1;
		goto out;
	}
	rc = view_exec(ctx, &run->spec, argv, true, false, -1, -1, tpp, &link, &output);
	/* Restore runs at most once; clear state before any restart. */
	view_session_restore_release(&link);
	if (link.fd[0] >= 0)
		close(link.fd[0]);
	link.fd[0] = link.fd[1] = -1;
	if (tpp) {
		close(agent[0]);
		close(agent[1]);
		agent[0] = agent[1] = -1;
		if (tp.announce[0] >= 0)
			close(tp.announce[0]);
		if (tp.announce[1] >= 0)
			close(tp.announce[1]);
	}
	if (rc) {
		saved = errno;
		view_save(ctx, run->name, fy_assoc(ctx->arena->gb, run->view, "state", "incomplete"));
		fyai_error(ctx, "view 'session': cannot run the session: %s", strerror(saved));
		goto out;
	}
	why = fyai_child_start_text(&output.start, NULL, run->spec.project, startup,
				    sizeof(startup));
	if (why) {
		view_save(ctx, run->name, fy_assoc(ctx->arena->gb, run->view, "state", "incomplete"));
		fyai_error(ctx, "view 'session': %s", why);
		rc = -1;
		goto out;
	}
	fyai_diag_tracef(fyai_ctx_diag(ctx),
			"session", "the session ended: exit %d restart %d", output.exit_code, (int)link.restart);
	if (link.restart && link.leave) {
		/*
		 * The changes are in the project. The session starts again outside the
		 * view: this program runs again, and reads the stored configuration.
		 */
		rc = fyai_view_run_finish(ctx, run, &summary);
		if (rc)
			goto out;
		rc = view_session_leave(ctx);
		goto out;
	}
	if (link.restart) {
		/* The next capture replaces this view; the session starts again on it. */
		shell_command_result_cleanup(&output);
		memset(&output, 0, sizeof(output));
		fyai_view_run_free(run);
		run = NULL;
		if (setenv("FYAI_SESSION_RESTART", "1", 1)) {
			fyai_error(ctx, "view 'session': cannot mark the restart: %s", strerror(errno));
			rc = -1;
			goto out;
		}
		goto restart;
	}
	rc = fyai_view_run_finish(ctx, run, &summary);
	if (rc)
		goto out;
	cfg->exit_status = output.exit_code;
	/*
	 * A session that ends from an idle prompt has no turn in flight: apply its view
	 * to the project when no path conflicts. A session that was stopped, or that a
	 * conflict blocks, keeps its view for the user to review.
	 */
	applied = conflicts = 0;
	if (output.exit_code == 0 && fy_get(section, "apply_on_exit", true) &&
	    !view_session_pending(ctx, &applied, &conflicts) && applied && !conflicts) {
		status = cfg->exit_status;
		rc = fyai_view_pull(ctx, ctx->arena->gb, "session", NULL, NULL, 0, NULL, FYAI_VIEW_PULL_APPLY,
				    &result);
		cfg->exit_status = status;
		if (!rc) {
			fyai_notice(ctx, "The session ran in the view 'session' on the branch %s. Its "
					 "%lld change%s are applied to the project.\n",
				    fyai_ctx_branch(ctx), applied, applied == 1 ? "" : "s");
			rc = 1;
			goto out;
		}
		rc = 0;
	}
	fyai_notice(ctx, "The session ran in the view 'session' on the branch %s. Its changes "
			 "are not in the project; %s\n%sReview them with `fyai -b %s view diff "
			 "session` and apply them with `fyai -b %s view apply session`.\n",
		    fyai_ctx_branch(ctx), summary ? summary : "the change could not be listed",
		    conflicts ? "Some paths conflict with the project, so none was applied.\n" : "",
		    fyai_ctx_branch(ctx), fyai_ctx_branch(ctx));
	rc = 1;
out:
	view_session_restore_release(&link);
	free(summary);
	free(argv);
	shell_command_result_cleanup(&output);
	fyai_view_run_free(run);
	return rc;
}

/*
 * The project that the arena belongs to: the directory that holds the .fyai
 * directory of the arena. A run whose arena is elsewhere has no project state
 * to record, so it never captures a directory by chance.
 */
static char *project_state_root(struct fyai_ctx *ctx)
{
	const char *arena = ctx->cfg->arena_dir, *marker;
	char *root, *real;

	if (ctx->cfg->view.project)
		return strdup(ctx->cfg->view.project);
	if (fy_str_empty(arena))
		return NULL;
	real = realpath(arena, NULL);
	if (!real)
		return NULL;
	marker = strstr(real, "/.fyai/");
	if (!marker && strlen(real) > 6 && !strcmp(real + strlen(real) - 6, "/.fyai"))
		marker = real + strlen(real) - 6;
	if (!marker || marker == real) {
		free(real);
		return NULL;
	}
	root = strndup(real, (size_t)(marker - real));
	free(real);
	return root;
}

char *fyai_view_project_root(struct fyai_ctx *ctx)
{
	return project_state_root(ctx);
}

int fyai_view_runtime_remove(const char *runtime)
{
	int fd, rc, saved;

	fd = open(runtime, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return -1;
	rc = fyai_fsview_runtime_clear(fd);
	saved = errno;
	close(fd);
	errno = saved;
	if (rc)
		return -1;
	return rmdir(runtime);
}

/*
 * Whether a session can run in a view here: nothing around it, the arena in the
 * project, the scratch directory outside it, and user namespaces that this process
 * may make. A probe child makes them, because the namespaces belong to a process.
 */
bool fyai_view_session_available(struct fyai_ctx *ctx)
{
	char *root = NULL, *scratch = NULL;
	bool usable = false;

	if (!fyai_view_isolation_available(ctx))
		return false;
	root = project_state_root(ctx);
	scratch = view_scratch(ctx);
	if (root && scratch && fyai_fsview_project_usable(root, scratch))
		usable = fyai_fsview_namespace_usable();
	free(root);
	free(scratch);
	return usable;
}

const char *fyai_view_session_name(const struct fyai_ctx *ctx)
{
	/* The session restarts with explicit paths to the view named session. */
	return ctx->cfg->view.project && !ctx->cfg->agent_child && !ctx->cfg->tool_child ?
	       "session" : NULL;
}

int fyai_view_session_checkpoint(struct fyai_ctx *ctx, fy_generic *state)
{
	const char *env = getenv("FYAI_SESSION_FD");
	struct fy_generic_builder *gb;
	struct pollfd pfd;
	fy_generic request, m, op, why, result;
	int fd = env ? atoi(env) : -1, rc;

	*state = fy_invalid;
	if (!fyai_view_session_name(ctx) || fd <= 2 || fcntl(fd, F_GETFD) < 0)
		return 1;
	gb = fy_generic_builder_create(NULL);
	fyai_error_check(ctx, gb, err, "view 'session': cannot ask for a checkpoint");
	/* Fixed seq outside normal command range; no concurrent requests. */
	request = fy_mapping(gb, "op", "checkpoint", "seq", 1000000LL);
	rc = fyai_ctl_send(fd, request, -1, 0);
	fyai_error_check(ctx, !rc, err_gb, "view 'session': cannot reach the supervisor: %s",
			 strerror(-rc));
	pfd.fd = fd;
	pfd.events = POLLIN;
	/* Block until supervisor replies or closes the control socket. */
	do {
		do {
			rc = poll(&pfd, 1, -1);
		} while (rc < 0 && errno == EINTR);
		fyai_error_check(ctx, rc > 0, err_gb, "view 'session': cannot wait for the "
				 "supervisor: %s", strerror(errno));
		rc = fyai_ctl_recv(fd, gb, &m, NULL);
	} while (rc == -EAGAIN);
	fyai_error_check(ctx, !rc, err_gb, "view 'session': the supervisor did not answer");
	op = fy_get(m, "op", fy_invalid);
	if (!fy_equal(op, "ok")) {
		why = fy_get(m, "message", fy_invalid);
		fyai_error(ctx, "view 'session': %s", fy_is_string(why) ? fy_castp(&why, "") :
			   "the checkpoint was refused");
		goto err_gb;
	}
	result = fy_get(m, "result", fy_invalid);
	fyai_error_check(ctx, fy_is_mapping(result), err_gb,
			 "view 'session': the checkpoint has no state");
	*state = fy_gb_internalize(ctx->arena->gb, result);
	fyai_error_check(ctx, fy_is_mapping(*state), err_gb,
			 "view 'session': cannot keep the state of the checkpoint");
	fy_generic_builder_destroy(gb);
	return 0;
err_gb:
	fy_generic_builder_destroy(gb);
err:
	*state = fy_invalid;
	return -1;
}

bool fyai_view_isolation_available(struct fyai_ctx *ctx)
{
	char *root;
	bool available;

	if (ctx->cfg->transient || ctx->cfg->root_spec || ctx->arena->gb != ctx->arena->durable_gb ||
	    ctx->cfg->view.project)
		return false;
	root = project_state_root(ctx);
	available = root != NULL;
	free(root);
	return available;
}

bool fyai_project_state_enabled(struct fyai_ctx *ctx)
{
	fy_generic section = fy_get(ctx->cfg->config_doc, "view", fy_invalid);

	return fy_get(section, "track_project", true) && !ctx->cfg->transient &&
	       !ctx->cfg->root_spec && !ctx->cfg->tool_child && !ctx->cfg->view.project;
}

void fyai_tool_change_record(struct fyai_ctx *ctx, fy_generic before, fy_generic after)
{
	fy_generic section = fy_get(ctx->cfg->config_doc, "view", fy_invalid);
	long long depth = fy_get(section, "undo_depth", 16LL);
	fy_generic kept = fy_sequence(ctx->arena->gb), item;
	size_t count = fy_len(ctx->bstate->tool_changes), skip, i = 0;

	/* The new group is kept, so the older ones fill the rest of the depth. */
	skip = count >= (size_t)depth ? count - (size_t)depth + 1 : 0;
	fy_foreach(item, ctx->bstate->tool_changes)
		if (i++ >= skip)
			kept = fy_append(ctx->arena->gb, kept, item);
	ctx->bstate->tool_changes = fy_append(ctx->arena->gb, kept, fy_mapping(ctx->arena->gb, "before", before, "after", after));
}

int fyai_tool_change_undo(struct fyai_ctx *ctx, struct fy_generic_builder *gb, long long back,
			  fy_generic *result)
{
	struct fyai_apply_summary summary;
	struct fyai_manifest manifests[2] = { { 0 }, { 0 } };
	fy_generic item, before, after, rows, kept;
	size_t count = fy_len(ctx->bstate->tool_changes), index, i = 0;
	char *root = NULL;
	int project = -1, cas = -1, rc = -1, saved;

	if (!count) {
		fyai_error(ctx, "undo: no tool call of this session changed the project");
		return -1;
	}
	if (back < 1 || (size_t)back > count) {
		fyai_error(ctx, "undo: only %zu changes of the tool calls are kept", count);
		return -1;
	}
	index = count - (size_t)back;
	item = fy_get_at(ctx->bstate->tool_changes, index);
	before = fy_get(item, "before", fy_invalid);
	after = fy_get(item, "after", fy_invalid);
	root = project_state_root(ctx);
	if (!root) {
		errno = ENOENT;
		goto out;
	}
	/* The group moved the project from before to after: the baseline is where it left it. */
	if (fyai_fsview_manifest_open(fy_get(after, "storage", ""), after, &manifests[0]) ||
	    fyai_fsview_manifest_open(fy_get(before, "storage", ""), before, &manifests[1]))
		goto out;
	project = open(root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	cas = open(fy_sprintfa("%s/objects/blake3", fy_get(before, "storage", "")),
		   O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (project < 0 || cas < 0)
		goto out;
	rc = fyai_view_apply(gb, project, cas, &manifests[0], &manifests[1], NULL, 0, false, &rows,
			     &summary);
	if (rc)
		goto out;
	*result = fy_mapping(gb, "applied", (long long)summary.applied, "satisfied",
			     (long long)summary.satisfied, "conflicts", (long long)summary.conflicts,
			     "skipped", (long long)summary.skipped, "changes", rows);
	if (summary.conflicts) {
		ctx->cfg->exit_status = 1;
	} else {
		kept = fy_sequence(ctx->arena->gb);
		fy_foreach(item, ctx->bstate->tool_changes)
			if (i++ != index)
				kept = fy_append(ctx->arena->gb, kept, item);
		ctx->bstate->tool_changes = kept;
	}
out:
	saved = errno;
	if (project >= 0)
		close(project);
	if (cas >= 0)
		close(cas);
	fyai_manifest_close(&manifests[0]);
	fyai_manifest_close(&manifests[1]);
	free(root);
	if (rc)
		fyai_error(ctx, "undo: cannot take the project back: %s", strerror(saved));
	errno = saved;
	return rc ? -1 : 0;
}

int fyai_cmd_undo(struct fyai_cmd_call *call, fy_generic *result)
{
	return fyai_tool_change_undo(fyai_cmd_call_ctx(call), call->gb, fy_get(call->args, "back", 1LL), result);
}

bool fyai_tool_diff_enabled(struct fyai_ctx *ctx)
{
	fy_generic section = fy_get(ctx->cfg->config_doc, "view", fy_invalid);

	return fy_get(section, "tool_diff", true) && !ctx->cfg->transient && !ctx->cfg->root_spec &&
	       !ctx->cfg->tool_child && !ctx->cfg->agent_child;
}

#define TOOL_DIFF_DIRECTORY "tooldiff"

/*
 * The storage of the project states. A run in a view cannot reach the storage of the
 * project, so it keeps them in a directory of the arena, which stays writable there
 * and lies on the filesystem of the project. The view admits one session, so the
 * directory is the run's: what an earlier run left is removed before the first use.
 */
static int tool_diff_storage(struct fyai_ctx *ctx, const char *root, char **storage, char **objects,
			     char **views)
{
	const char *names[1] = { TOOL_DIFF_DIRECTORY };
	char error[PATH_MAX];
	int arena, rc;

	if (!ctx->cfg->view.project)
		return view_storage(root, storage, objects, views);
	arena = open(ctx->cfg->arena_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (arena < 0)
		return -1;
	if (!ctx->bstate->tool_diff_storage)
		fyai_view_fs_remove(arena, names, 1, true, error, sizeof(error));
	close(arena);
	if (asprintf(storage, "%s/" TOOL_DIFF_DIRECTORY, ctx->cfg->arena_dir) < 0)
		return -1;
	rc = mkdir_private(*storage);
	if (rc)
		return -1;
	ctx->bstate->tool_diff_storage = true;
	if (asprintf(objects, "%s/objects", *storage) < 0 || mkdir_private(*objects))
		return -1;
	free(*objects);
	*objects = NULL;
	if (asprintf(objects, "%s/objects/blake3", *storage) < 0 || mkdir_private(*objects))
		return -1;
	*views = NULL;
	return 0;
}

void fyai_tool_diff_cleanup(struct fyai_ctx *ctx)
{
	const char *names[1] = { TOOL_DIFF_DIRECTORY };
	char error[PATH_MAX];
	int arena;

	if (!ctx || !ctx->bstate->tool_diff_storage || fy_str_empty(ctx->cfg->arena_dir))
		return;
	ctx->bstate->tool_diff_storage = false;
	arena = open(ctx->cfg->arena_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (arena < 0)
		return;
	fyai_view_fs_remove(arena, names, 1, true, error, sizeof(error));
	close(arena);
}

int fyai_project_state_diff(struct fyai_ctx *ctx, struct fy_generic_builder *gb, fy_generic before,
			    fy_generic after, size_t limit, fy_generic *text)
{
	struct fyai_buf listing = { 0 };
	struct fyai_manifest manifests[2] = { { 0 }, { 0 } };
	fy_generic snapshots[2] = { before, after }, changes, row;
	const char *stores[2], *path;
	int cas[2] = { -1, -1 };
	int rc = -1, saved;
	size_t i;

	*text = fy_value(gb, "");
	for (i = 0; i < 2; i++) {
		stores[i] = fy_get(snapshots[i], "storage", "");
		if (!fy_is_mapping(snapshots[i]) || fy_str_empty(stores[i])) {
			errno = EINVAL;
			goto out;
		}
		if (fyai_fsview_manifest_open(stores[i], snapshots[i], &manifests[i]))
			goto out;
	}
	changes = fyai_manifest_diff(gb, &manifests[0], &manifests[1]);
	if (!fy_is_sequence(changes))
		goto out;
	if (!fy_len(changes)) {
		rc = 0;
		goto out;
	}
	for (i = 0; i < 2; i++) {
		cas[i] = open(fy_sprintfa("%s/objects/blake3", stores[i]),
			      O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (cas[i] < 0)
			goto out;
	}
	fy_foreach(row, changes) {
		path = fy_get(row, "path", "");
		if (!strcmp(path, "."))
			continue;
		if (listing.len >= limit) {
			if (fyai_buf_append(&listing, "# the rest of the changes is not shown\n"))
				goto out;
			break;
		}
		if (view_diff_path(&listing, manifests, cas, path))
			goto out;
	}
	*text = fy_value(gb, listing.data ? listing.data : "");
	rc = 0;
out:
	saved = errno;
	for (i = 0; i < 2; i++) {
		if (cas[i] >= 0)
			close(cas[i]);
		fyai_manifest_close(&manifests[i]);
	}
	free(listing.data);
	if (rc)
		fyai_warning(ctx, "tool diff: cannot compare the project states: %s", fyai_project_strerror(saved));
	errno = saved;
	return rc;
}

int fyai_project_state_put(struct fyai_ctx *ctx, fy_generic state, const char *text, size_t len,
			   char *hex)
{
	struct fyai_cas_blob blob;
	const char *storage = fy_get(state, "storage", "");
	char *objects = NULL;
	int objects_fd = -1, gc_lock = -1, rc = -1, saved;

	if (fy_str_empty(storage)) {
		errno = EINVAL;
		goto out;
	}
	gc_lock = fyai_view_storage_lock_shared(storage);
	if (gc_lock < 0 || asprintf(&objects, "%s/objects/blake3", storage) < 0)
		goto out;
	objects_fd = open(objects, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (objects_fd < 0 || fyai_cas_put_bytes(objects_fd, text, len, &blob))
		goto out;
	fyai_cas_blob_hex(hex, &blob);
	rc = 0;
out:
	saved = errno;
	if (objects_fd >= 0)
		close(objects_fd);
	if (gc_lock >= 0)
		close(gc_lock);
	free(objects);
	if (rc)
		fyai_warning(ctx, "tool diff: cannot store the diff: %s", fyai_project_strerror(saved));
	errno = saved;
	return rc;
}

int fyai_project_state_capture(struct fyai_ctx *ctx, fy_generic *ref)
{
	struct fyai_project_capture_stats statistics = { 0 };
	struct fyai_project_capture_opts opts = { .stats = &statistics,
						  .source_fd = -1,
						  .objects_fd = -1,
						  .baseline_fd = -1,
						  .data_fd = -1,
						  .borrow_git = true,
						  /* In a view the owners are those of its user namespace. */
						  .mapped_owner = ctx->cfg->view.project != NULL,
						  .host_uid = getuid(),
						  .host_gid = getgid(),
						  .defer_sync = true };
	struct fyai_ignore_spec ignore;
	struct fyai_manifest manifest = { 0 };
	char manifest_name[FYAI_MANIFEST_NAME_SIZE], error[PATH_MAX] = "";
	char *root, *storage = NULL, *objects = NULL, *views = NULL;
	fy_generic section = fy_get(ctx->cfg->config_doc, "view", fy_invalid);
	bool durable = fy_equal(fy_get(section, "durability", "durable"), "durable");
	unsigned int attempt;
	int rc = -1, saved, gc_lock = -1;

	*ref = fy_invalid;
	if (ctx->bstate->project_too_big) {
		errno = E2BIG;
		return -1;
	}
	root = project_state_root(ctx);
	if (!root)
		return 0;
	fyai_ignore_spec_load(&ignore, fyai_ignore_record(ctx->arena->gb, ctx->cfg->config_doc, root,
							  ctx->cfg->ignore_paths));
	ignore.projects = true;
	opts.ignore = &ignore;
	rc = tool_diff_storage(ctx, root, &storage, &objects, &views);
	if (rc)
		goto out;
	gc_lock = fyai_view_storage_lock_shared(storage);
	if (gc_lock < 0) {
		rc = -1;
		goto out;
	}
	opts.source_fd = open(root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	opts.objects_fd = open(objects, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (opts.source_fd < 0 || opts.objects_fd < 0) {
		rc = -1;
		goto out;
	}
	if (!ctx->bstate->stat_cache)
		ctx->bstate->stat_cache = fyai_project_stat_cache_new();
	opts.stat_cache = ctx->bstate->stat_cache;
	for (attempt = 0; attempt < 3; attempt++) {
		rc = fyai_project_capture_manifest(&opts, &manifest, error, sizeof(error));
		if (!rc || errno != EAGAIN)
			break;
	}
	if (rc)
		goto out;
	rc = fyai_fsview_manifest_publish(storage, &manifest, durable, manifest_name);
	if (rc)
		goto out;
	*ref = fy_assoc(ctx->arena->gb, fyai_fsview_reference(ctx->arena->gb, manifest.root, manifest.object_count,
						       manifest_name),
			"storage", fy_value(ctx->arena->gb, storage));
	if (!fy_is_mapping(*ref)) {
		*ref = fy_invalid;
		errno = ENOMEM;
		rc = -1;
	}
out:
	saved = errno;
	if (opts.source_fd >= 0)
		close(opts.source_fd);
	if (opts.objects_fd >= 0)
		close(opts.objects_fd);
	if (gc_lock >= 0)
		close(gc_lock);
	fyai_manifest_close(&manifest);
	free(root);
	free(storage);
	free(objects);
	free(views);
	if (rc && saved == E2BIG)
		ctx->bstate->project_too_big = true;
	if (rc)
		fyai_warning(ctx, "project state: cannot capture the project%s%s: %s%s",
			     *error ? " at " : "", error, fyai_project_strerror(saved),
			     saved == E2BIG ? "; the diffs and undo of this run are off" : "");
	errno = saved;
	return rc;
}

int fyai_project_state_restore(struct fyai_ctx *ctx, const char *spec, bool force,
			       struct fy_generic_builder *gb, fy_generic *report)
{
	struct view_state target = { 0 }, current = { 0 };
	struct fyai_manifest manifests[2] = { { 0 }, { 0 } };
	struct fyai_apply_summary summary;
	fy_generic rows, row, forced = fy_invalid;
	const char *path, *action;
	char *root = NULL, *objects = NULL, *list = NULL;
	size_t shown = 0, list_len = 0;
	FILE *lf;
	int project = -1, cas = -1, rc = -1, saved;
	bool have_current;

	*report = fy_invalid;
	if (!fyai_project_state_enabled(ctx))
		return 0;
	root = project_state_root(ctx);
	if (!root)
		return 0;
	if (view_state_find(ctx, spec, &target, true)) {
		fyai_notice(ctx, "reset: no project state is recorded at '%s'; the files are "
				 "not changed", spec);
		free(root);
		return 0;
	}
	have_current = !view_state_find(ctx, "HEAD", &current, true);
	if (!have_current && !force) {
		fyai_error(ctx, "reset: no project state is recorded for the current head, so "
				"edits of the project cannot be told from the state of '%s'; use "
				"--force to take that state over them", spec);
		goto out;
	}
	if (force) {
		/* What the project holds now is the base, and is recorded first. */
		if (fyai_project_state_capture(ctx, &forced) || !fy_is_mapping(forced))
			goto out;
		current.reference = forced;
		snprintf(current.storage, sizeof(current.storage), "%s",
			 fy_get(forced, "storage", ""));
	}
	rc = fyai_fsview_manifest_open(current.storage, current.reference, &manifests[0]);
	if (!rc)
		rc = fyai_fsview_manifest_open(target.storage, target.reference, &manifests[1]);
	if (rc) {
		fyai_error(ctx, "reset: cannot open a recorded project state: %s", strerror(errno));
		goto out;
	}
	project = open(root, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (asprintf(&objects, "%s/objects/blake3", target.storage) < 0) {
		objects = NULL;
		rc = -1;
		goto out;
	}
	cas = open(objects, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (project < 0 || cas < 0) {
		rc = -1;
		goto out;
	}
	/* Nothing is written while a path differs from what was recorded. */
	rc = fyai_view_apply(gb, project, cas, &manifests[0], &manifests[1], NULL, 0, true, &rows,
			     &summary);
	if (rc)
		goto out;
	if (summary.conflicts || summary.skipped) {
		lf = open_memstream(&list, &list_len);
		fyai_error_check(ctx, lf, out, "reset: cannot list the changed paths");
		fy_foreach(row, rows) {
			action = fy_get(row, "action", "");
			if (!strcmp(action, "applied") || !strcmp(action, "satisfied") || shown >= 5)
				continue;
			path = fy_get(row, "path", "");
			fprintf(lf, "%s%s", shown ? ", " : "", path);
			shown++;
		}
		saved = fclose(lf);
		fyai_error_check(ctx, !saved && list, out,
				 "reset: cannot list the changed paths");
		fyai_error(ctx, "reset: the project changed since its state was recorded (%s); "
				"nothing was changed. Use --force to take the state of '%s' over "
				"the changes", list, spec);
		rc = -1;
		goto out;
	}
	if (fy_is_mapping(forced)) {
		/* An entry for the state that is about to go, so that the reset can be undone. */
		ctx->bstate->project_state = forced;
		fyai_branch_op_set(ctx, FYAI_BRANCH_OP_COMMAND, NULL);
		rc = fyai_publish_state(ctx);
		if (rc)
			goto out;
	}
	rc = fyai_view_apply(gb, project, cas, &manifests[0], &manifests[1], NULL, 0, false, &rows,
			     &summary);
	if (rc)
		goto out;
	/* The project holds the state now, so the entry of the reset records it. */
	ctx->bstate->project_state = target.reference;
	*report = fy_stringf(gb, "%zu path%s restored", summary.applied,
			     summary.applied == 1 ? "" : "s");
out:
	saved = errno;
	if (project >= 0)
		close(project);
	if (cas >= 0)
		close(cas);
	fyai_manifest_close(&manifests[0]);
	fyai_manifest_close(&manifests[1]);
	free(root);
	free(objects);
	free(list);
	errno = saved;
	return rc ? -1 : 0;
}

#else
int fyai_cmd_view_apply(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	fyai_error(fyai_cmd_call_ctx(call), "view: filesystem views require Linux");
	return -1;
}

int fyai_cmd_view_diff(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	fyai_error(fyai_cmd_call_ctx(call), "view: filesystem views require Linux");
	return -1;
}

int fyai_cmd_view_remove(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	fyai_error(fyai_cmd_call_ctx(call), "view: filesystem views require Linux");
	return -1;
}

int fyai_cmd_view_sync(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	fyai_error(fyai_cmd_call_ctx(call), "view: filesystem views require Linux");
	return -1;
}
int fyai_cmd_view_create(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	fyai_error(fyai_cmd_call_ctx(call), "view: filesystem views require Linux");
	return -1;
}

int fyai_cmd_view_show(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	fyai_error(fyai_cmd_call_ctx(call), "view: filesystem views require Linux");
	return -1;
}

int fyai_cmd_view_list(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	fyai_error(fyai_cmd_call_ctx(call), "view: filesystem views require Linux");
	return -1;
}

int fyai_cmd_view_update(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	fyai_error(fyai_cmd_call_ctx(call), "view: filesystem views require Linux");
	return -1;
}

int fyai_cmd_view_enter(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	fyai_error(fyai_cmd_call_ctx(call), "view: filesystem views require Linux");
	return -1;
}

int fyai_cmd_view_mount(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	fyai_error(fyai_cmd_call_ctx(call), "view: filesystem views require Linux");
	return -1;
}

int fyai_cmd_view_unmount(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	fyai_error(fyai_cmd_call_ctx(call), "view: filesystem views require Linux");
	return -1;
}

int fyai_cmd_view_ls(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	fyai_error(fyai_cmd_call_ctx(call), "view: filesystem views require Linux");
	return -1;
}

int fyai_cmd_view_rm(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	fyai_error(fyai_cmd_call_ctx(call), "view: filesystem views require Linux");
	return -1;
}

int fyai_cmd_view_cp(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	fyai_error(fyai_cmd_call_ctx(call), "view: filesystem views require Linux");
	return -1;
}

int fyai_cmd_view_fs(struct fyai_cmd_call *call, fy_generic *result)
{
	(void)result;
	fyai_error(fyai_cmd_call_ctx(call), "view: filesystem views require Linux");
	return -1;
}


int fyai_view_run_begin(struct fyai_ctx *ctx, const char *name, struct fyai_view_run **out)
{
	(void)name;
	(void)out;
	fyai_error(ctx, "view: filesystem views require Linux");
	return -1;
}

const struct fyai_fsview *fyai_view_run_spec(const struct fyai_view_run *run)
{
	(void)run;
	return NULL;
}

const char *fyai_view_run_name(const struct fyai_view_run *run)
{
	(void)run;
	return NULL;
}

int fyai_view_run_finish(struct fyai_ctx *ctx, struct fyai_view_run *run, char **summary)
{
	(void)ctx;
	(void)run;
	*summary = NULL;
	return -1;
}

void fyai_view_run_free(struct fyai_view_run *run)
{
	(void)run;
}

int fyai_view_session_bootstrap(struct fyai_ctx *ctx)
{
	(void)ctx;
	return 0;
}

int fyai_view_pull_agent(struct fyai_ctx *ctx, struct fy_generic_builder *gb, const char *child,
			 const char *const *paths, size_t count,
			 enum fyai_view_pull_mode mode, fy_generic *result)
{
	return fyai_view_pull(ctx, gb, child, NULL, paths, count, NULL, mode, result);
}

int fyai_view_pull(struct fyai_ctx *ctx, struct fy_generic_builder *gb, const char *name,
		   const char *base, const char *const *paths, size_t count, const char *to,
		   enum fyai_view_pull_mode mode, fy_generic *result)
{
	(void)gb;
	(void)base;
	(void)name;
	(void)paths;
	(void)count;
	(void)to;
	(void)mode;
	(void)result;
	fyai_error(ctx, "view: filesystem views require Linux");
	return -1;
}

fy_generic fyai_view_list(struct fyai_ctx *ctx, struct fy_generic_builder *gb)
{
	(void)ctx;
	(void)gb;
	return fy_map_empty;
}

bool fyai_project_state_enabled(struct fyai_ctx *ctx)
{
	(void)ctx;
	return false;
}

int fyai_project_state_capture(struct fyai_ctx *ctx, fy_generic *ref)
{
	(void)ctx;
	*ref = fy_invalid;
	return 0;
}

bool fyai_tool_diff_enabled(struct fyai_ctx *ctx)
{
	(void)ctx;
	return false;
}

void fyai_tool_diff_cleanup(struct fyai_ctx *ctx)
{
	(void)ctx;
}

void fyai_tool_change_record(struct fyai_ctx *ctx, fy_generic before, fy_generic after)
{
	(void)ctx;
	(void)before;
	(void)after;
}

int fyai_tool_change_undo(struct fyai_ctx *ctx, struct fy_generic_builder *gb, long long back,
			  fy_generic *result)
{
	(void)gb;
	(void)back;
	(void)result;
	fyai_error(ctx, "undo: filesystem views require Linux");
	return -1;
}

int fyai_cmd_undo(struct fyai_cmd_call *call, fy_generic *result)
{
	return fyai_tool_change_undo(fyai_cmd_call_ctx(call), call->gb, 1, result);
}

int fyai_project_state_put(struct fyai_ctx *ctx, fy_generic state, const char *text, size_t len,
			   char *hex)
{
	(void)ctx;
	(void)state;
	(void)text;
	(void)len;
	(void)hex;
	errno = ENOTSUP;
	return -1;
}

int fyai_project_state_diff(struct fyai_ctx *ctx, struct fy_generic_builder *gb, fy_generic before,
			    fy_generic after, size_t limit, fy_generic *text)
{
	(void)ctx;
	(void)before;
	(void)after;
	(void)limit;
	*text = fy_value(gb, "");
	return 0;
}

const char *fyai_view_session_name(const struct fyai_ctx *ctx)
{
	(void)ctx;
	return NULL;
}

int fyai_view_session_checkpoint(struct fyai_ctx *ctx, fy_generic *state)
{
	(void)ctx;
	*state = fy_invalid;
	return 1;
}

bool fyai_view_session_available(struct fyai_ctx *ctx)
{
	(void)ctx;
	return false;
}

bool fyai_view_isolation_available(struct fyai_ctx *ctx)
{
	(void)ctx;
	return false;
}

int fyai_project_state_restore(struct fyai_ctx *ctx, const char *spec, bool force,
			       struct fy_generic_builder *gb, fy_generic *report)
{
	(void)ctx;
	(void)spec;
	(void)force;
	(void)gb;
	*report = fy_invalid;
	return 0;
}

char *fyai_view_project_root(struct fyai_ctx *ctx)
{
	(void)ctx;
	return NULL;
}

int fyai_view_runtime_remove(const char *runtime)
{
	(void)runtime;
	errno = ENOTSUP;
	return -1;
}
#endif
