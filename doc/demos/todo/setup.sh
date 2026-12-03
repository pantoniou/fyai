# SPDX-License-Identifier: MIT
# A small C file with a function that the model documents and tests.
mkdir -p src tests
cat >src/hexdump.c <<'C'
#include <stdio.h>

void hexdump(const unsigned char *p, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++)
		printf("%02x%c", p[i], (i % 16) == 15 ? '\n' : ' ');
	putchar('\n');
}
C
printf 'hexdump_test\n' >.gitignore
