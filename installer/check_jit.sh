#!/bin/bash
# check_jit.sh <build folder>: runs a WebCLAP in a process signed like our apps (hardened runtime, installer/app.entitlements,
# ad-hoc) and once more without the entitlements. Only a Mac with System Integrity Protection enforces them: without it
# both work and this proves nothing about the entitlements.
set -euo pipefail
repo="$(cd "$(dirname "$0")/.." && pwd)" build="$1"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
export PLUGINCIRCUIT_HOME="$work/home"
csrutil status
run() { # name, codesign's options
	local name="$1"; shift
	cp "$build/plugincircuit-smoke" "$work/$name"
	codesign --force --sign - --options runtime "$@" "$work/$name"
	"$work/$name" "$build/test-wclaps/dist/test-gain.wclap.tar.gz" --json
}
run with --entitlements "$repo/installer/app.entitlements"
echo "with the entitlements: works"
if run without; then echo "without them: works, too"; else echo "without them: fails"; fi
