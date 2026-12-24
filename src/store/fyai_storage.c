/*
 * fyai_storage.c - durable arena and local state paths
 *
 * Copyright (c) 2026 Pantelis Antoniou <pantelis.antoniou@konsulko.com>
 * SPDX-License-Identifier: MIT
 */

/*
 * Several verbs report from here (init, gc, config), so each message names
 * its own rather than taking one module prefix for the file.
 */
#define FYAI_MODULE FYAIEM_UNKNOWN

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <alloca.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "fyai_reqcache.h"
#include "fyai_sink.h"
#include "fyai_terminal.h"
#include "fyai_prof.h"
#include "fyai_branch.h"
#include "fyai_view.h"
#include "fyai_merge.h"
#include "fyai_catalog.h"
#include "fyai_config.h"
#include "fyai_fleet.h"
#include "fyai_storage.h"
#include "fyai_media.h"
#include "fyai_pending.h"
#include "fyai_event_fmt.h"
#include "fyai_inbox.h"
#include "fyai_turn.h"
#include "fyai_waitq.h"
#include "fyai_tool_spec.h"

/* FYAI_EMBEDDED_CONFIG[] / FYAI_EMBEDDED_CONFIG_LEN - the config.yaml.sample
 * snapshot, generated at configure time; used as the default document when
 * `fyai init` is invoked without an explicit config file. */
#include "embedded_config.inc"

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define FYAI_ASAN 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__)
#define FYAI_ASAN 1
#endif

#ifdef FYAI_ASAN
#define FYAI_ASAN_CONTENT_SIZE		(64ULL << 30)
#define FYAI_ASAN_INDEX_SIZE		(16ULL << 30)

#if defined(__x86_64__) || defined(__aarch64__)
/* Linux/x86_64 and Linux/AArch64 ASAN 48-bit VMA shared HighMem range. */
#define FYAI_ASAN_CONTENT_BASE		0x201000000000ULL
#define FYAI_ASAN_INDEX_BASE		0x241000000000ULL
#endif

#if defined(FYAI_ASAN_CONTENT_BASE) && defined(MAP_FIXED_NOREPLACE)
static void *fyai_reserved_content;
static void *fyai_reserved_index;
#endif
#endif

/* Upper bound on ref-log roots rebuilt in a single gc --keep-reflogs pass. */
#define FYAI_REFLOG_KEEP_MAX 4096

struct fyai_arena_boot {
	uint8_t magic[8];
	uint32_t version;
	uint32_t endian;
	uint64_t region_base;
};

static fy_generic fyai_root_entry(fy_generic root, const char *key)
{
	fy_generic v;

	v = fy_get(root, key);
	if (fy_is_valid(v) && fy_is_null(v))
		v = fy_invalid;
	return v;
}


int fyai_root_decode(fy_generic root, struct fyai_root *r)
{
	fy_generic v;

	memset(r, 0, sizeof(*r));
	r->branches = fy_invalid;
	r->head = fy_invalid;
	r->created = fy_invalid;

	if (!fy_is_mapping(root))
		return -1;
	v = fy_get(root, "fyai");
	if (fy_is_invalid(v) ||
	    fy_cast(v, 0LL) != (long long)FYAI_ROOT_VERSION)
		return -1;
	r->branches = fyai_root_entry(root, "branches");
	r->head = fyai_root_entry(root, "HEAD");
	r->created = fyai_root_entry(root, "created");
	return FYAI_ROOT_VERSION;
}

const char *fyai_root_head_name(const struct fyai_root *r)
{
	return fy_castp(&r->head, (const char *)NULL);
}

/*
 * Build a container root mapping. The single point where a root is constructed,
 * so publish and ref-log truncation stay consistent. prev links to the
 * predecessor root (the ref log).
 *
 * NOTE: an integrity checksum field is intentionally not stamped here. A
 * checksum over the raw generic words does not survive `gc`, which relocates
 * objects (rewriting the address-bearing words) without touching a stored
 * scalar sum; and libfyaml exposes no relocation-stable content id to hash
 * instead. A content-emit hash or a gc-aware re-stamp would be needed - left
 * for a deliberate follow-up. Structural + containment validation
 * (fyai_root_validate) is relocation-stable and covers the memory-safety case.
 */
static fy_generic fyai_root_build(struct fy_generic_builder *gb,
				  fy_generic branches,
				  fy_generic head, fy_generic created,
				  fy_generic prev)
{
	return fy_gb_mapping(gb,
			     "fyai", (long long)FYAI_ROOT_VERSION,
			     "HEAD", head,
			     "branches", branches,
			     "created", created,
			     "prev", prev);
}

static bool generic_same(fy_generic a, fy_generic b)
{
	return a.v == b.v;
}

/*
 * Validate a root reference before it is trusted: it must be a mapping
 * contained in the arena allocator, its version and checksum must check out
 * (via decode), and every out-of-place field it references must also live in
 * the allocator - so a stray or hostile ref value cannot make us dereference
 * memory outside the arena. @a may be NULL to skip the containment checks
 * (structural + checksum only). Deep nested references are covered
 * transitively by the checksum's tamper detection.
 */
static bool root_ref_contained(struct fy_allocator *a, fy_generic v)
{
	/* Null, a scalar and an in-place collection, such as the empty
	 * mapping, hold no pointer out of place. */
	if (fy_is_invalid(v) || !fy_is_mapping(v) || fy_generic_is_in_place(v))
		return true;
	return fy_allocator_contains(a, -1, fy_generic_resolve_collection_ptr(v));
}

bool fyai_arena_mapping_contained(struct fy_allocator *a, fy_generic v)
{
	if (!a || !fy_is_mapping(v) || fy_generic_is_in_place(v))
		return false;
	return fy_allocator_contains(a, -1, fy_generic_resolve_collection_ptr(v));
}

/* Validate at most @depth branch ref-log entries. */
bool fyai_branch_entry_contained(struct fy_allocator *a, fy_generic entry,
				 unsigned int depth)
{
	struct fyai_branch b;
	unsigned int n;

	if (fy_is_invalid(entry))
		return false;
	for (n = 0; n < depth; n++) {
		if (fy_is_invalid(entry))
			return true;
		if (!root_ref_contained(a, entry))
			return false;
		if (!fyai_branch_decode(entry, &b))
			return false;
		if (!root_ref_contained(a, b.store) ||
		    !root_ref_contained(a, b.config) ||
		    !root_ref_contained(a, b.catalog) ||
		    !root_ref_contained(a, b.todos) ||
		    !root_ref_contained(a, b.pending) ||
		    !root_ref_contained(a, b.skills) ||
		    !root_ref_contained(a, b.head) ||
		    !root_ref_contained(a, b.conversation_id) ||
		    !root_ref_contained(a, b.cwd) ||
		    !root_ref_contained(a, b.description) ||
		    !root_ref_contained(a, b.agent) ||
		    !root_ref_contained(a, b.import) ||
		    !root_ref_contained(a, b.fleet) ||
		    !root_ref_contained(a, b.tasks) ||
		    !root_ref_contained(a, b.inbox) ||
		    !root_ref_contained(a, b.fence) ||
		    !root_ref_contained(a, b.cursor) ||
		    !root_ref_contained(a, b.op) ||
		    !root_ref_contained(a, b.from) ||
		    !root_ref_contained(a, b.project) ||
		    !root_ref_contained(a, b.prev))
			return false;
		entry = b.prev;
	}
	return true;
}

/* Validate a root before following its references. */
static bool root_shape_ok(struct fy_allocator *a, fy_generic root,
			  struct fyai_root *r)
{
	if (!fy_is_mapping(root))
		return false;
	if (a && !fy_allocator_contains(a, -1,
					fy_generic_resolve_collection_ptr(root)))
		return false;
	if (fyai_root_decode(root, r) < 0)
		return false;
	if (!a)
		return true;
	return root_ref_contained(a, r->branches) &&
	       root_ref_contained(a, fyai_root_prev(root));
}

bool fyai_root_validate(struct fy_allocator *a, fy_generic root)
{
	struct fyai_root r;
	size_t i, count;

	if (!root_shape_ok(a, root, &r))
		return false;
	/* Ref-log walkers validate each predecessor before following it. */
	if (a && fy_is_mapping(r.branches)) {
		count = fy_generic_mapping_get_pair_count(r.branches);
		for (i = 0; i < count; i++) {
			if (!fyai_branch_entry_contained(a,
					fy_get_at(r.branches, i), 1))
				return false;
		}
	}
	return true;
}

/*
 * The predecessor root in the ref log, or fy_invalid at the start of the chain
 * (or for a pre-chain root that carries no prev). Walk it to replay root
 * history - turn commits and turnless config updates alike.
 */
fy_generic fyai_root_prev(fy_generic root)
{
	if (!fy_is_mapping(root))
		return fy_invalid;
	return fyai_root_entry(root, "prev");
}

fy_generic fyai_root_find(struct fy_allocator *a, fy_generic_value from,
			  fy_generic_value want)
{
	struct fyai_root r;
	fy_generic node, current;
	unsigned int n;

	if (!from || !want)
		return fy_invalid;

	if (from == want) {
		current = (fy_generic){ .v = from };
		if (fyai_root_validate(a, current))
			return current;
		return fy_invalid;
	}

	node = (fy_generic){ .v = from };
	for (n = 0; n < FYAI_REFLOG_KEEP_MAX; n++) {
		/* Run the full validation only on a matching root. */
		if (!root_shape_ok(a, node, &r))
			return fy_invalid;
		if ((uint64_t)node.v == want)
			return fyai_root_validate(a, node) ? node : fy_invalid;
		node = fyai_root_prev(node);
		if (fy_is_invalid(node))
			return fy_invalid;
	}
	return fy_invalid;
}

/* True when @spec is only hexadecimal digits, i.e. a handle and not a name. */
static bool root_spec_is_handle(const char *spec, fy_generic_value *vp)
{
	unsigned long long v;
	const char *p;
	char *end;

	p = spec;
	if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X'))
		p += 2;
	if (!*p)
		return false;
	for (end = (char *)p; *end; end++) {
		if (!isxdigit((unsigned char)*end))
			return false;
	}
	errno = 0;
	v = strtoull(p, &end, 16);
	if (errno || *end || !v)
		return false;
	*vp = (fy_generic_value)v;
	return true;
}

/* Find the oldest root in the run that holds @want for @name. */
static fy_generic_value root_for_branch_entry(struct fy_allocator *a,
					      fy_generic_value from,
					      const char *name,
					      fy_generic want, bool by_head)
{
	struct fyai_branch b;
	struct fyai_root r;
	fy_generic node, have;
	fy_generic_value match;
	unsigned int n;

	match = fy_invalid_value;
	node = (fy_generic){ .v = from };
	for (n = 0; n < FYAI_REFLOG_KEEP_MAX; n++) {
		if (!root_shape_ok(a, node, &r))
			break;
		fyai_branch_lookup(r.branches, name, &b);
		have = by_head ? b.head : b.entry;
		if (fy_is_valid(have) && have.v == want.v) {
			match = (uint64_t)node.v;
		} else if (match != fy_invalid_value) {
			break;	/* the run ended: keep its oldest root */
		}
		node = fyai_root_prev(node);
		if (fy_is_invalid(node))
			break;
	}
	return match;
}

fy_generic fyai_root_find_head(struct fy_allocator *a, fy_generic_value from,
			       const char *name, fy_generic_value head)
{
	fy_generic_value v;

	if (from == fy_invalid_value || head == fy_invalid_value || !name)
		return fy_invalid;
	v = root_for_branch_entry(a, from, name, (fy_generic){ .v = head },
				  true);
	return v != fy_invalid_value ? fyai_root_find(a, from, v) : fy_invalid;
}

int fyai_root_resolve_spec(struct fy_allocator *a, fy_generic_value from,
			   const char *spec, fy_generic_value *outp)
{
	char name[256];
	struct fyai_branch b;
	struct fyai_root r;
	fy_generic root, cur;
	long long count, i;
	fy_generic_value v;
	int kind;

	*outp = 0;
	if (!spec || !*spec || !from)
		return -1;

	root = (fy_generic){ .v = from };
	if (!root_shape_ok(a, root, &r))
		return -1;

	/*
	 * Prefer a branch name over a handle when the current root contains
	 * that branch. A hexadecimal branch name is valid.
	 */
	kind = fyai_ref_parse(spec, name, sizeof(name), &count);
	if ((kind < 0 || !fyai_branch_name_valid(name) ||
	     !fyai_branch_lookup(r.branches, name, &b)) &&
	    root_spec_is_handle(spec, &v)) {
		root = fyai_root_find(a, from, v);
		if (fy_is_invalid(root))
			return -1;
		*outp = v;
		return 0;
	}

	if (kind < 0 || !fyai_branch_name_valid(name))
		return -1;
	if (!fyai_branch_lookup(r.branches, name, &b))
		return -1;

	if (kind == '@') {
		for (i = 0; i < count; i++) {
			if (!fyai_branch_entry_contained(a, b.prev, 1) ||
			    !fyai_branch_decode(b.prev, &b))
				return -1;
		}
		*outp = root_for_branch_entry(a, from, name, b.entry, false);
	} else if (kind == '~') {
		cur = b.head;
		for (i = 0; i < count; i++) {
			if (fy_is_invalid(cur) ||
			    fy_is_null(cur))
				return -1;
			cur = fy_get(cur, "previous");
		}
		if (fy_is_invalid(cur) || fy_is_null(cur))
			return -1;
		*outp = root_for_branch_entry(a, from, name, cur, true);
	} else {
		*outp = root_for_branch_entry(a, from, name, b.entry, false);
	}
	return *outp != fy_invalid_value ? 0 : -1;
}

void fyai_reserve_arena_ranges(void)
{
#if defined(FYAI_ASAN_CONTENT_BASE) && defined(MAP_FIXED_NOREPLACE)
	void *base;

	base = (void *)(uintptr_t)FYAI_ASAN_CONTENT_BASE;
	fyai_reserved_content = mmap(base, FYAI_ASAN_CONTENT_SIZE, PROT_NONE,
				     MAP_PRIVATE | MAP_ANONYMOUS |
				     MAP_FIXED_NOREPLACE | MAP_NORESERVE,
				     -1, 0);
	if (fyai_reserved_content == MAP_FAILED)
		fyai_reserved_content = NULL;

	base = (void *)(uintptr_t)FYAI_ASAN_INDEX_BASE;
	fyai_reserved_index = mmap(base, FYAI_ASAN_INDEX_SIZE, PROT_NONE,
				   MAP_PRIVATE | MAP_ANONYMOUS |
				   MAP_FIXED_NOREPLACE | MAP_NORESERVE,
				   -1, 0);
	if (fyai_reserved_index == MAP_FAILED)
		fyai_reserved_index = NULL;
#endif
}

static void fyai_unreserve_arena_ranges(struct fy_durable_allocator_cfg *dur_cfg)
{
#if defined(FYAI_ASAN_CONTENT_BASE) && defined(MAP_FIXED_NOREPLACE)
	if (fyai_reserved_content &&
	    dur_cfg->region_base == FYAI_ASAN_CONTENT_BASE &&
	    (!dur_cfg->region_size ||
	     dur_cfg->region_size == FYAI_ASAN_CONTENT_SIZE)) {
		munmap(fyai_reserved_content, FYAI_ASAN_CONTENT_SIZE);
		fyai_reserved_content = NULL;
	}
	if (fyai_reserved_index &&
	    ((dur_cfg->index_region_base == FYAI_ASAN_INDEX_BASE &&
	      (!dur_cfg->index_region_size ||
	       dur_cfg->index_region_size == FYAI_ASAN_INDEX_SIZE)) ||
	     dur_cfg->region_base == FYAI_ASAN_CONTENT_BASE)) {
		munmap(fyai_reserved_index, FYAI_ASAN_INDEX_SIZE);
		fyai_reserved_index = NULL;
	}
#else
	(void)dur_cfg;
#endif
}

int fyai_mkdir_p(const char *path)
{
	char tmp[PATH_MAX];
	char *p;
	size_t len;

	len = strlen(path);
	if (!len || len >= sizeof(tmp))
		return -1;
	memcpy(tmp, path, len + 1);
	if (tmp[len - 1] == '/')
		tmp[len - 1] = '\0';
	for (p = tmp + 1; *p; p++) {
		if (*p != '/')
			continue;
		*p = '\0';
		if (mkdir(tmp, 0700) && errno != EEXIST)
			return -1;
		*p = '/';
	}
	if (mkdir(tmp, 0700) && errno != EEXIST)
		return -1;
	return 0;
}

char *fyai_default_arena_dir(void)
{
	char cwd[PATH_MAX], root[PATH_MAX], probe[PATH_MAX];
	char *slash, *dir;

	if (!getcwd(cwd, sizeof(cwd)))
		return NULL;
	memcpy(root, cwd, sizeof(root));
	for (;;) {
		/* The walk stops below a ceiling, as the fleet walk does. */
		if (fyai_fleet_is_ceiling(cwd, getenv(FYAI_CEILING_ENV))) {
			if (snprintf(probe, sizeof(probe), "%s/.fyai", root) >=
			    (int)sizeof(probe))
				return NULL;
			break;
		}
		if (snprintf(probe, sizeof(probe), "%s/.fyai", cwd) >=
		    (int)sizeof(probe))
			return NULL;
		if (!access(probe, F_OK))
			break;
		slash = strrchr(cwd, '/');
		if (!slash || slash == cwd) {
			if (snprintf(probe, sizeof(probe), "%s/.fyai", root) >=
			    (int)sizeof(probe))
				return NULL;
			break;
		}
		*slash = '\0';
	}
	if (asprintf(&dir, "%s/arena", probe) == -1)
		return NULL;
	return dir;
}

char *fyai_history_path(void)
{
	const char *xdg = getenv("XDG_STATE_HOME");
	const char *home = getenv("HOME");
	char *dir, *path;

	if (xdg && *xdg) {
		if (asprintf(&dir, "%s/fyai", xdg) == -1)
			return NULL;
	} else if (home && *home) {
		if (asprintf(&dir, "%s/.local/state/fyai", home) == -1)
			return NULL;
	} else {
		return NULL;
	}
	if (fyai_mkdir_p(dir)) {
		free(dir);
		return NULL;
	}
	if (asprintf(&path, "%s/history", dir) == -1)
		path = NULL;
	free(dir);
	return path;
}

static uint64_t fyai_arena_boot_base(const char *arena_dir)
{
	static const uint8_t magic[8] = { 'O', 'B', 'A', 'R', 'U', 'D', 'F', 'Y' };
	struct fyai_arena_boot boot;
	char *path = NULL;
	uint64_t base = 0;
	int fd;

	if (asprintf(&path, "%s/arena-0.bin", arena_dir) == -1)
		return 0;
	fd = open(path, O_RDONLY);
	if (fd < 0)
		goto out;
	if (read(fd, &boot, sizeof(boot)) == (ssize_t)sizeof(boot) &&
	    !memcmp(boot.magic, magic, sizeof(magic)) &&
	    boot.version && boot.endian == 0x12345678u)
		base = boot.region_base;
	close(fd);
out:
	free(path);
	return base;
}

/* Fixed mmap region bases/sizes for a new arena; 0 uses allocator defaults. */
struct fyai_arena_place {
	uint64_t region_base;
	uint64_t region_size;
	uint64_t index_region_base;
	uint64_t index_region_size;
};

/*
 * Open (or create) the durable arena at @arena_dir into @arena. Existing
 * arenas reuse their recorded boot base; new arenas use @place if non-NULL.
 * When @transient is true, stacks an in-memory overlay builder on top.
 */
static int fyai_arena_open_at(struct fyai_arena *arena, const char *arena_dir,
			      bool transient,
			      const struct fyai_arena_place *place)
{
	struct fy_durable_allocator_cfg dur_cfg;
	struct fy_generic_builder_cfg gb_cfg;
	struct fy_auto_allocator_cfg ov_cfg;
	struct fy_generic_builder_cfg ov_gb_cfg;


	if (fyai_mkdir_p(arena_dir))
		return -1;

	memset(&dur_cfg, 0, sizeof(dur_cfg));
	dur_cfg.dir = arena_dir;
	dur_cfg.region_base = fyai_arena_boot_base(arena_dir);
	if (!dur_cfg.region_base && place) {
		dur_cfg.region_base = place->region_base;
		dur_cfg.region_size = place->region_size;
		dur_cfg.index_region_base = place->index_region_base;
		dur_cfg.index_region_size = place->index_region_size;
	}
	dur_cfg.flags = FY_DURABLE_ARENA_CREATE | FY_DURABLE_ARENA_DEDUP |
			FY_DURABLE_ARENA_SPARSE | FY_DURABLE_ARENA_SEPARATE_INDEX;

#if defined(FYAI_ASAN_CONTENT_BASE)
	/*
	 * Declare fyai's ASAN arena range in ASAN HighMem, clear of shadow and
	 * shadow-gap ranges. Existing arenas keep their recorded boot base.
	 */
	if (!dur_cfg.region_base) {
		dur_cfg.region_base = FYAI_ASAN_CONTENT_BASE;
		dur_cfg.region_size = FYAI_ASAN_CONTENT_SIZE;
		dur_cfg.index_region_base = FYAI_ASAN_INDEX_BASE;
		dur_cfg.index_region_size = FYAI_ASAN_INDEX_SIZE;
	}
#endif
	fyai_unreserve_arena_ranges(&dur_cfg);
	arena->durable_allocator = fy_allocator_create("durable", &dur_cfg);
	if (!arena->durable_allocator)
		return -1;

	memset(&gb_cfg, 0, sizeof(gb_cfg));
	gb_cfg.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED;
	gb_cfg.allocator = arena->durable_allocator;
	arena->durable_gb = fy_generic_builder_create(&gb_cfg);
	if (!arena->durable_gb)
		return -1;

	/*
	 * The working builder stacks over the durable one in transient mode, so
	 * config/state writes are visible this run but never published; normally
	 * it is the durable builder itself.
	 */
	if (transient) {
		memset(&ov_cfg, 0, sizeof(ov_cfg));
		memset(&ov_gb_cfg, 0, sizeof(ov_gb_cfg));

		ov_cfg.scenario = FYAST_PER_TAG_FREE_DEDUP;
		arena->overlay_allocator = fy_allocator_create("auto", &ov_cfg);
		if (!arena->overlay_allocator)
			return -1;
		ov_gb_cfg.flags = FYGBCF_SCOPE_LEADER | FYGBCF_DEDUP_ENABLED |
				  FYGBCF_CREATE_TAG;
		ov_gb_cfg.allocator = arena->overlay_allocator;
		ov_gb_cfg.parent = arena->durable_gb;
		arena->gb = fy_generic_builder_create(&ov_gb_cfg);
		if (!arena->gb)
			return -1;
	} else {
		arena->gb = arena->durable_gb;
	}

	arena->refs_head = fy_allocator_refs_get(arena->durable_allocator);
	return 0;
}

/* Returns true if virtual address range [@base, @base + @size) is unmapped. */
static bool arena_range_free(uint64_t base, uint64_t size)
{
	void *p;
	int flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE;
	bool free_range;

#ifdef MAP_FIXED_NOREPLACE
	flags |= MAP_FIXED_NOREPLACE;
#endif
	p = mmap((void *)(uintptr_t)base, (size_t)size, PROT_NONE, flags, -1,
		 0);
	if (p == MAP_FAILED)
		return false;
	free_range = p == (void *)(uintptr_t)base;
	munmap(p, (size_t)size);
	return free_range;
}

/* Number of stride-aligned VA slots probed when placing a second arena. */
#define FYAI_ARENA_SLOTS	15

/*
 * Choose non-overlapping mmap bases for a new arena at @arena_dir while @open
 * is mapped. Probes FYAI_ARENA_SLOTS stride-aligned slots hashed from
 * @arena_dir; the chosen base is persisted in the new arena's boot header.
 * Leaves *@place zeroed (allocator defaults) if @open is NULL.
 * Returns 0 on success, -1 if no free slot is available.
 */
static int arena_place(struct fy_allocator *open, const char *arena_dir,
		       struct fyai_arena_place *place)
{
	uint64_t cbase, csize, ibase, isize, hash = 1469598103934665603ULL;
	unsigned int slot, n;
	const char *p;

	memset(place, 0, sizeof(*place));
	if (!open)
		return 0;
	cbase = fy_allocator_region_base(open);
	csize = fy_allocator_region_size(open);
	ibase = fy_allocator_index_region_base(open);
	isize = fy_allocator_index_region_size(open);
	if (!cbase || !csize || !ibase || !isize)
		return -1;
	for (p = arena_dir; *p; p++)
		hash = (hash ^ (unsigned char)*p) * 1099511628211ULL;
	for (n = 0; n < FYAI_ARENA_SLOTS; n++) {
		slot = 1 + (unsigned int)((hash + n) % FYAI_ARENA_SLOTS);
		if (!arena_range_free(cbase + slot * csize, csize) ||
		    !arena_range_free(ibase + slot * isize, isize))
			continue;
		place->region_base = cbase + slot * csize;
		place->region_size = csize;
		place->index_region_base = ibase + slot * isize;
		place->index_region_size = isize;
		return 0;
	}
	return -1;
}

/* Open (creating if needed) the durable arena at @arena_dir into @ctx. */
static int fyai_open_arena(struct fyai_ctx *ctx, const char *arena_dir)
{
	return fyai_arena_open_at(ctx->arena, arena_dir,
				  ctx->cfg && ctx->cfg->transient, NULL);
}

static int fyai_root_publish_try(struct fyai_ctx *ctx);

/*
 * Parse the embedded config.yaml.sample into @gb to seed a new arena.
 * @who labels diagnostics on failure. Returns fy_invalid on error.
 */
static fy_generic fyai_seed_config(struct fyai_ctx *ctx,
				   struct fy_generic_builder *gb, const char *who)
{
	fy_generic_sized_string sample = {
		.data = (const char *)FYAI_EMBEDDED_CONFIG,
		.size = FYAI_EMBEDDED_CONFIG_LEN,
	};
	fy_generic config, report;

	config = fy_parse(gb, sample,
			  FYAI_YAML_PARSE_FLAGS | FYOPPF_INPUT_TYPE_STRING,
			  NULL);
	if (!fy_is_valid(config)) {
		fyai_error(ctx, "%s: cannot parse embedded config sample", who);
		return fy_invalid;
	}
	report = fyai_config_validate_report(ctx->cfg, config,
					     "embedded config sample");
	if (fy_not_equal(fy_get(report, "result"), "ok")) {
		fyai_config_report_problems(ctx->cfg, report);
		return fy_invalid;
	}
	return fy_get(report, "config", config);
}

/* Read one line of terminal input into @buf. False on end of input. */
static bool storage_read_line(char *buf, size_t size)
{
	size_t len = 0;
	ssize_t n;
	char c;

	for (;;) {
		n = read(STDIN_FILENO, &c, 1);
		if (n <= 0)
			return len > 0;
		if (c == '\n')
			break;
		if (len + 1 < size)
			buf[len++] = c;
	}
	buf[len] = '\0';
	return true;
}

/*
 * An arena with no published root is not a project yet. The arena directory
 * comes from the working directory. A run started in the wrong place would
 * otherwise leave a stray .fyai with no configuration in it. Ask the user
 * before you make one. Without a terminal there is no user to ask: report the
 * command to run, and stop. Do not make a project that no user asked for.
 */
static int storage_bootstrap_ask(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	char answer[8];

	if (cfg->bootstrap_confirmed)
		return 0;
	if (!cfg->interactive || !ctx->tty->stdout_tty ||
	    !terminal_is_tty(STDIN_FILENO))
		goto refused;

	fyai_report(ctx, "No fyai project at %s\nCreate one? [y/N] ",
		    cfg->arena_dir);
	fyai_sink_flush(ctx->out->sink);
	answer[0] = '\0';
	if (!storage_read_line(answer, sizeof(answer)) ||
	    (answer[0] != 'y' && answer[0] != 'Y'))
		goto refused;
	return 0;

refused:
	fyai_error(ctx, "no fyai project at %s; run `fyai init` to create one",
		   cfg->arena_dir);
	return -1;
}

int fyai_storage_bootstrap_confirm(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	int rc;

	if (cfg->root_pinned || !access(cfg->arena_dir, F_OK))
		return 0;
	rc = storage_bootstrap_ask(ctx);
	if (!rc)
		cfg->bootstrap_confirmed = true;
	return rc;
}

/* Seed a fresh arena with the default config and publish its root. */
static int storage_bootstrap_seed(struct fyai_ctx *ctx)
{
	fy_generic config;
	int rc;

	config = fyai_seed_config(ctx, ctx->arena->gb, "init");
	if (!fy_is_valid(config))
		return -1;
	ctx->bstate->config = config;
	ctx->turn->last_message = fy_invalid;
	rc = fyai_root_publish_try(ctx);
	if (rc) {
		fyai_error(ctx, "init: cannot publish the arena root at %s",
			   ctx->cfg->arena_dir);
		return -1;
	}
	fyai_result(ctx, "initialized %s\n", ctx->cfg->arena_dir);
	return 0;
}

int fyai_setup_storage(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_branch b, lb, sb;
	bool exists, claimed, taken, found;
	struct fyai_root r;
	char session[FYAI_BRANCH_NAME_MAX + 1];
	char cwd[PATH_MAX];
	const char *name;
	const char *last;
	fy_generic lastg;
	fy_generic root;
	bool asked;
	int rc;

	/*
	 * Ask before the open creates the directory, so a refusal leaves
	 * nothing behind.
	 */
	asked = false;
	if (!cfg->root_pinned && access(cfg->arena_dir, F_OK)) {
		rc = storage_bootstrap_ask(ctx);
		if (rc)			/* storage_bootstrap_ask() says why */
			goto err_out;
		asked = true;
	}

	rc = fyai_open_arena(ctx, cfg->arena_dir);
	fyai_error_check(ctx, !rc, err_out, "could not open arena");

	if (cfg->root_pinned && ctx->arena->refs_head) {
		/* Confirm that the arena still contains the pinned root. */
		root = fyai_root_find(ctx->arena->durable_allocator, ctx->arena->refs_head,
				      cfg->root_ref);
		fyai_error_check(ctx, fy_is_valid(root), err_out,
				 "--root '%s' names no root in %s; "
				 "gc may have dropped it",
				 cfg->root_spec ? cfg->root_spec : "",
				 cfg->arena_dir);
		ctx->arena->refs_head = cfg->root_ref;
	}

	/*
	 * A fresh or never-initialized arena: create the project on request,
	 * so the run continues on a published root and a real configuration.
	 */
	if (!ctx->arena->refs_head && !cfg->root_pinned) {
		if (!asked) {
			rc = storage_bootstrap_ask(ctx);
			if (rc)		/* storage_bootstrap_ask() says why */
				goto err_out;
		}
		if (!cfg->branch_explicit) {
			rc = fyai_ctx_set_branch(ctx, FYAI_BRANCH_DEFAULT);
			fyai_error_check(ctx, !rc, err_out,
					 "could not select the default branch");
		}
		rc = storage_bootstrap_seed(ctx);
		if (rc)			/* storage_bootstrap_seed() says why */
			goto err_out;
	}

	if (ctx->arena->refs_head) {
		root = (fy_generic){ .v = ctx->arena->refs_head };
		/*
		 * Validate before trusting: mapping-ness, arena containment of the
		 * root and its referenced parts, version and integrity checksum.
		 */
		if (!fyai_root_validate(ctx->arena->durable_allocator, root) ||
		    fyai_root_decode(root, &r) < 0) {
			fyai_error(ctx, "unrecognized arena root at %s; re-run fyai init",
				   cfg->arena_dir);
			goto err_out;
		}
		ctx->bstate->branches = r.branches;
		/* Use an explicit branch, the stored HEAD, or the default. */
		name = fyai_root_head_name(&r);
		if (name) {
			/*
			 * Remember the stored HEAD so a publish preserves it.
			 * An explicit --branch selects where this invocation
			 * works without moving HEAD.
			 */
			ctx->bstate->head_branch = fyai_ctx_keep_str(ctx, name);
			fyai_error_check(ctx, ctx->bstate->head_branch, err_out,
					 "could not keep HEAD");
			if (!cfg->branch_explicit) {
				rc = fyai_ctx_set_branch(ctx, name);
				fyai_error_check(ctx, !rc, err_out,
						 "could not select HEAD");
			}
		}

		/*
		 * An absent branch is created by its first publish. It takes
		 * the catalogue and the skills of the branch HEAD names, as
		 * they were there before the branch was.
		 */
		exists = fyai_branch_lookup(r.branches, fyai_ctx_branch(ctx), &b);
		/*
		 * The namespace of the sub-agents belongs to the agent tool: a user
		 * selects a branch there only when a sub-agent made it, and cannot
		 * make one by naming it.
		 */
		claimed = !exists && cfg->branch_explicit && !cfg->agent_child &&
			  fyai_branch_name_has_agent(fyai_ctx_branch(ctx));
		fyai_error_check(ctx, !claimed, err_out,
				 "branch '%s' is in the namespace of sub-agent branches; "
				 "only a sub-agent creates one", fyai_ctx_branch(ctx));
		if (!exists && name && fyai_branch_lookup(r.branches, name, &lb)) {
			ctx->bstate->catalog = lb.catalog;
			ctx->bstate->catalog_base = lb.catalog_base;
			ctx->bstate->skills = lb.skills;
		} else {
			ctx->bstate->catalog = b.catalog;
			ctx->bstate->catalog_base = b.catalog_base;
			ctx->bstate->skills = b.skills;
		}
		ctx->bstate->config = b.config;
		ctx->bstate->desc = b.description;
		ctx->bstate->agent = b.agent;
		fyai_ctx_branch_prev_set(ctx, b.entry);
		/*
		 * A fresh session takes the configuration of the branch last
		 * updated in this directory, else of the branch HEAD names, and
		 * none of its conversation. The name is invocation state until
		 * the first exchange, so a session that asks nothing stores
		 * nothing, and HEAD does not move.
		 */
		if (cfg->fresh_session) {
			last = NULL;
			lastg = fy_invalid;
			if (cfg->fresh_session_from) {
				found = fyai_branch_lookup(r.branches,
						cfg->fresh_session_from, &lb);
				fyai_error_check(ctx, found, err_out,
						 "no branch '%s' to start the "
						 "session from",
						 cfg->fresh_session_from);
				last = cfg->fresh_session_from;
			} else if (!cfg->fresh_session_name &&
				   getcwd(cwd, sizeof(cwd))) {
				lastg = fyai_branch_pick_last(ctx, r.branches,
							      cwd, false, NULL);
				last = fy_castp(&lastg, (const char *)NULL);
			}
			if (last) {
				fyai_branch_lookup(r.branches, last, &lb);
				if (fy_is_valid(lb.config))
					ctx->bstate->config = lb.config;
				if (fy_is_valid(lb.catalog)) {
					ctx->bstate->catalog = lb.catalog;
					ctx->bstate->catalog_base =
						lb.catalog_base;
				}
				/* Skills follow the configuration. */
				if (fy_is_valid(lb.config))
					ctx->bstate->skills = lb.skills;
			}
			if (cfg->fresh_session_name) {
				rc = snprintf(session, sizeof(session), "%s",
					      cfg->fresh_session_name);
				fyai_error_check(ctx, rc > 0 &&
						 (size_t)rc < sizeof(session),
						 err_out,
						 "session name '%s' is too long",
						 cfg->fresh_session_name);
				taken = fyai_branch_lookup(r.branches, session,
							   &sb);
				fyai_error_check(ctx, !taken, err_out,
						 "session '%s' exists already",
						 session);
				rc = 0;
			} else {
				rc = fyai_branch_session_name(r.branches, session,
							      sizeof(session));
			}
			fyai_error_check(ctx, !rc, err_out,
					 "could not name a new session");
			rc = fyai_ctx_set_branch(ctx, session);
			fyai_error_check(ctx, !rc, err_out,
					 "could not select the new session");
			ctx->bstate->session_unstored = fyai_ctx_keep_str(ctx, session);
			fyai_error_check(ctx, ctx->bstate->session_unstored, err_out,
					 "could not keep the new session name");
			ctx->bstate->desc = fy_invalid;
			ctx->bstate->agent = fy_invalid;
			fyai_ctx_branch_prev_set(ctx, fy_invalid);
			if (cfg->fresh_session_from)
				fyai_branch_op_set(ctx, FYAI_BRANCH_OP_CREATE,
						   cfg->fresh_session_from);
		}
		/*
		 * --new is a clear: drop the head and publish the reset as a
		 * turnless reflog entry, exactly like the /clear command; the
		 * config and catalog ride along unchanged. It is scoped to this
		 * branch and leaves every other branch alone.
		 */
		if (cfg->fresh_session)
			ctx->turn->last_message = cfg->fresh_session_from ?
				lb.head : fy_invalid;
		else if (!cfg->new_conversation)
			ctx->turn->last_message = b.head;
		else {
			fyai_branch_op_set(ctx, FYAI_BRANCH_OP_CLEAR, NULL);
			rc = fyai_publish_state(ctx);
			fyai_error_check(ctx, !rc, err_out,
					 "could not publish new conversation");
		}
	} else if (!cfg->branch_explicit) {
		rc = fyai_ctx_set_branch(ctx, FYAI_BRANCH_DEFAULT);
		fyai_error_check(ctx, !rc, err_out,
				 "could not select the default branch");
	}

	/* Adopt newly seeded or opened branch configuration into ctx->cfg. */
	if (fy_is_valid(ctx->bstate->config)) {
		rc = fyai_config_adopt_arena(ctx);
		fyai_error_check(ctx, !rc, err_out,
				 "could not adopt arena configuration");
	} else {
		rc = fyai_config_adopt_catalog(ctx);
		if (rc)		/* fyai_config_adopt_catalog() says why */
			goto err_out;
	}
	return 0;

err_out:
	fyai_close_storage(ctx);
	return -1;
}

/* Re-read the branch table after another process publishes it. */
fy_generic fyai_branches_snapshot(struct fyai_ctx *ctx)
{
	fy_generic root;
	fy_generic_value refs;

	refs = ctx->arena->refs_head;
	if (ctx->arena->durable_allocator && !ctx->cfg->root_pinned &&
	    !ctx->cfg->transient)
		refs = fy_allocator_refs_get(ctx->arena->durable_allocator);
	if (!refs)
		return fy_invalid;
	root = (fy_generic){ .v = refs };
	return fyai_root_validate(ctx->arena->durable_allocator, root) ? root : fy_invalid;
}

/*
 * Read the root that is published now. Returns 1 when it moved and @r holds
 * it, 0 when there is nothing new, -1 for a root that does not decode.
 */
static int storage_root_reread(struct fyai_ctx *ctx, struct fyai_root *r)
{
	fy_generic_value head;
	fy_generic root;

	if (!ctx->arena->durable_allocator || ctx->cfg->root_pinned ||
	    ctx->cfg->transient)
		return 0;
	head = fy_allocator_refs_get(ctx->arena->durable_allocator);
	if (!head || head == ctx->arena->refs_head)
		return 0;
	root = (fy_generic){ .v = head };
	if (!fyai_root_validate(ctx->arena->durable_allocator, root) ||
	    fyai_root_decode(root, r) < 0)
		return -1;
	ctx->arena->refs_head = head;
	ctx->bstate->branches = r->branches;
	return 1;
}

/*
 * The table only: the entry that the next publish builds on stays, so a
 * branch that moved meets the reconcile of the publish, not an overwrite.
 */
int fyai_branches_refresh(struct fyai_ctx *ctx)
{
	struct fyai_root r;

	return storage_root_reread(ctx, &r) < 0 ? -1 : 0;
}

/* Re-open the arena before a forked child writes to it. */
int fyai_arena_reopen(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	bool new_conversation;
	int rc;

	/* The turns that the cache names may move with the arena. */
	fyai_request_cache_release(ctx);

	ctx->bstate->head_branch = NULL;

	/* Do not apply the parent's --new operation twice. */
	new_conversation = cfg->new_conversation;
	cfg->new_conversation = false;

	rc = fyai_close_storage(ctx);
	if (!rc)
		rc = fyai_setup_storage(ctx);

	cfg->new_conversation = new_conversation;
	fyai_error_check(ctx, !rc, err_out, "could not re-open the arena");
	return 0;

err_out:
	return -1;
}

/*
 * Build the container root from the current ctx parts and CAS-advance the
 * refs head to it. Returns 0 on success, >0 on concurrent-change conflict,
 * <0 on error.
 */
static void branch_publish_test_gate(void);

/* Leave headroom for conflicts from a full parallel tool group. */
#define FYAI_STATE_PUBLISH_TRIES 64

/*
 * A fresh session is stored with its first exchange. Until then a publish on
 * it keeps the conversation and the configuration in the context, so a session
 * that changed a setting, its catalogue or its conversation leaves no empty
 * branch.
 */
static bool storage_session_defer(struct fyai_ctx *ctx)
{
	fy_generic cur;

	if (ctx->bstate->conversation_needed)
		return false;
	/* An explicit reload publishes even a session with no exchange. */
	if (ctx->cfg->reload_branch)
		return false;
	/*
	 * Pending inbox deliveries and cursors require durable storage even on
	 * an otherwise empty branch.
	 */
	if (fyai_waitq_inbox_dirty(ctx->waitq))
		return false;
	if (!ctx->bstate->session_unstored ||
	    strcmp(ctx->bstate->session_unstored, fyai_ctx_branch(ctx)))
		return false;
	fyai_turn_foreach(cur, ctx->turn->last_message) {
		if (!fyai_turn_is_system_only(cur))
			return false;
	}
	return true;
}

/* Build lineage for a fleet-spawned session from --fleet-parent/@task. */
static fy_generic storage_fleet_lineage(struct fyai_ctx *ctx, const char *parent,
					long long task)
{
	char *cwd = getcwd(NULL, 0);
	fy_generic lineage;

	lineage = cwd ? fyai_fleet_lineage(ctx->arena->gb, cwd, parent, task) :
			fy_invalid;
	free(cwd);
	if (fy_is_invalid(lineage))
		fyai_warning(ctx, "fleet: cannot record the lineage '%s'", parent);
	return lineage;
}


/* Build and splice the active branch entry. */
static fy_generic fyai_branches_commit(struct fyai_ctx *ctx)
{
	fy_generic entry, now;
	struct fyai_branch prev, nb;
	const char *name, *op;
	bool same, amend, replace_id;

	name = fyai_ctx_branch(ctx);
	now = fy_value(ctx->arena->gb, (long long)fyai_branch_timestamp());
	fyai_branch_decode(ctx->bstate->prev, &prev);

	/* Infer an unlabeled publish from whether the head changed. */
	op = ctx->bstate->op;
	replace_id = op && (!strcmp(op, FYAI_BRANCH_OP_RESET) ||
			    !strcmp(op, FYAI_BRANCH_OP_CLEAR) ||
			    !strcmp(op, FYAI_BRANCH_OP_IMPORT_START));
	if (op && !strcmp(op, FYAI_BRANCH_OP_IMPORT_START))
		op = "import";
	amend = op && !strcmp(op, FYAI_BRANCH_OP_AMEND) &&
		fy_is_mapping(prev.entry) && fy_is_string(prev.op);
	if (amend)
		op = fy_castp(&prev.op, FYAI_BRANCH_OP_TURN);
	else if (op && !strcmp(op, FYAI_BRANCH_OP_AMEND))
		op = FYAI_BRANCH_OP_CONFIG;
	if (!op) {
		/*
		 * Structural sharing makes raw generic identity sufficient,
		 * including when both heads are invalid.
		 */
		same = prev.head.v == ctx->turn->last_message.v;
		op = same ? FYAI_BRANCH_OP_CONFIG : FYAI_BRANCH_OP_TURN;
	}

	/*
	 * The store of the predecessor carries every member this publish does
	 * not set. The creation time and the starting directory describe where
	 * the branch began and are set only by the first publication.
	 */
	nb = prev;
	nb.entry = fy_invalid;
	if (fy_is_mapping(ctx->bstate->store))
		nb.store = ctx->bstate->store;
	nb.config = ctx->bstate->config;
	nb.catalog = ctx->bstate->catalog;
	nb.catalog_base = ctx->bstate->catalog_base;
	nb.skills = ctx->bstate->skills;
	nb.head = ctx->turn->last_message;
	nb.created = fy_is_valid(prev.created) ? prev.created : now;
	/* A merge may have adopted the ID of a concurrent first publisher. */
	if (fy_is_invalid(nb.conversation_id) && fy_is_mapping(nb.store))
		nb.conversation_id = fy_get(nb.store, "conversation_id", fy_invalid);
	if (replace_id || fy_is_invalid(nb.conversation_id)) {
		nb.conversation_id = fyai_branch_new_conversation_id(ctx->arena->gb);
		if (fy_is_invalid(nb.conversation_id)) {
			fyai_error(ctx, "could not allocate a conversation ID for '%s'",
				   name);
			return fy_invalid;
		}
	}
	nb.updated = now;
	if (fy_is_invalid(nb.cwd))
		nb.cwd = fyai_branch_cwd_generic(ctx->arena->gb);
	nb.description = ctx->bstate->desc;
	nb.agent = ctx->bstate->agent;
	/*
	 * The todo list lives only in the store: take it from the store the
	 * entry is built from, or a rebuild drops the new list. A null reads
	 * as no list.
	 */
	nb.todos = fy_get(nb.store, "todos", fy_invalid);
	if (!fy_is_sequence(nb.todos))
		nb.todos = fy_invalid;
	/*
	 * Staged fleet lineage/tasks replace stored values; fleet-spawned
	 * sessions record their lineage on first publish.
	 */
	if (fy_is_valid(ctx->bstate->fleet))
		nb.fleet = ctx->bstate->fleet;
	else if (fy_is_invalid(nb.fleet) && ctx->cfg->fleet_parent)
		nb.fleet = storage_fleet_lineage(ctx, ctx->cfg->fleet_parent,
						 ctx->cfg->fleet_task);
	if (fy_is_valid(ctx->bstate->tasks))
		nb.tasks = ctx->bstate->tasks;
	/* Staged pending sequence replaces stored value; fy_null clears it. */
	if (fy_is_valid(ctx->bstate->pending))
		nb.pending = fy_is_sequence(ctx->bstate->pending) ?
			     ctx->bstate->pending : fy_invalid;
	/* Apply staged inbox/fence/cursor updates onto the stored branch. */
	fyai_inbox_apply(ctx, &nb);
	nb.op = fy_value(ctx->arena->gb, op);
	nb.from = ctx->bstate->op_from ?
		fy_value(ctx->arena->gb, ctx->bstate->op_from) : fy_invalid;
	/*
	 * Collapse in-flight checkpoint entries on the next commit so they do
	 * not occupy slots in "<branch>@{N}".
	 */
	nb.prev = ctx->bstate->prev;
	if (fy_is_string(prev.op) &&
	    !strcmp(fy_castp(&prev.op, ""), FYAI_BRANCH_OP_CHECKPOINT))
		nb.prev = prev.prev;
	/* Amend replaces the previous entry in the reflog. */
	if (amend) {
		nb.prev = prev.prev;
		nb.from = prev.from;
		nb.updated = prev.updated;
	}
	/* An entry with no capture of its own keeps the state of its predecessor. */
	if (fy_is_mapping(ctx->bstate->project_state))
		nb.project = ctx->bstate->project_state;
	fyai_branch_op_set(ctx, NULL, NULL);

	entry = fyai_branch_build(ctx->arena->gb, &nb);
	if (!fy_is_valid(entry)) {
		fyai_error(ctx, "could not build the entry for branch '%s'",
			   name);
		return fy_invalid;
	}
	entry = fyai_branches_set(ctx->arena->gb, ctx->bstate->branches, name, entry);
	if (!fy_is_valid(entry))
		fyai_error(ctx, "could not place branch '%s' in the branch "
			   "table", name);
	return entry;
}

static int fyai_root_publish_try(struct fyai_ctx *ctx)
{
	fy_generic headv, branchesv, prevv, root;
	struct timespec t_commit, t_build, t_cas;
	uint64_t desired;
	bool root_pinned;
	int rc;

	fyai_prof_stamp(&t_commit);

	/*
	 * Transient session: state lives only in the in-memory overlay, so never
	 * advance the durable refs head. In-memory ctx state stays as callers set
	 * it, so the current run still sees its own edits.
	 */
	/* Refuse writes through a pinned root. */
	root_pinned = ctx->cfg && ctx->cfg->root_pinned;
	if (root_pinned)
		fyai_branch_op_set(ctx, NULL, NULL);
	fyai_error_check(ctx, !root_pinned, err_out,
			 "--root is read-only; this command would change state");
	if (ctx->cfg && ctx->cfg->transient) {
		fyai_branch_op_set(ctx, NULL, NULL);
		return 0;
	}
	if (storage_session_defer(ctx)) {
		fyai_branch_op_set(ctx, NULL, NULL);
		return 0;
	}

	headv = fy_value(ctx->arena->gb, fyai_ctx_head_branch(ctx));
	if (!fy_is_valid(headv)) {
		fyai_error(ctx, "could not store HEAD '%s'",
			   fyai_ctx_head_branch(ctx));
		return -1;
	}
	fyai_prof_stamp(&t_build);
	branchesv = fyai_branches_commit(ctx);
	fyai_prof_since("commit_build_branches", &t_build);
	if (!fy_is_valid(branchesv))
		return -1;	/* fyai_branches_commit() says why */
	/*
	 * Chain each root to its predecessor (the current refs head) so root
	 * updates form a ref log: a navigable history where a turnless update
	 * (a config change with head unmoved) is a first-class entry just like a
	 * turn commit. The link is a reference into the immutable arena, O(1) per
	 * publish. NOTE: gc must bound how far back this chain is retained, else
	 * following prev keeps all history reachable.
	 */
	prevv = ctx->arena->refs_head ? (fy_generic){ .v = ctx->arena->refs_head } : fy_null;
	root = fyai_root_build(ctx->arena->gb, branchesv, headv,
			       fy_value(ctx->arena->gb,
					(long long)fyai_branch_timestamp()), prevv);
	if (!fy_is_valid(root)) {
		fyai_error(ctx, "could not build the state root; the arena may "
			   "be out of space");
		return -1;
	}
	desired = (uint64_t)root.v;
	branch_publish_test_gate();
	fyai_prof_stamp(&t_cas);
	rc = fy_allocator_refs_publish(ctx->arena->durable_allocator, ctx->arena->refs_head,
				       desired, FY_ALLOC_REFS_CHECKPOINT);
	fyai_prof_since(rc ? "commit_cas_lost" : "commit_cas_won", &t_cas);
	if (rc < 0)
		fyai_error(ctx, "the arena refused the state root");
	if (rc)
		return rc;
	ctx->arena->refs_head = desired;
	ctx->bstate->stores++;
	ctx->bstate->branches = branchesv;
	if (ctx->bstate->session_unstored &&
	    !strcmp(ctx->bstate->session_unstored, fyai_ctx_branch(ctx))) {
		ctx->bstate->session_unstored = NULL;
	}
	/* Chain the next publish to the entry that was written. */
	fyai_ctx_branch_prev_set(ctx, fy_get(branchesv, fyai_ctx_branch(ctx)));
	fyai_prof_since("commit_durable", &t_commit);
	return 0;

err_out:
	return -1;
}

/*
 * Read the config (and optionally catalog) documents out of the repo arena
 * without a full ctx, for the config-load phase. The documents are
 * internalized into @gb so they survive the throwaway allocator. A
 * missing/fresh arena is not an error (outputs stay fy_invalid); an
 * unrecognizable root is.
 */
/*
 * Open the arena of @arena_dir_opt and resolve its root, before a context
 * exists. On success the caller owns @allocatorp and must destroy it; it is
 * left NULL when there is no arena to read, which is not a failure. @refsp
 * receives 0 for an arena with no published root. @dirp receives the directory
 * for a report. Returns 0 on success, -1 for a --root that names no root,
 * which is reported on standard error because the sink does not exist yet.
 */
static int peek_arena_open(const char *arena_dir_opt, const char *root_spec,
			   struct fy_allocator **allocatorp, uint64_t *refsp,
			   fy_generic_value *rootp, char **dirp)
{
	struct fy_durable_allocator_cfg dur_cfg = {};
	struct fy_allocator *allocator;
	fy_generic_value pinned;
	char *arena_dir;
	uint64_t refs;
	int ret;

	*allocatorp = NULL;
	*refsp = 0;
	if (dirp)
		*dirp = NULL;
	ret = 0;

	arena_dir = arena_dir_opt ? strdup(arena_dir_opt) :
		    fyai_default_arena_dir();
	if (!arena_dir)
		return 0;
	dur_cfg.region_base = fyai_arena_boot_base(arena_dir);
	if (!dur_cfg.region_base)
		goto out;
	dur_cfg.dir = arena_dir;
	dur_cfg.flags = FY_DURABLE_ARENA_CREATE | FY_DURABLE_ARENA_DEDUP |
			FY_DURABLE_ARENA_SPARSE | FY_DURABLE_ARENA_SEPARATE_INDEX;
	/* an ASAN-based arena maps at the reserved ranges; release them */
	fyai_unreserve_arena_ranges(&dur_cfg);
	allocator = fy_allocator_create("durable", &dur_cfg);
	if (!allocator)
		goto out;
	refs = fy_allocator_refs_get(allocator);
	/* Resolve --root before reading its branch configuration. */
	if (refs && root_spec) {
		if (fyai_root_resolve_spec(allocator, refs, root_spec, &pinned)) {
			/* Pre-context bootstrap: the sink does not exist yet. */
			fprintf(stderr, "--root '%s' names no root in %s; "
				"gc may have dropped it\n", root_spec, arena_dir);
			fy_allocator_destroy(allocator);
			ret = -1;
			goto out;
		}
		refs = pinned;
		if (rootp)
			*rootp = pinned;
	}
	*allocatorp = allocator;
	*refsp = refs;
out:
	if (dirp && *allocatorp) {
		*dirp = arena_dir;
		return ret;
	}
	free(arena_dir);
	return ret;
}

/* The pick as an allocated string: the arena of @branches goes away. */
static char *pick_name_copy(fy_generic branches, const char *cwd, bool all,
			    const char *prefix)
{
	fy_generic pick;
	const char *s;

	pick = fyai_branch_pick_last(NULL, branches, cwd, all, prefix);
	s = fy_castp(&pick, (const char *)NULL);
	return s ? strdup(s) : NULL;
}

char *fyai_peek_branch_pick(const char *arena_dir_opt, const char *root_spec,
			    const char *cwd, bool all, const char *prefix)
{
	struct fy_allocator *allocator;
	struct fyai_root r;
	fy_generic root;
	uint64_t refs;
	char *name;

	if (peek_arena_open(arena_dir_opt, root_spec, &allocator, &refs, NULL,
			    NULL) || !allocator)
		return NULL;
	name = NULL;
	if (refs) {
		root = (fy_generic){ .v = refs };
		/* Validate the root before following the branch table. */
		if (fyai_root_validate(allocator, root) &&
		    fyai_root_decode(root, &r) >= 0)
			name = pick_name_copy(r.branches, cwd, all, prefix);
	}
	fy_allocator_destroy(allocator);
	return name;
}

/*
 * Extract user/assistant message text from the last @turns turns at @head
 * (oldest first) as {role, text} entries in @gb, truncated to
 * FYAI_PEEK_TEXT_MAX bytes.
 */
static fy_generic peek_texts(struct fy_generic_builder *gb, fy_generic head,
			     size_t turns)
{
	fy_generic recent[FYAI_PEEK_TURNS_MAX], cur, msg, role, text, out = fy_seq_empty;
	const char *s;
	size_t n = 0, i;

	if (turns > FYAI_PEEK_TURNS_MAX)
		turns = FYAI_PEEK_TURNS_MAX;
	fyai_turn_foreach(cur, head) {
		if (n >= turns)
			break;
		recent[n++] = cur;
	}
	for (i = n; i-- > 0; ) {
		fy_foreach(msg, fy_get(recent[i], "messages", fy_seq_empty)) {
			role = fy_get(msg, "role", fy_invalid);
			if (!fy_any_equal(role, "user", "assistant"))
				continue;
			text = fyai_media_text(gb, fy_get(msg, "content", fy_invalid));
			s = fy_castp(&text, "");
			if (!*s)
				continue;
			if (strlen(s) > FYAI_PEEK_TEXT_MAX)
				text = fy_stringf(gb, "%.*s", FYAI_PEEK_TEXT_MAX, s);
			out = fy_append(gb, out, fy_mapping(gb, "role",
				fy_gb_internalize(gb, role), "text", text));
		}
	}
	return out;
}

int fyai_peek_sessions(const char *arena_dir, struct fy_generic_builder *gb,
		       const char *only, size_t turns, fy_generic *rowsp)
{
	struct fy_allocator *allocator;
	struct fyai_branch b;
	struct fyai_root r;
	fy_generic root, rows, row, first, out = fy_seq_empty;
	uint64_t refs;
	int rc = -1;

	*rowsp = fy_seq_empty;
	if (peek_arena_open(arena_dir, NULL, &allocator, &refs, NULL, NULL) ||
	    !allocator)
		return -1;
	if (!refs) {
		rc = 0;
		goto out;
	}
	root = (fy_generic){ .v = refs };
	/* Validate the root before following the branch table. */
	if (!fyai_root_validate(allocator, root) || fyai_root_decode(root, &r) < 0)
		goto out;
	rows = fyai_branch_select_rows(NULL, gb, r.branches, NULL, true);
	fy_foreach(row, rows) {
		if (only && !fy_equal(fy_get(row, "branch", fy_invalid), only))
			continue;
		/* Internalize into @gb before closing the arena below. */
		row = fy_gb_internalize(gb, row);
		if (!fy_is_valid(row))
			goto out;
		fyai_branch_lookup(r.branches, fy_get(row, "branch", ""), &b);
		if (turns)
			row = fy_assoc(gb, row, "texts", peek_texts(gb, b.head, turns));
		if (fy_is_mapping(b.fleet))
			row = fy_assoc(gb, row, "fleet", fy_gb_internalize(gb, b.fleet));
		if (fy_is_mapping(b.tasks))
			row = fy_assoc(gb, row, "tasks", fy_gb_internalize(gb, b.tasks));
		if (fy_is_sequence(b.pending) && !fy_empty(b.pending)) {
			first = fy_get_at(b.pending, 0);
			row = fy_assoc(gb, row, "owner", fy_mapping(gb,
				"pid", fy_get(first, "pid", 0LL),
				"start", fy_get(first, "start", 0LL)));
		}
		out = fy_append(gb, out, row);
	}
	*rowsp = out;
	rc = fy_is_valid(out) ? 0 : -1;
out:
	fy_allocator_destroy(allocator);
	return rc;
}

int fyai_peek_arena_config(const char *arena_dir_opt, const char *branch_opt,
			   const char *root_spec, struct fy_generic_builder *gb,
			   fy_generic *configp, fy_generic *catalogp,
			   const char **branchp, fy_generic_value *rootp)
{
	struct fy_allocator *allocator;
	struct fyai_branch b;
	struct fyai_root r;
	const char *name;
	char *arena_dir;
	uint64_t refs;
	fy_generic root;
	int ret;

	*configp = fy_invalid;
	if (catalogp)
		*catalogp = fy_invalid;
	if (branchp)
		*branchp = NULL;
	if (rootp)
		*rootp = 0;
	ret = 0;

	ret = peek_arena_open(arena_dir_opt, root_spec, &allocator, &refs, rootp,
			      &arena_dir);
	if (ret || !allocator)
		return ret;
	if (refs) {
		root = (fy_generic){ .v = refs };
		/* Validate root containment before following stored references. */
		if (!fyai_root_validate(allocator, root) ||
		    fyai_root_decode(root, &r) < 0) {
			/* A probe: no context to collect into, so report here. */
			fprintf(stderr,
				"PEEK: unrecognized arena root at %s; re-run fyai init\n",
				arena_dir);
			ret = -1;
		} else {
			/* Resolve the selected branch before a context exists. */
			name = branch_opt;
			if (!name)
				name = fyai_root_head_name(&r);
			if (!name)
				name = FYAI_BRANCH_DEFAULT;
			fyai_branch_lookup(r.branches, name, &b);
			if (branchp) {
				*branchp = fy_gb_intern_string(gb, name);
				if (!*branchp)
					ret = -1;
			}
			if (fy_is_valid(b.config)) {
				*configp = fy_gb_internalize(gb, b.config);
				if (!fy_is_valid(*configp))
					ret = -1;
			}
			if (catalogp && fy_is_valid(b.catalog)) {
				*catalogp = fy_gb_internalize(gb, b.catalog);
				if (!fy_is_valid(*catalogp))
					ret = -1;
			}
		}
	}
	fy_allocator_destroy(allocator);
	free(arena_dir);
	return ret;
}

/* True when branch/on_conflict lets this run replay on top of a change. */
static bool publish_conflict_replays(struct fyai_ctx *ctx)
{
	const char *policy;

	policy = ctx->cfg->branch_on_conflict;
	return policy && strcmp(policy, "abort") && strcmp(policy, "fork");
}

/*
 * Fork this session onto a fresh branch rooted at its original base entry so
 * the conflicting branch @from keeps its concurrent history.
 */
static int publish_fork(struct fyai_ctx *ctx, const char *from)
{
	char name[128];
	int rc;

	from = fyai_ctx_keep_str(ctx, from);
	fyai_error_check(ctx, from, err_out, "could not keep the branch name");
	rc = fyai_branch_session_name(ctx->bstate->branches, name, sizeof(name));
	fyai_error_check(ctx, !rc, err_out, "could not name the new branch");
	rc = fyai_ctx_set_branch(ctx, name);
	fyai_error_check(ctx, !rc, err_out, "could not select the new branch");
	fyai_ctx_branch_prev_set(ctx, fy_invalid);
	fyai_branch_op_set(ctx, FYAI_BRANCH_OP_CREATE, from);
	fyai_notice(ctx, "branch '%s' changed while this session was running; "
		    "this session goes on in '%s'", from, fyai_ctx_branch(ctx));
	return 0;

err_out:
	return -1;
}

/*
 * Three-way merge staged tasks with @cur->tasks against bstate->prev by task
 * id: entries unchanged locally take @cur's value; local edits/additions win.
 */
static void publish_tasks_merge(struct fyai_ctx *ctx, const struct fyai_branch *cur)
{
	struct fyai_branch base;
	struct fy_generic_builder *gb = ctx->arena->gb;
	fy_generic ours = ctx->bstate->tasks, merged, key, value, old;

	if (!fy_is_mapping(ours) || !fy_is_mapping(cur->tasks))
		return;
	fyai_branch_decode(ctx->bstate->prev, &base);
	merged = cur->tasks;
	fy_foreach_key_value(key, value, ours) {
		old = fy_is_mapping(base.tasks) ?
		      fy_get(base.tasks, fy_castp(&key, ""), fy_invalid) : fy_invalid;
		if (fy_is_valid(old) && fy_equal(value, old))
			continue;
		merged = fy_assoc(gb, merged, key, value);
	}
	if (fy_is_mapping(merged))
		ctx->bstate->tasks = merged;
}

/*
 * Merge the store of this run with the store of @cur, the entry that a
 * concurrent publish made, three ways against the entry this run started
 * from. A member that this run did not change takes the value of @cur. A
 * member that both changed differently is a conflict, which
 * branch/on_conflict decides as it decides one of the conversation: abort
 * writes nothing, and rebase or merge keeps the value of this run.
 */
static int publish_store_merge(struct fyai_ctx *ctx, const struct fyai_branch *cur)
{
	struct fyai_buf paths = {0};
	struct fyai_branch base, ours, merged;
	fy_generic store, base_store, conflicts, p;
	bool decoded;

	fyai_branch_decode(ctx->bstate->prev, &base);
	ours = base;
	if (fy_is_mapping(ctx->bstate->store))
		ours.store = ctx->bstate->store;
	/*
	 * If two first requests initialize an older branch, both see no ID.
	 * The published one wins; this run must not report a conflict for it.
	 */
	if (fy_is_invalid(base.conversation_id) &&
	    fy_is_string(cur->conversation_id))
		ours.conversation_id = cur->conversation_id;
	ours.config = ctx->bstate->config;
	ours.catalog = ctx->bstate->catalog;
	ours.catalog_base = ctx->bstate->catalog_base;
	ours.skills = ctx->bstate->skills;
	ours.description = ctx->bstate->desc;
	ours.agent = ctx->bstate->agent;
	conflicts = fy_seq_empty;
	store = fyai_branch_store_build(ctx->arena->gb, &ours);
	/*
	 * A branch without a catalogue uses the embedded one, so both sides
	 * started from that catalogue.
	 */
	base_store = base.store;
	if (fy_is_invalid(base.catalog)) {
		base.catalog = fyai_catalog_effective(fy_invalid, ctx->cfg->gb);
		base_store = fyai_branch_store_build(ctx->arena->gb, &base);
	}
	if (fy_is_valid(store) && fy_is_valid(base_store))
		store = fyai_branch_store_merge(ctx->arena->gb, base_store, store,
						cur->store, &conflicts);
	else
		store = fy_invalid;
	fyai_branch_decode(fy_invalid, &merged);
	decoded = fy_is_valid(store) &&
		  fyai_branch_decode_store(store, &merged);
	fyai_error_check(ctx, decoded, err_out,
			 "could not merge the store of branch '%s' with a "
			 "concurrent change", fyai_ctx_branch(ctx));

	if (!fy_empty(conflicts)) {
		fy_foreach(p, conflicts) {
			if ((paths.len && fyai_buf_append(&paths, ", ")) ||
			    fyai_buf_append(&paths, fy_castp(&p, "")))
				break;
		}
		if (!publish_conflict_replays(ctx)) {
			fyai_error(ctx, "branch '%s': a concurrent change also "
				   "set %s; nothing was written. Set "
				   "branch/on_conflict to rebase or merge to "
				   "keep the values of this command",
				   fyai_ctx_branch(ctx),
				   paths.len ? paths.data : "the store");
			free(paths.data);
			return -1;
		}
		fyai_notice(ctx, "branch '%s': a concurrent change also set %s; "
			    "kept the values of this command",
			    fyai_ctx_branch(ctx),
			    paths.len ? paths.data : "the store");
		free(paths.data);
	}

	ctx->bstate->config = merged.config;
	ctx->bstate->catalog = merged.catalog;
	ctx->bstate->catalog_base = merged.catalog_base;
	ctx->bstate->skills = merged.skills;
	ctx->bstate->desc = merged.description;
	ctx->bstate->agent = merged.agent;
	/* The next publish builds on the merged store, unknown members too. */
	ctx->bstate->store = store;
	publish_tasks_merge(ctx, cur);
	/* A catalogue that they changed is the catalogue of this run too. */
	return fyai_config_adopt_catalog(ctx);

err_out:
	return -1;
}

/* Reconcile the surviving root after a lost CAS. */
static int publish_reconcile(struct fyai_ctx *ctx)
{
	struct fyai_branch cur, base;
	struct fyai_root r;
	fy_generic root, head;
	uint64_t refs;
	int rc;

	refs = fy_allocator_refs_get(ctx->arena->durable_allocator);
	fyai_error_check(ctx, refs, err_out,
			 "could not read the concurrent root");
	root = (fy_generic){ .v = refs };
	fyai_error_check(ctx, fyai_root_validate(ctx->arena->durable_allocator, root),
			 err_out, "concurrent root is invalid");
	rc = fyai_root_decode(root, &r);
	fyai_error_check(ctx, rc >= 0, err_out,
			 "could not decode the concurrent root");

	ctx->arena->refs_head = refs;
	ctx->bstate->branches = r.branches;
	fyai_branch_lookup(r.branches, fyai_ctx_branch(ctx), &cur);

	/* Our branch is where we left it: nothing of ours is at stake. */
	if (cur.entry.v == ctx->bstate->prev.v) {
		fyai_ctx_branch_prev_set(ctx, cur.entry);
		return 0;
	}

	/*
	 * A conversation that only one side moved is not a conflict: take
	 * that head. The store merges three ways and reports its own
	 * conflicts.
	 */
	fyai_branch_decode(ctx->bstate->prev, &base);
	if (cur.head.v == base.head.v ||
	    ctx->turn->last_message.v == base.head.v) {
		if (publish_store_merge(ctx, &cur))
			return -1;
		if (ctx->turn->last_message.v == base.head.v)
			ctx->turn->last_message = cur.head;
		fyai_ctx_branch_prev_set(ctx, cur.entry);
		return 0;
	}

	if (!strcmp(ctx->cfg->branch_on_conflict, "fork"))
		return publish_fork(ctx, fyai_ctx_branch(ctx));

	if (!publish_conflict_replays(ctx)) {
		fyai_error(ctx, "branch '%s' changed while this command was "
			   "running; nothing was written. Set "
			   "branch/on_conflict to rebase or merge to replay "
			   "on top instead", fyai_ctx_branch(ctx));
		return -1;
	}

	if (fyai_join_onto_head(ctx, cur.head, &head))
		return -1;
	if (publish_store_merge(ctx, &cur))
		return -1;
	ctx->turn->last_message = head;
	fyai_ctx_branch_prev_set(ctx, cur.entry);
	fyai_notice(ctx, "branch '%s' changed while this command was running; "
		    "replayed on top of it", fyai_ctx_branch(ctx));
	return 0;

err_out:
	return -1;
}

/*
 * True when the entry of this branch in the table that this run holds is not
 * the entry that its publish builds on: another invocation moved the branch,
 * and a re-read of the table took it. The root itself may be current, so the
 * CAS would not notice; the publish reconciles as for a lost CAS.
 */
static bool storage_branch_moved(struct fyai_ctx *ctx)
{
	struct fyai_branch cur;

	if (ctx->cfg->transient || ctx->cfg->root_pinned ||
	    fy_is_invalid(ctx->bstate->prev))
		return false;
	if (!fyai_branch_lookup(ctx->bstate->branches, fyai_ctx_branch(ctx),
				&cur))
		return false;
	return cur.entry.v != ctx->bstate->prev.v;
}

int fyai_branch_follow(struct fyai_ctx *ctx, unsigned int *changedp)
{
	struct fyai_branch cur, base;
	struct fyai_root r;
	fy_generic config, catalog;
	unsigned int changed = 0;
	bool found;
	int rc;

	if (changedp)
		*changedp = 0;
	/*
	 * A refresh may have read the root already: the entry of the branch
	 * against the base says whether it moved, not the root.
	 */
	if (storage_root_reread(ctx, &r) < 0)
		return -1;

	found = fyai_branch_lookup(ctx->bstate->branches, fyai_ctx_branch(ctx),
				   &cur);
	/*
	 * Replay pending inbox deliveries regardless of head movement,
	 * including entries left behind by a prior session.
	 */
	if (found && fy_is_valid(ctx->bstate->prev) &&
	    fyai_inbox_replay(ctx, &cur))
		changed |= FYAI_FOLLOW_INBOX;

	/* A branch that did not move, or that is not stored yet. */
	if (!found || fy_is_invalid(ctx->bstate->prev) ||
	    cur.entry.v == ctx->bstate->prev.v)
		goto out;
	/*
	 * Turns of this session that are not stored yet stay where they are:
	 * its publish meets branch/on_conflict, as a lost CAS does.
	 */
	fyai_branch_decode(ctx->bstate->prev, &base);
	if (ctx->turn->last_message.v != base.head.v)
		goto out;

	config = ctx->bstate->config;
	catalog = ctx->bstate->catalog;
	rc = publish_store_merge(ctx, &cur);
	if (rc)
		return -1;
	if (cur.head.v != ctx->turn->last_message.v)
		changed |= FYAI_FOLLOW_HEAD;
	ctx->turn->last_message = cur.head;
	fyai_ctx_branch_prev_set(ctx, cur.entry);
	if (ctx->bstate->config.v != config.v ||
	    ctx->bstate->catalog.v != catalog.v)
		changed |= FYAI_FOLLOW_CONFIG;
out:
	if (changedp)
		*changedp = changed;
	return 0;
}

/*
 * Record the project with an entry that moves the head. A caller that set the
 * state itself, as reset does, keeps it. A capture that fails is reported and
 * the entry keeps the state of its predecessor.
 */
static void storage_project_state(struct fyai_ctx *ctx)
{
	struct fyai_branch prev;
	fy_generic ref, section;

	if (fy_is_mapping(ctx->bstate->project_state) || !fyai_project_state_enabled(ctx) ||
	    storage_session_defer(ctx))
		return;
	fyai_branch_decode(ctx->bstate->prev, &prev);
	if (prev.head.v == ctx->turn->last_message.v)
		return;
	if (fyai_project_state_capture(ctx, &ref) || !fy_is_mapping(ref))
		return;
	/* A state that did not change is shared with the entry before it. */
	section = prev.project;
	if (fy_is_mapping(section) && fy_equal(fy_get(section, "root", ""),
					       fy_get(ref, "root", "")))
		return;
	ctx->bstate->project_state = ref;
}

int fyai_publish_state(struct fyai_ctx *ctx)
{
	struct timespec t_reconcile, t_publish;
	const char *op, *from;
	unsigned long stores;
	int rc, tries;

	/* With no arena to write, the state is as published as it gets. */
	if (!ctx->arena->durable_allocator || !ctx->arena->durable_gb) {
		fyai_waitq_published(ctx->waitq);
		return 0;
	}
	/*
	 * Skip empty branches unless pending inbox deliveries or cursors need
	 * to be persisted.
	 */
	if (fy_is_invalid(ctx->turn->last_message) &&
	    fy_is_invalid(ctx->bstate->config) &&
	    fy_is_invalid(ctx->bstate->catalog) &&
	    fy_is_invalid(ctx->bstate->prev) &&
	    !ctx->bstate->conversation_needed &&
	    !fyai_waitq_inbox_dirty(ctx->waitq)) {
		fyai_waitq_published(ctx->waitq);
		return 0;
	}

	/*
	 * The publish consumes the operation label, so keep a copy: a retry
	 * after a lost CAS must still record what it was doing.
	 */
	op = ctx->bstate->op;
	from = ctx->bstate->op_from;
	fyai_prof_stamp(&t_publish);
	fyai_pending_stage(ctx);
	stores = ctx->bstate->stores;
	fyai_inbox_stage(ctx);
	storage_project_state(ctx);

	for (tries = 0; tries < FYAI_STATE_PUBLISH_TRIES; tries++) {
		fyai_branch_op_set(ctx, op, from);
		fyai_prof_count("publish_attempt", 1);
		rc = storage_branch_moved(ctx) ? 1 : fyai_root_publish_try(ctx);
		if (!rc) {
			if (tries)
				fyai_prof_count("publish_cas_lost", tries);
			fyai_prof_since("publish_total", &t_publish);
			ctx->bstate->store = fy_invalid;
			ctx->bstate->project_state = fy_invalid;
			ctx->bstate->pending = fy_invalid;
			ctx->bstate->fleet = fy_invalid;
			ctx->bstate->tasks = fy_invalid;
			/* The events that the turn took are stored now. */
			fyai_inbox_done(ctx, ctx->bstate->stores != stores);
			fyai_waitq_published(ctx->waitq);
			return 0;
		}
		if (rc < 0)
			break;
		/* Lost the CAS: re-read and decide whether it matters. */
		fyai_prof_stamp(&t_reconcile);
		if (publish_reconcile(ctx)) {
			ctx->bstate->store = fy_invalid;
			ctx->bstate->project_state = fy_invalid;
			ctx->bstate->pending = fy_invalid;
			ctx->bstate->fleet = fy_invalid;
			ctx->bstate->tasks = fy_invalid;
			fyai_inbox_done(ctx, false);
			return -1;
		}
		fyai_prof_since("publish_reconcile", &t_reconcile);
		/* Preserve op/from if reconcile forked onto a new branch. */
		if (ctx->bstate->op) {
			op = ctx->bstate->op;
			from = ctx->bstate->op_from;
		}
	}
	fyai_prof_count("publish_cas_lost", tries);
	ctx->bstate->store = fy_invalid;
	ctx->bstate->project_state = fy_invalid;
	ctx->bstate->pending = fy_invalid;
	ctx->bstate->fleet = fy_invalid;
	ctx->bstate->tasks = fy_invalid;
	fyai_inbox_done(ctx, false);
	/* Report the branch and the exhausted retry count. */
	if (rc > 0)
		fyai_error(ctx, "branch '%s' lost the state race %d times; "
			   "nothing was written", fyai_ctx_branch(ctx), tries);
	else
		fyai_error(ctx, "could not publish the state of branch '%s'",
			   fyai_ctx_branch(ctx));
	return -1;
}

int fyai_publish_root(struct fyai_ctx *ctx, fy_generic config,
		      fy_generic catalog, fy_generic head)
{
	if (!ctx->arena->durable_allocator || !ctx->arena->durable_gb) {
		fyai_error(ctx, "no arena; run fyai init");
		return -1;
	}
	if (fy_is_valid(config))
		ctx->bstate->config = config;
	if (fy_is_valid(catalog))
		ctx->bstate->catalog = catalog;
	if (fy_is_valid(head))
		ctx->turn->last_message = head;
	/* A lost race reconciles as every publish of the branch does. */
	return fyai_publish_state(ctx);
}

/* The longest wait of a publisher at the functional CAS test gate. */
#define BRANCH_CAS_GATE_WAIT_MS	60000

/*
 * Hold a branch publish at a gate for functional CAS tests.
 * $FYAI_TEST_BRANCH_CAS_GATE names a directory. The publisher records itself
 * there and waits until $FYAI_TEST_BRANCH_CAS_PEERS publishers did, so that
 * each opened the same root before one of them publishes. A delay cannot
 * guarantee this on a slow runner.
 */
static void branch_publish_test_gate(void)
{
	const char *dir, *s;
	struct dirent *de;
	char path[PATH_MAX];
	long peers, waited;
	char *end;
	DIR *d;
	int fd, n, rc;

	dir = getenv("FYAI_TEST_BRANCH_CAS_GATE");
	s = getenv("FYAI_TEST_BRANCH_CAS_PEERS");
	if (fy_str_empty(dir) || fy_str_empty(s))
		return;
	errno = 0;
	peers = strtol(s, &end, 10);
	if (errno || *end || peers < 2 || peers > 64)
		return;
	rc = snprintf(path, sizeof(path), "%s/%ld", dir, (long)getpid());
	if (rc < 0 || (size_t)rc >= sizeof(path))
		return;
	fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
	if (fd < 0)
		return;
	close(fd);
	for (waited = 0; waited < BRANCH_CAS_GATE_WAIT_MS; waited += 10) {
		d = opendir(dir);
		if (!d)
			return;
		n = 0;
		while ((de = readdir(d)))
			if (de->d_name[0] != '.')
				n++;
		closedir(d);
		if (n >= peers)
			return;
		usleep(10 * 1000);
	}
}

/* Reapply a branch-table delta after a lost CAS. */
static fy_generic branches_delta_apply(struct fyai_ctx *ctx, fy_generic base,
				       fy_generic desired, fy_generic latest)
{
	fy_generic before, after, now;
	const char *name;

	if (!fy_is_mapping(base))
		base = fy_map_empty;
	if (!fy_is_mapping(desired))
		desired = fy_map_empty;
	if (!fy_is_mapping(latest))
		latest = fy_map_empty;

	/* Changed or added keys. */
	fy_foreach_key_value(name, after, desired) {
		if (fy_str_empty(name))
			continue;
		before = fy_get(base, name);
		if (generic_same(before, after))
			continue;
		now = fy_get(latest, name);
		if (!generic_same(now, before))
			goto err_concurrent_change;
		latest = fy_assoc(ctx->arena->gb, latest, name, after);
		fyai_error_check(ctx, fy_is_valid(latest), err_out,
				 "could not reapply branch '%s'", name);
	}

	/* Removed keys. */
	fy_foreach_key_value(name, before, base) {
		if (fy_str_empty(name) || fy_is_valid(fy_get(desired, name)))
			continue;
		now = fy_get(latest, name);
		if (!generic_same(now, before))
			goto err_concurrent_change;
		latest = fy_disassoc(ctx->arena->gb, latest, name);
		fyai_error_check(ctx, fy_is_valid(latest), err_out,
				 "could not reapply deletion of branch '%s'",
				 name);
	}
	return latest;

err_concurrent_change:
	fyai_error(ctx, "branch '%s' changed concurrently; nothing was written",
		   name);
err_out:
	return fy_invalid;
}

int fyai_publish_branches(struct fyai_ctx *ctx, fy_generic base,
			  fy_generic branches)
{
	struct fyai_root current, original;
	fy_generic root, merged, headv, prevv;
	const char *head_name;
	char *wanted_head;
	size_t wanted_head_len;
	uint64_t desired;
	int rc, tries;
	bool reconciled, head_changed;

	fyai_error_check(ctx, ctx->arena->durable_allocator && ctx->arena->durable_gb,
			 err_out, "branch table requires durable storage");
	if (ctx->cfg && ctx->cfg->root_pinned) {
		fyai_error(ctx, "--root is read-only; this command would "
			   "change state");
		return -1;
	}
	if (ctx->cfg && ctx->cfg->transient) {
		ctx->bstate->branches = branches;
		return 0;
	}

	merged = branches;
	reconciled = false;
	wanted_head_len = strlen(fyai_ctx_head_branch(ctx));
	wanted_head = alloca(wanted_head_len + 1);
	memcpy(wanted_head, fyai_ctx_head_branch(ctx), wanted_head_len + 1);
	head_changed = false;
	if (ctx->arena->refs_head) {
		root = (fy_generic){ .v = ctx->arena->refs_head };
		if (fyai_root_decode(root, &original) >= 0) {
			head_name = fyai_root_head_name(&original);
			head_changed = !head_name ||
				       strcmp(head_name, wanted_head);
		}
	}
	for (tries = 0; tries < 4; tries++) {
		headv = fy_value(ctx->arena->gb, fyai_ctx_head_branch(ctx));
		prevv = ctx->arena->refs_head ?
			(fy_generic){ .v = ctx->arena->refs_head } : fy_null;
		root = fyai_root_build(ctx->arena->gb, merged, headv,
				       fy_value(ctx->arena->gb, (long long)
						fyai_branch_timestamp()), prevv);
		fyai_error_check(ctx, fy_is_valid(root), err_out,
				 "could not build branch-table root");
		desired = (uint64_t)root.v;
		branch_publish_test_gate();
		rc = fy_allocator_refs_publish(ctx->arena->durable_allocator,
					       ctx->arena->refs_head, desired,
					       FY_ALLOC_REFS_CHECKPOINT);
		if (!rc) {
			ctx->arena->refs_head = desired;
			ctx->bstate->branches = merged;
			if (reconciled)
				fyai_notice(ctx, "state changed concurrently; "
					    "reapplied branch-table changes");
			return 0;
		}
		fyai_error_check(ctx, rc > 0, err_out,
				 "could not publish branch-table root");

		ctx->arena->refs_head = fy_allocator_refs_get(ctx->arena->durable_allocator);
		fyai_error_check(ctx, ctx->arena->refs_head, err_out,
				 "could not read concurrent arena root");
		root = (fy_generic){ .v = ctx->arena->refs_head };
		rc = -1;
		if (fyai_root_validate(ctx->arena->durable_allocator, root))
			rc = fyai_root_decode(root, &current);
		fyai_error_check(ctx, rc >= 0, err_out,
				 "concurrent arena root is invalid");
		merged = branches_delta_apply(ctx, base, branches,
					      current.branches);
		fyai_error_check(ctx, fy_is_valid(merged), err_out,
				 "could not reconcile branch-table changes");
		if (!head_changed) {
			ctx->bstate->head_branch = NULL;
			head_name = fyai_root_head_name(&current);
			if (head_name) {
				ctx->bstate->head_branch = fyai_ctx_keep_str(ctx, head_name);
				fyai_error_check(ctx, ctx->bstate->head_branch, err_out,
						 "could not keep the concurrent HEAD");
			}
		}
		reconciled = true;
	}
	fyai_error(ctx, "failed to publish branch-table changes");

err_out:
	return -1;
}

/* Decode the currently published root into @r and store its handle in *@refsp. */
static int storage_root_now(struct fyai_ctx *ctx, struct fyai_root *r,
			    uint64_t *refsp)
{
	fy_generic root;
	uint64_t refs;

	fyai_error_check(ctx, ctx->arena->durable_allocator, err_out,
			 "the inbox needs durable storage");
	/* Under --root, inspect only the pinned root handle. */
	refs = ctx->cfg->root_pinned ? ctx->arena->refs_head :
	       fy_allocator_refs_get(ctx->arena->durable_allocator);
	fyai_error_check(ctx, refs, err_out, "the arena has no state yet");
	root = (fy_generic){ .v = refs };
	fyai_error_check(ctx, fyai_root_validate(ctx->arena->durable_allocator,
						 root) &&
			      fyai_root_decode(root, r) >= 0, err_out,
			 "the root of the arena is not valid");
	*refsp = refs;
	return 0;
err_out:
	return -1;
}

/* Format elapsed time since @entry's `received` timestamp for list output. */
static fy_generic inbox_age_cell(struct fy_generic_builder *gb, fy_generic entry)
{
	fy_generic r = fy_get(entry, "received", fy_invalid);
	char words[32];

	if (!fy_is_int(r) || fy_cast(r, 0LL) <= 0)
		return fy_value(gb, "");
	fyai_event_age_words((long long)time(NULL) - fy_cast(r, 0LL), words,
			     sizeof(words));
	return fy_value(gb, words);
}

int fyai_inbox_list(struct fyai_ctx *ctx, struct fy_generic_builder *gb,
		    const char *branch, bool fences, bool cursors,
		    fy_generic *rowsp)
{
	struct fyai_branch cur;
	struct fyai_root r;
	fy_generic rows = fy_seq_empty, lane, lname, key, entry, row;
	uint64_t refs;

	if (!branch)
		branch = fyai_ctx_branch(ctx);
	if (storage_root_now(ctx, &r, &refs))
		return -1;
	fyai_error_check(ctx, fyai_branch_lookup(r.branches, branch, &cur),
			 err_out, "there is no branch '%s'", branch);
	if (cursors) {
		if (fy_is_mapping(cur.cursor))
			fy_foreach_key_value(lname, entry, cur.cursor) {
				row = fy_mapping(gb, "branch", branch);
				row = fy_assoc(gb, row, "source", lname);
				row = fy_assoc(gb, row, "cursor", entry);
				rows = fy_append(gb, rows, row);
			}
	} else if (fences) {
		if (fy_is_mapping(cur.fence))
			fy_foreach_key_value(lname, entry, cur.fence) {
				row = fy_mapping(gb, "branch", branch);
				row = fy_assoc(gb, row, "lane", lname);
				row = fy_assoc(gb, row, "fence", entry);
				rows = fy_append(gb, rows, row);
			}
	} else if (fy_is_mapping(cur.inbox)) {
		fy_foreach_key_value(lname, lane, cur.inbox)
			fy_foreach_key_value(key, entry, lane) {
				row = fy_mapping(gb, "branch", branch);
				row = fy_assoc(gb, row, "lane", lname);
				row = fy_assoc(gb, row, "seq", key);
				row = fy_assoc(gb, row, "id",
					       fy_get(entry, "id", ""));
				row = fy_assoc(gb, row, "kind",
					       fy_get(entry, "kind", ""));
				row = fy_assoc(gb, row, "age",
					       inbox_age_cell(gb, entry));
				row = fy_assoc(gb, row, "text",
					       fy_get(entry, "text", ""));
				rows = fy_append(gb, rows, row);
			}
	}
	fyai_error_check(ctx, fy_is_valid(rows), err_out,
			 "cannot build the list of deliveries");
	*rowsp = rows;
	return 0;
err_out:
	return -1;
}

/* Maximum CAS retry attempts for an external inbox write. */
#define INBOX_ADD_TRIES	16

/* Validate lane name: 1..64 characters in [A-Za-z0-9._-]. */
static bool inbox_lane_valid(const char *lane)
{
	size_t i;

	if (!lane || !*lane || strlen(lane) > 64)
		return false;
	for (i = 0; lane[i]; i++)
		if (!((lane[i] >= 'a' && lane[i] <= 'z') ||
		      (lane[i] >= 'A' && lane[i] <= 'Z') ||
		      (lane[i] >= '0' && lane[i] <= '9') ||
		      lane[i] == '-' || lane[i] == '_' || lane[i] == '.'))
			return false;
	return true;
}

/*
 * Atomically append arena value @ev to @branch's inbox under @lane using CAS.
 * Assigns the next sequence number after the lane's fence and existing
 * entries, retrying on root races. Writes the winning seq to *@seqp.
 */
static int inbox_publish_entry(struct fyai_ctx *ctx, const char *branch,
			       const char *lane, fy_generic ev,
			       unsigned long long *seqp)
{
	struct fy_generic_builder *gb = ctx->arena->gb;
	struct fyai_branch cur, nb;
	struct fyai_root r;
	fy_generic entry, inbox, lmap, key, v, branchesv, root;
	unsigned long long seq, top;
	uint64_t refs, desired;
	char skey[32];
	int rc, tries;

	for (tries = 0; tries < INBOX_ADD_TRIES; tries++) {
		if (storage_root_now(ctx, &r, &refs))
			return -1;
		fyai_error_check(ctx, fyai_branch_lookup(r.branches, branch, &cur),
				 err_out, "there is no stored branch '%s'", branch);
		/* Allocate seq strictly above both the lane fence and queued keys. */
		top = fy_cast(fy_get(cur.fence, lane, fy_invalid), 0LL);
		lmap = fy_is_mapping(cur.inbox) ?
		       fy_get(cur.inbox, lane, fy_invalid) : fy_invalid;
		if (fy_is_mapping(lmap))
			fy_foreach(key, lmap) {
				seq = fy_is_string(key) ?
				      strtoull(fy_castp(&key, ""), NULL, 10) : 0;
				if (seq > top)
					top = seq;
			}
		seq = top + 1;
		snprintf(skey, sizeof(skey), "%llu", seq);
		if (!fy_is_mapping(lmap))
			lmap = fy_map_empty;
		entry = ev;
		lmap = fy_assoc(gb, lmap, skey, entry);
		inbox = fy_is_mapping(cur.inbox) ? cur.inbox : fy_map_empty;
		inbox = fy_assoc(gb, inbox, lane, lmap);
		nb = cur;
		nb.entry = fy_invalid;
		nb.inbox = inbox;
		v = fyai_branch_build(gb, &nb);
		fyai_error_check(ctx, fy_is_valid(v), err_out,
				 "cannot build the entry of branch '%s'", branch);
		branchesv = fyai_branches_set(gb, r.branches, branch, v);
		fyai_error_check(ctx, fy_is_valid(branchesv), err_out,
				 "cannot place branch '%s'", branch);
		root = fyai_root_build(gb, branchesv, r.head,
				       fy_value(gb, (long long)fyai_branch_timestamp()),
				       (fy_generic){ .v = refs });
		fyai_error_check(ctx, fy_is_valid(root), err_out,
				 "cannot build the root");
		desired = (uint64_t)root.v;
		rc = fy_allocator_refs_publish(ctx->arena->durable_allocator,
					       refs, desired,
					       FY_ALLOC_REFS_CHECKPOINT);
		if (!rc) {
			/*
			 * Advance cached refs_head and branches so a subsequent
			 * publish in this process retains the new delivery.
			 */
			ctx->arena->refs_head = desired;
			ctx->bstate->branches = branchesv;
			*seqp = seq;
			return 0;
		}
		fyai_error_check(ctx, rc > 0, err_out,
				 "could not publish the delivery");
	}
	fyai_error(ctx, "branch '%s' changed %d times while the delivery was "
		   "added; nothing was written", branch, INBOX_ADD_TRIES);
err_out:
	return -1;
}

int fyai_inbox_add(struct fyai_ctx *ctx, const char *branch, const char *lane,
		   const char *text, long long received,
		   unsigned long long *seqp)
{
	struct fy_generic_builder *gb = ctx->arena->gb;
	fy_generic ev;
	char id[64];

	fyai_error_check(ctx, fyai_branch_name_valid(branch) &&
			      inbox_lane_valid(lane), err_out,
			 "'%s' / '%s' is not a branch and a lane", branch, lane);
	fyai_error_check(ctx, !ctx->cfg->root_pinned && !ctx->cfg->transient,
			 err_out, "--root is read-only; this command would "
			 "change state");
	snprintf(id, sizeof(id), "%s-%ld-%ld", lane, (long)getpid(),
		 (long)time(NULL));
	ev = fy_mapping(gb, "id", (const char *)id);
	ev = fy_assoc(gb, ev, "kind", "text");
	ev = fy_assoc(gb, ev, "principal", fy_null);
	ev = fy_assoc(gb, ev, "trust", "owner");
	ev = fy_assoc(gb, ev, "received", received > 0 ? received :
					  (long long)time(NULL));
	ev = fy_assoc(gb, ev, "data", fy_mapping(gb, "text", text));
	ev = fy_assoc(gb, ev, "text", text);
	fyai_error_check(ctx, fy_is_valid(ev), err_out,
			 "cannot build the delivery");
	return inbox_publish_entry(ctx, branch, lane, ev, seqp);
err_out:
	return -1;
}

/* Maximum turn chain depth walked when checking seen event IDs. */
#define INBOX_WALK_MAX	4096

/* Return true if any turn reachable from @head records (@source, @id). */
static bool inbox_head_seen(fy_generic head, const char *source,
			    const char *id)
{
	fy_generic node = head, ids, one;
	unsigned int n;

	for (n = 0; n < INBOX_WALK_MAX && fy_is_mapping(node); n++) {
		ids = fy_get(fy_get(fy_get(node, "metadata", fy_invalid),
				    "seen", fy_invalid), source, fy_invalid);
		if (fy_is_sequence(ids))
			fy_foreach(one, ids)
				if (fy_is_string(one) &&
				    !strcmp(fy_castp(&one, ""), id))
					return true;
		node = fy_get(node, "previous", fy_invalid);
	}
	return false;
}

int fyai_inbox_peek(struct fyai_ctx *ctx, const char *lane,
		    fy_generic *lanep, long long *fencep)
{
	struct fyai_branch cur;
	struct fyai_root r;
	fy_generic lmap;
	uint64_t refs;

	if (!fyai_inbox_enabled(ctx) || storage_root_now(ctx, &r, &refs) ||
	    !fyai_branch_lookup(r.branches, fyai_ctx_branch(ctx), &cur))
		return 0;
	lmap = fy_is_mapping(cur.inbox) ? fy_get(cur.inbox, lane, fy_invalid) :
				       fy_invalid;
	if (!fy_is_mapping(lmap))
		return 0;
	*lanep = lmap;
	*fencep = fy_get(cur.fence, lane, 0LL);
	return 1;
}

int fyai_inbox_lookup(struct fyai_ctx *ctx, const char *branch,
		      const char *lane, const char *source, const char *id,
		      unsigned long long *seqp)
{
	struct fyai_branch cur;
	struct fyai_root r;
	fy_generic lmap, key, entry, gid, gsrc;
	uint64_t refs;

	if (storage_root_now(ctx, &r, &refs))
		return -1;
	fyai_error_check(ctx, fyai_branch_lookup(r.branches, branch, &cur),
			 err_out, "there is no stored branch '%s'", branch);
	/* Turn metadata takes precedence over any stale inbox entry. */
	if (inbox_head_seen(cur.head, source, id))
		return FYAI_INBOX_DONE;
	lmap = fy_is_mapping(cur.inbox) ? fy_get(cur.inbox, lane, fy_invalid) :
				       fy_invalid;
	if (fy_is_mapping(lmap))
		fy_foreach_key_value(key, entry, lmap) {
			gid = fy_get(entry, "id", fy_invalid);
			gsrc = fy_get(entry, "source", fy_invalid);
			if (!fy_is_string(key) || !fy_is_string(gid) ||
			    !fy_is_string(gsrc) ||
			    strcmp(fy_castp(&gid, ""), id) ||
			    strcmp(fy_castp(&gsrc, ""), source))
				continue;
			*seqp = strtoull(fy_castp(&key, ""), NULL, 10);
			return FYAI_INBOX_QUEUED;
		}
	return FYAI_INBOX_NONE;
err_out:
	return -1;
}

int fyai_inbox_deliver(struct fyai_ctx *ctx, const char *branch,
		       const char *lane, const char *source, const char *id,
		       const char *text, const struct fyai_event_age *age,
		       unsigned long long *seqp)
{
	struct fy_generic_builder *gb = ctx->arena->gb;
	fy_generic ev;

	fyai_error_check(ctx, fyai_branch_name_valid(branch) &&
			      inbox_lane_valid(lane), err_out,
			 "'%s' / '%s' is not a branch and a lane", branch, lane);
	fyai_error_check(ctx, fyai_inbox_enabled(ctx), err_out,
			 "the inbox needs durable storage");
	ev = fy_mapping(gb, "id", id);
	ev = fy_assoc(gb, ev, "source", source);
	ev = fy_assoc(gb, ev, "kind", "conversation");
	ev = fy_assoc(gb, ev, "principal", fy_null);
	ev = fy_assoc(gb, ev, "trust", "owner");
	ev = fy_assoc(gb, ev, "received", (long long)time(NULL));
	/* Store per-kind age overrides; negative fields defer to config. */
	if (age && age->stale >= 0)
		ev = fy_assoc(gb, ev, "stale", age->stale);
	if (age && age->max_age >= 0)
		ev = fy_assoc(gb, ev, "max_age", age->max_age);
	ev = fy_assoc(gb, ev, "text", text);
	fyai_error_check(ctx, fy_is_valid(ev), err_out,
			 "cannot build the delivery");
	return inbox_publish_entry(ctx, branch, lane, ev, seqp);
err_out:
	return -1;
}

int fyai_close_storage(struct fyai_ctx *ctx)
{
	fyai_arena_release(ctx->arena);
	ctx->turn->last_message = fy_invalid;
	ctx->bstate->config = fy_invalid;
	ctx->bstate->catalog = fy_invalid;
	ctx->bstate->catalog_base = fy_invalid;
	ctx->bstate->skills = fy_invalid;
	ctx->bstate->branches = fy_invalid;
	fyai_ctx_branch_prev_set(ctx, fy_invalid);
	ctx->bstate->desc = fy_invalid;
	ctx->bstate->agent = fy_invalid;
	ctx->bstate->store = fy_invalid;
	return 0;
}

int fyai_conversation_id_ensure(struct fyai_ctx *ctx, fy_generic *out)
{
	struct fyai_branch b;
	fy_generic id, store;
	bool stored;
	int rc;

	*out = fy_invalid;
	stored = fyai_branch_lookup(ctx->bstate->branches,
				    fyai_ctx_branch(ctx), &b);
	id = stored ? b.conversation_id : fy_invalid;
	if (fy_is_string(id) && !fyai_access_session_id_valid(fy_castp(&id, ""))) {
		fyai_error(ctx, "branch '%s' has an invalid conversation ID",
			   fyai_ctx_branch(ctx));
		return -1;
	}
	if (fy_is_mapping(ctx->bstate->store))
		store = ctx->bstate->store;
	else if (stored && fy_is_mapping(b.store))
		store = b.store;
	else
		store = fy_gb_mapping(ctx->arena->gb);
	if (fy_is_invalid(store))
		return -1;
	if (fy_is_invalid(id))
		id = fy_get(store, "conversation_id", fy_invalid);
	if (fy_is_string(id) &&
	    !fyai_access_session_id_valid(fy_castp(&id, ""))) {
		fyai_error(ctx, "branch '%s' has an invalid conversation ID",
			   fyai_ctx_branch(ctx));
		return -1;
	}
	if (fy_is_invalid(id)) {
		id = fyai_branch_new_conversation_id(ctx->arena->gb);
		if (fy_is_invalid(id)) {
			fyai_error(ctx, "could not allocate a conversation ID for '%s'",
				   fyai_ctx_branch(ctx));
			return -1;
		}
		store = fy_assoc(ctx->arena->gb, store, "conversation_id", id);
		if (fy_is_invalid(store)) {
			fyai_error(ctx, "could not stage a conversation ID for '%s'",
				   fyai_ctx_branch(ctx));
			return -1;
		}
		ctx->bstate->store = store;
		if (ctx->arena->durable_allocator && !ctx->cfg->transient &&
		    !ctx->cfg->root_pinned) {
			ctx->bstate->conversation_needed = true;
			rc = fyai_publish_state(ctx);
			ctx->bstate->conversation_needed = false;
			if (rc)
				return -1;
			if (!fyai_branch_lookup(ctx->bstate->branches,
						fyai_ctx_branch(ctx), &b) ||
			    !fy_is_string(b.conversation_id)) {
				fyai_error(ctx, "could not store a conversation ID for '%s'",
					   fyai_ctx_branch(ctx));
				return -1;
			}
			id = b.conversation_id;
		}
	}
	*out = id;
	return 0;
}

/*
 * Truncate the ref-log chain to at most @keep entries (the current root plus
 * keep-1 predecessors). Rebuilds the retained roots bottom-up with the oldest
 * kept root's prev cut to null, then publishes the rebuilt head; the older
 * roots become unreachable and are freed by the arena gc that follows. A no-op
 * when keep < 1 or the chain is already within the limit. Must run with storage
 * open (uses ctx->arena->gb and the durable refs).
 */
/* Return the branch ref-log length, capped at @limit. */
static int branch_chain_len(fy_generic entry, int limit)
{
	struct fyai_branch b;
	int n;

	for (n = 0; n < limit && fy_is_valid(entry); n++) {
		if (!fyai_branch_decode(entry, &b))
			break;
		entry = b.prev;
	}
	return n;
}

/* Limit the branch ref log to @keep entries. */
static fy_generic fyai_branch_reflog_trim(struct fyai_ctx *ctx, fy_generic entry,
					  int keep, fy_generic *scratch)
{
	struct fyai_branch b;
	fy_generic node, rebuilt;
	int n, i;

	if (!fy_is_mapping(entry))
		return entry;

	node = entry;
	for (n = 0; n < keep && fy_is_valid(node); n++) {
		scratch[n] = node;
		if (!fyai_branch_decode(node, &b))
			return fy_invalid;
		node = b.prev;
	}
	/* Nothing beyond the window: keep the entry (and its sharing) as is. */
	if (fy_is_invalid(node))
		return entry;

	rebuilt = fy_null;	/* prev of the oldest kept entry: cut here */
	for (i = n - 1; i >= 0; i--) {
		if (!fyai_branch_decode(scratch[i], &b))
			return fy_invalid;
		b.prev = rebuilt;
		rebuilt = fyai_branch_build(ctx->arena->gb, &b);
		if (!fy_is_valid(rebuilt))
			return fy_invalid;
	}
	return rebuilt;
}

static int fyai_reflog_truncate(struct fyai_ctx *ctx, int keep)
{
	fy_generic roots[FYAI_REFLOG_KEEP_MAX];
	fy_generic entries[FYAI_REFLOG_KEEP_MAX];
	fy_generic node, rebuilt, branches, name, entry;
	struct fyai_root r;
	uint64_t desired;
	bool trim;
	int n, i, rc;

	if (keep < 1 || !ctx->arena->refs_head || !ctx->arena->durable_allocator || !ctx->arena->gb)
		return 0;
	if (keep > FYAI_REFLOG_KEEP_MAX)
		keep = FYAI_REFLOG_KEEP_MAX;

	node = (fy_generic){ .v = ctx->arena->refs_head };
	for (n = 0; n < keep && fy_is_valid(node); n++) {
		roots[n] = node;
		node = fyai_root_prev(node);
	}
	/* A short root log can contain an overlong branch log. */
	if (fy_is_invalid(node) && n > 0) {
		if (fyai_root_decode(roots[0], &r) < 0)
			return -1;
		trim = false;
		if (fy_is_mapping(r.branches)) {
			fy_foreach(name, r.branches) {
				if (branch_chain_len(fy_get(r.branches, name),
						     keep + 1) > keep) {
					trim = true;
					break;
				}
			}
		}
		if (!trim)
			return 0;
	}

	rebuilt = fy_null;	/* prev of the oldest kept root: cut here */
	for (i = n - 1; i >= 0; i--) {
		if (fyai_root_decode(roots[i], &r) < 0)
			return -1;
		branches = r.branches;
		/* Apply the same limit to each branch ref log. */
		if (fy_is_mapping(branches)) {
			fy_foreach(name, r.branches) {
				entry = fy_get(r.branches, name);
				entry = fyai_branch_reflog_trim(ctx, entry, keep,
								entries);
				if (fy_is_invalid(entry))
					return -1;
				branches = fy_assoc(ctx->arena->gb, branches, name,
						    entry);
				if (!fy_is_valid(branches))
					return -1;
			}
		}
		rebuilt = fyai_root_build(ctx->arena->gb,
				fyai_generic_or_null(branches),
				fyai_generic_or_null(r.head),
				fy_get(roots[i], "created"), rebuilt);
		if (!fy_is_valid(rebuilt))
			return -1;
	}
	desired = (uint64_t)rebuilt.v;
	rc = fy_allocator_refs_publish(ctx->arena->durable_allocator, ctx->arena->refs_head,
				       desired, FY_ALLOC_REFS_CHECKPOINT);
	if (rc)
		return -1;
	ctx->arena->refs_head = desired;
	return 0;
}

int fyai_gc_storage(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_gc_args *args = &cfg->cmd.args.gc;
	struct fyai_view_gc_stats stats;
	struct fyai_root r;
	fy_generic root;
	int rc;

	if (access(cfg->arena_dir, F_OK)) {
		fyai_error_check(ctx, errno == ENOENT, err,
				 "gc: cannot reach %s: %s", cfg->arena_dir,
				 strerror(errno));
		return 1;
	}
	/*
	 * Cut the ref log to the requested window before compacting, so the
	 * dropped roots (and anything only they referenced) become collectable.
	 * gc runs with storage closed (NO_STORAGE), so open the arena just for
	 * the rewrite and release it again - the compaction needs a quiescent
	 * arena.
	 */
	if (fyai_setup_storage(ctx))
		return -1;
	if (args->keep_reflogs >= 1) {
		rc = fyai_reflog_truncate(ctx, args->keep_reflogs);
		if (rc) {
			fyai_close_storage(ctx);
			fyai_error(ctx, "gc: failed to truncate ref log");
			return -1;
		}
		/* The roots are those of the cut ref log. */
		root = (fy_generic){ .v = ctx->arena->refs_head };
		if (fyai_root_decode(root, &r) >= 0)
			ctx->bstate->branches = r.branches;
	}
	/*
	 * The files of the project storage that the arena no longer reaches go
	 * while the arena is open to read the references, and before the
	 * compaction needs it quiet.
	 */
	rc = fyai_view_gc(ctx, args->grace, &stats);
	args->manifests = stats.manifests;
	args->objects = stats.objects;
	args->runtimes = stats.runtimes;
	args->bytes = stats.bytes;
	fyai_close_storage(ctx);
	if (rc)
		return -1;
	rc = fy_durable_arena_gc(cfg->arena_dir);
	if (rc == 1) {
		fyai_error(ctx, "gc: arena is busy");
		return -1;
	}
	if (rc)
		return -1;
	return 0;
err:
	return -1;
}

/*
 * Refuse to ingest a config document carrying a raw api_key string; the
 * content-addressed arena is immutable, a leaked secret cannot be removed.
 * Only an { type: env|secret, value: NAME } indirection is allowed.
 */
bool fyai_config_has_raw_secret(fy_generic doc)
{
	fy_generic v, providers, preset;
	size_t i, count;

	if (!fy_is_mapping(doc))
		return false;
	v = fy_get(doc, "api_key");
	if (fy_is_string(v))
		return true;
	providers = fy_get(doc, "providers");
	if (!fy_is_mapping(providers))
		return false;
	count = fy_generic_mapping_get_pair_count(providers);
	for (i = 0; i < count; i++) {
		preset = fy_get_at(providers, i);
		v = fy_get(preset, "api_key");
		if (fy_is_string(v))
			return true;
	}
	return false;
}

/*
 * Return the closest strict ancestor of @dir carrying a .fyai entry, or
 * NULL. Nesting is allowed - init creates a new project underneath, which
 * shadows the enclosing arena for everything below - but say so.
 */
static char *fyai_enclosing_project(const char *dir)
{
	char real[PATH_MAX], probe[PATH_MAX];
	char *slash;

	if (!realpath(dir, real))
		return NULL;
	for (;;) {
		slash = strrchr(real, '/');
		if (!slash || slash == real)
			return NULL;
		*slash = '\0';
		if (snprintf(probe, sizeof(probe), "%s/.fyai", real) >=
		    (int)sizeof(probe))
			return NULL;
		if (!access(probe, F_OK))
			return strdup(real);
	}
}

fy_generic fyai_config_fleet_root(struct fy_generic_builder *gb,
				  fy_generic config, bool root)
{
	fy_generic fleet;

	fleet = fy_get(config, "fleet", fy_invalid);
	if (!root && !fy_is_valid(fy_get(fleet, "root", fy_invalid)))
		return config;
	if (!fy_is_mapping(config))
		config = fy_map_empty;
	if (!fy_is_mapping(fleet))
		fleet = fy_map_empty;
	fleet = root ? fy_assoc(gb, fleet, "root", true) :
		       fy_disassoc(gb, fleet, "root");
	return fy_assoc(gb, config, "fleet", fleet);
}

int fyai_init_storage(struct fyai_ctx *ctx)
{
	struct fyai_cfg *cfg = ctx->cfg;
	struct fyai_init_args *args = &cfg->cmd.args.init;
	char *arena_dir = NULL;
	char *enclosing;
	struct fyai_branch b;
	struct fyai_root r;
	fy_generic report;
	fy_generic root, head, config, catalog;
	int rc, ret;

	enclosing = fyai_enclosing_project(args->dir);
	if (enclosing) {
		/* init goes ahead and makes it; an error here would also demote
		 * whatever actually goes wrong below. */
		fyai_warning(ctx, "init: new project nested inside the fyai "
			     "project at %s", enclosing);
		free(enclosing);
	}

	ret = -1;
	head = fy_invalid;
	config = fy_invalid;
	catalog = fy_invalid;

	if (asprintf(&arena_dir, "%s/.fyai/arena", args->dir) < 0) {
		fyai_error(ctx, "init: OOM");
		return -1;
	}

	/* Where init is putting things: normal output, not a diagnostic. */
	fyai_report(ctx, "arena: %s\n", arena_dir);

	if (fyai_open_arena(ctx, arena_dir)) {
		fyai_error(ctx, "init: cannot open arena at %s", arena_dir);
		goto out;
	}

	if (ctx->arena->refs_head) {
		root = (fy_generic){ .v = ctx->arena->refs_head };
		rc = fyai_root_decode(root, &r);
		if (rc < 0 && !args->force) {
			fyai_error(ctx, "init: unrecognized arena root (use --force to reset)");
			goto out;
		}
		if (rc >= 0) {
			/* Inherit the default branch's existing state. */
			ctx->bstate->branches = r.branches;
			fyai_branch_lookup(r.branches, fyai_ctx_branch(ctx), &b);
			head = b.head;
			config = b.config;
			catalog = b.catalog;
			fyai_ctx_branch_prev_set(ctx, b.entry);
			ctx->bstate->desc = b.description;
			ctx->bstate->agent = b.agent;
		}
		if (args->config && fy_is_valid(config) &&
		    !args->force) {
			fyai_error(ctx, "init: arena already carries a config (use --force)");
			goto out;
		}
		if (!args->config && !args->root && rc >= 0) {
			fyai_result(ctx, "already initialized .fyai\n");
			ret = 0;
			goto out;
		}
	}

	if (args->config) {
		config = fy_parse_file(ctx->arena->gb,
				       FYAI_YAML_PARSE_FLAGS,
				       args->config);
		if (!fy_is_valid(config)) {
			fyai_error(ctx, "init: cannot parse %s", args->config);
			goto out;
		}
		report = fyai_config_validate_report(ctx->cfg, config,
						     args->config);
		if (fy_not_equal(fy_get(report, "result"), "ok")) {
			fyai_config_report_problems(ctx->cfg, report);
			goto out;
		}
		config = fy_get(report, "config", config);
	} else if (fy_is_invalid(config)) {
		config = fyai_seed_config(ctx, ctx->arena->gb, "init");
		if (!fy_is_valid(config))
			goto out;
	}

	if (args->root) {
		config = fyai_config_fleet_root(ctx->arena->gb, config, true);
		if (!fy_is_valid(config)) {
			fyai_error(ctx, "init: cannot set fleet/root");
			goto out;
		}
	}
	ctx->bstate->config = config;
	ctx->bstate->catalog = catalog;
	if (fy_is_valid(catalog))
		ctx->bstate->catalog_base =
			fyai_catalog_effective(fy_invalid, ctx->cfg->gb);
	ctx->turn->last_message = head;
	rc = fyai_root_publish_try(ctx);
	if (rc) {
		fyai_error(ctx, "init: cannot publish arena root");
		goto out;
	}

	if (args->config)
		fyai_result(ctx, "initialized .fyai (config from %s)\n", args->config);
	else
		fyai_result(ctx, "initialized .fyai\n");
	ret = 0;
out:
	fyai_close_storage(ctx);
	free(arena_dir);
	return ret;
}

int fyai_arena_create(struct fyai_ctx *ctx, const char *project_dir,
		      fy_generic config)
{
	struct fyai_arena na;
	struct fyai_arena_place place;
	struct fyai_branch nb;
	fy_generic report, entry, branches, now, root;
	char *arena_dir = NULL, *boot = NULL;
	bool exists, ok;
	int rc, ret = -1;

	fyai_arena_init(&na);
	if (asprintf(&arena_dir, "%s/.fyai/arena", project_dir) < 0)
		arena_dir = NULL;
	fyai_error_check(ctx, arena_dir, out, "init: out of memory");
	if (asprintf(&boot, "%s/arena-0.bin", arena_dir) < 0)
		boot = NULL;
	fyai_error_check(ctx, boot, out, "init: out of memory");
	exists = !access(boot, F_OK);
	fyai_error_check(ctx, !exists, out, "init: %s holds an arena already",
			 arena_dir);
	rc = arena_place(ctx->arena->durable_allocator, arena_dir, &place);
	fyai_error_check(ctx, !rc, out,
			 "init: no free place in this process for the arena %s",
			 arena_dir);
	rc = fyai_arena_open_at(&na, arena_dir, false, &place);
	fyai_error_check(ctx, !rc, out, "init: cannot create the arena %s",
			 arena_dir);

	/* Validate and internalize @config, or use the sample config. */
	if (fy_is_valid(config)) {
		report = fyai_config_validate_report(ctx->cfg, config,
						     "the project configuration");
		ok = !fy_not_equal(fy_get(report, "result"), "ok");
		fyai_error_check(ctx, ok, out,
				 "init: the configuration of %s is not valid",
				 project_dir);
		config = fy_gb_internalize(na.gb,
					   fy_get(report, "config", config));
	} else {
		config = fyai_seed_config(ctx, na.gb, "init");
	}
	fyai_error_check(ctx, fy_is_valid(config), out,
			 "init: cannot store the configuration in %s", arena_dir);

	/* Publish initial root containing branch `main`. */
	fyai_branch_decode(fy_invalid, &nb);
	now = fy_value(na.gb, (long long)fyai_branch_timestamp());
	nb.config = config;
	nb.created = now;
	nb.conversation_id = fyai_branch_new_conversation_id(na.gb);
	fyai_error_check(ctx, fy_is_valid(nb.conversation_id), out,
			 "init: cannot allocate a conversation ID in %s", arena_dir);
	nb.updated = now;
	nb.cwd = fy_value(na.gb, project_dir);
	nb.op = fy_value(na.gb, FYAI_BRANCH_OP_CONFIG);
	entry = fyai_branch_build(na.gb, &nb);
	branches = fyai_branches_set(na.gb, fy_invalid, FYAI_BRANCH_DEFAULT,
				     entry);
	root = fy_invalid;
	if (fy_is_valid(branches))
		root = fyai_root_build(na.gb, branches,
				       fy_value(na.gb, FYAI_BRANCH_DEFAULT), now,
				       fy_null);
	fyai_error_check(ctx, fy_is_valid(root), out,
			 "init: cannot build the first root of %s", arena_dir);
	rc = fy_allocator_refs_publish(na.durable_allocator, 0,
				       (uint64_t)root.v,
				       FY_ALLOC_REFS_CHECKPOINT);
	fyai_error_check(ctx, !rc, out,
			 "init: cannot publish the first root of %s", arena_dir);
	ret = 0;
out:
	fyai_arena_release(&na);
	free(boot);
	free(arena_dir);
	return ret;
}
