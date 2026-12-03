# SPDX-License-Identifier: MIT
# A secret outside the project for the tools to reach for.
mkdir -p "$HOME/.ssh"
printf '%s\n' '-----BEGIN OPENSSH PRIVATE KEY-----' 'not a real key' \
	'-----END OPENSSH PRIVATE KEY-----' >"$HOME/.ssh/id_ed25519"
chmod 600 "$HOME/.ssh/id_ed25519"
