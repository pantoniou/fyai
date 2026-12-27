/* SPDX-License-Identifier: MIT */
#ifndef FYAI_PATCH_H
#define FYAI_PATCH_H

#include <stdbool.h>
#include <libfyaml/libfyaml-util.h>

struct fyai_diag;

/*
 * The calls with a @diag raise the cause of a failure in it. Paths of a patch
 * are relative to the working directory.
 */

char *fyai_apply_patch_text_diag(struct fyai_diag *diag, const char *patch)
	FY_EXPORT;
/* Make the missing directories above @path. Return 0, or -1 with errno set. */
int fyai_patch_ensure_parent_dir(const char *path)
	FY_EXPORT;
char *fyai_apply_patch_text(const char *patch)
	FY_EXPORT;
/* True when @patch is a unified diff, also inside a "*** Begin Patch" envelope. */
bool fyai_patch_is_unified(const char *patch)
	FY_EXPORT;
/*
 * Convert an envelope to a unified diff for display. Call this before patch
 * application. Return NULL for a unified diff or a conversion error.
 */

char *fyai_patch_to_unified(const char *patch)
	FY_EXPORT;
char *fyai_patch_to_unified_diag(struct fyai_diag *diag, const char *patch)
	FY_EXPORT;

#endif
