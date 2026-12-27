#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""What the tests of the libraries run of the libraries.

Configure a tree of its own with -DENABLE_COVERAGE=ON, build it, and run

	python3 -I tests/coverage.py BUILD_DIR [--run] [--lib NAME] [--missing]

--run removes the old counts and runs the tests of the libraries (the CTest
names that start with "libfy"). Without it the script reports the counts that
are there. --missing lists the functions that no test called and the lines
that no test ran.
"""
import argparse
import collections
import json
import os
import pathlib
import subprocess


def main():
	ap = argparse.ArgumentParser()
	ap.add_argument('build', type=pathlib.Path)
	ap.add_argument('--run', action='store_true')
	ap.add_argument('--lib', action='append', help='libfyNAME; repeatable')
	ap.add_argument('--missing', action='store_true')
	ap.add_argument('--gcov', default='gcov')
	args = ap.parse_args()
	build = args.build.resolve()
	top = pathlib.Path(__file__).resolve().parent.parent

	if args.run:
		for gcda in build.rglob('*.gcda'):
			gcda.unlink()
		subprocess.run(['ctest', '--test-dir', str(build), '-R', '^libfy',
				'-j', str(os.cpu_count() or 2), '--output-on-failure',
				'-Q'], check=False)

	# A line or a function counts when any object of it ran it.
	lines = collections.defaultdict(dict)
	funcs = collections.defaultdict(dict)
	for notes in sorted(build.glob('CMakeFiles/fyai_lib*.dir/lib/*/*.gcno')):
		out = subprocess.run([args.gcov, '--json-format', '--stdout',
				      str(notes)], cwd=notes.parent, check=True,
				     capture_output=True, text=True).stdout
		for doc in filter(None, out.splitlines()):
			for f in json.loads(doc)['files']:
				path = pathlib.Path(f['file'])
				if not path.is_absolute():
					continue
				try:
					rel = path.resolve().relative_to(top)
				except ValueError:
					continue
				if rel.parts[0] != 'lib' or path.suffix != '.c':
					continue
				for ln in f['lines']:
					n = ln['line_number']
					lines[rel][n] = lines[rel].get(n, 0) + ln['count']
				for fn in f['functions']:
					n = fn['name']
					funcs[rel][n] = (funcs[rel].get(n, 0) +
							 fn['execution_count'])

	libs = sorted({rel.parts[1] for rel in lines})
	if args.lib:
		libs = [name for name in libs if name in args.lib]
	print(f"{'library':14} {'lines':>13} {'':>5} {'functions':>11}")
	for name in libs:
		files = sorted(r for r in lines if r.parts[1] == name)
		lt = sum(len(lines[r]) for r in files)
		lr = sum(1 for r in files for c in lines[r].values() if c)
		ft = sum(len(funcs[r]) for r in files)
		fr = sum(1 for r in files for c in funcs[r].values() if c)
		print(f'{name:14} {lr:6}/{lt:<6} {100 * lr / max(lt, 1):4.0f}% '
		      f'{fr:5}/{ft:<5}')
		if not args.missing:
			continue
		for r in files:
			cold = sorted(f for f, c in funcs[r].items() if not c)
			miss = sorted(n for n, c in lines[r].items() if not c)
			if not miss:
				continue
			spans = []
			for n in miss:
				if spans and not any(spans[-1][1] < k < n and lines[r][k]
						     for k in lines[r]):
					spans[-1][1] = n
				else:
					spans.append([n, n])
			print(f'  {r.name}: {len(miss)}/{len(lines[r])} lines not run')
			if cold:
				print('    not called:', ' '.join(cold))
			print('    lines:', ' '.join(str(a) if a == b else f'{a}-{b}'
						    for a, b in spans))


if __name__ == '__main__':
	main()
