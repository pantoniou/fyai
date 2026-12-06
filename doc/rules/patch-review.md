# Patch review workflow

Review `master..devel` as a numbered patch series. Before starting the first
pass, tag the branch tip `start-of-review` and export patches with
`git format-patch -o x master..devel`.

- **Preserving annotations:** Review comments begin with `panto>>`. Before
  rewriting history or regenerating patches, locate annotated files with
  `rg -l '^panto>>' x/[0-9][0-9][0-9][0-9]-*.patch` and rename each one to
  `_ANNOTATED-NNNN-...patch`. Never edit, overwrite, or delete `_ANNOTATED`
  or `_REVIEWED` files.
- **Applying fixes:** Fold each requested change into the introducing commit
  and carry it cleanly through subsequent commits. Keep every commit in the
  series buildable, and re-resolve commit hashes after each rewrite.
- **Tracking accepted patches:** Rename an accepted patch's preserved file to
  `_REVIEWED-NNNN-...patch`. Delete only numbered `NNNN-*.patch` files before
  regenerating, then verify that new patch files contain no `panto>>` markers
  and preserved files retain theirs.
- **Maintaining `reviewed`:** Keep the `reviewed` branch anchored on `master`
  with accepted commits applied in order so its tree matches `devel` at the
  last accepted patch. Never apply annotated mail files. Always switch back to
  `devel` afterward.
- **Pre-regeneration checks:** Before regenerating patches, run
  `git diff --check master..devel`, build, and run relevant tests (plus the
  full ASAN suite after semantic or structural changes). Remove temporary
  checkpoint commits and safety tags when finished, leave `devel` checked out,
  and do not touch untracked review data outside the requested files under
  `x/`.
