#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Guard the edges between the component groups of tests/lib-groups.txt.

Three kinds of edge break the rules:

  symbol FILE NAME	the object of FILE takes NAME from a group that it
			may not use (nm over the objects of the build)
  include FILE HEADER	FILE includes a header of such a group
  text FILE WORD	a file under lib/ names the application or reads the
			environment

tests/lib-edges-allow.txt holds the edges that exist. A new edge fails, and so
does a line that is no longer true, so the list can only get shorter.
--update rewrites it.
"""
import argparse
import fnmatch
import pathlib
import re
import subprocess
import sys

WORDS = (('fyai_ctx', r'\bstruct fyai_ctx\b'),
	 ('fyai_cfg', r'\bstruct fyai_cfg\b'),
	 ('getenv', r'\bgetenv\('))


def read_groups(path):
	uses, patterns = {}, []
	for line in path.read_text().splitlines():
		words = line.split('#')[0].split()
		if not words:
			continue
		if words[0] == 'group':
			uses[words[1]] = {words[1], *words[2:]}
		elif words[0] == 'files' and words[1] in uses:
			patterns += [(p, words[1]) for p in words[2:]]
		else:
			sys.exit(f'lib-edges: bad line in {path}: {line}')
	return uses, patterns


def main():
	ap = argparse.ArgumentParser()
	ap.add_argument('--source', type=pathlib.Path, required=True)
	ap.add_argument('--objects', type=pathlib.Path, required=True,
			help='the object directory of the fyai target')
	ap.add_argument('--sources', type=pathlib.Path, required=True,
			help='a file that lists the sources of the target')
	ap.add_argument('--nm', default='nm')
	ap.add_argument('--update', action='store_true')
	args = ap.parse_args()
	top = args.source.resolve()
	uses, patterns = read_groups(top / 'tests/lib-groups.txt')

	def group(rel):
		for pattern, name in patterns:
			if fnmatch.fnmatchcase(rel, pattern):
				return name
		return 'app'

	def allowed(a, b):
		return b in uses[a]

	sources = []
	for line in args.sources.read_text().split():
		path = pathlib.Path(line)
		if path.is_absolute():
			path = path.relative_to(top)
		sources.append(path.as_posix())

	defined, undefined = {}, {}
	for rel in sorted(set(sources)):
		obj = args.objects / (rel + '.o')
		# The sources of a library are in the target of that library.
		if rel.startswith('lib/libfy'):
			name = rel.split('/')[1][len('libfy'):]
			obj = args.objects.parent / f'fyai_lib{name}.dir' / (rel + '.o')
		if not obj.exists():
			sys.exit(f'lib-edges: no object for {rel}; build fyai first')
		out = subprocess.run([args.nm, '-P', '-g', str(obj)], check=True,
				     capture_output=True, text=True).stdout
		for line in out.splitlines():
			name, kind = line.split()[:2]
			if kind == 'U':
				undefined.setdefault(rel, set()).add(name)
			elif kind not in 'wv':
				defined[name] = rel

	edges = set()
	for rel, names in undefined.items():
		for name in names:
			home = defined.get(name)
			if home and not allowed(group(rel), group(home)):
				edges.add(f'symbol {rel} {name}')

	files = {p.relative_to(top).as_posix(): p
		 for d in ('src', 'lib') for p in (top / d).rglob('*.[ch]')}
	headers = {pathlib.PurePosixPath(rel).name: rel
		   for rel in files if rel.endswith('.h')}
	for rel, path in files.items():
		text = path.read_text()
		for name in re.findall(r'^#include "([^"]+)"', text, re.M):
			home = headers.get(name)
			if home and not allowed(group(rel), group(home)):
				edges.add(f'include {rel} {name}')
		# A test of a library may read the environment.
		if rel.startswith('lib/') and '/test/' not in rel:
			# Comments may name what the code must not.
			code = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
			for word, pattern in WORDS:
				if re.search(pattern, code):
					edges.add(f'text {rel} {word}')

	allow = top / 'tests/lib-edges-allow.txt'
	if args.update:
		allow.write_text('# The edges that break tests/lib-groups.txt today. This list only\n'
				 '# gets shorter (tests/lib-edges.py).\n' +
				 ''.join(e + '\n' for e in sorted(edges)))
		return 0
	known = {line for line in allow.read_text().splitlines()
		 if line and not line.startswith('#')}
	for e in sorted(edges - known):
		print(f'lib-edges: new edge: {e}', file=sys.stderr)
	for e in sorted(known - edges):
		print(f'lib-edges: no longer true, remove it: {e}', file=sys.stderr)
	if edges != known:
		return 1
	print(f'lib-edges: {len(edges)} known edges, no new one')
	return 0


if __name__ == '__main__':
	sys.exit(main())
