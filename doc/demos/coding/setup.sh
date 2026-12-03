# SPDX-License-Identifier: MIT
# A small project for the model to change.
cat >primes.py <<'PY'
def primes(n):
    out = []
    for i in range(2, n):
        if all(i % p for p in out):
            out.append(i)
    return out

print(primes(30))
PY
printf '__pycache__/\n' >.gitignore
