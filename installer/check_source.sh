#!/bin/bash
# check_source.sh <repository>: whether the commit it has checked out, which a package names as its source, is on a branch
# of its remote that everybody can read. Asks the remote without any account of this machine; changes nothing.
set -euo pipefail
repo="$1"
fail() { echo "error: $*" >&2; exit 1; }
commit="$(git -C "$repo" rev-parse HEAD)"
[ -z "$(git -C "$repo" status --porcelain)" ] || fail "uncommitted changes: the package names $commit as its source"
url="$(git -C "$repo" remote get-url origin)" || fail "no remote"
case "$url" in git@*:*) url="${url#git@}"; url="https://${url/://}" ;; esac
branches="$(GIT_TERMINAL_PROMPT=0 GIT_ASKPASS=/usr/bin/false git -c credential.helper= -c http.extraHeader= ls-remote --heads "$url")" || fail "$url can't be read without an account"
unknown=
while read -r tip branch; do
	[ -n "$tip" ] || continue
	if ! git -C "$repo" cat-file -e "$tip^{commit}" 2>/dev/null; then
		unknown="$unknown ${branch#refs/heads/}"
	elif git -C "$repo" merge-base --is-ancestor "$commit" "$tip"; then
		echo "source: $commit is on ${branch#refs/heads/} at $url"
		exit 0
	fi
done <<< "$branches"
fail "$commit is on no branch of $url${unknown:+ that is known here; git fetch, then try again for:$unknown}"
