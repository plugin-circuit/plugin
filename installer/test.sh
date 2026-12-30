#!/bin/bash
# test.sh <build folder>: check_source.sh, uninstall.sh and licences.py in temporary folders. Removes and installs nothing.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)" build="$1"
work="$(mktemp -d)"
trap 'rm -rf "${work:?}"' EXIT
fail() { echo "FAIL: $*" >&2; exit 1; }

# --- a package only from public source ---
export GIT_CONFIG_GLOBAL=/dev/null GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t
git init -q --bare "$work/public"
git init -q -b main "$work/repo"
commit() { git -C "$work/repo" commit -q --allow-empty -m "$1"; }
public() { "$here/check_source.sh" "$work/repo" > "$work/log" 2>&1; }
git -C "$work/repo" remote add origin "$work/public"
commit one
if public; then fail "nothing is pushed"; fi
git -C "$work/repo" push -q origin main
public || fail "pushed: $(cat "$work/log")"
commit two
if public; then fail "one commit more than public"; fi
git -C "$work/repo" push -q origin HEAD:refs/heads/other
git -C "$work/repo" reset -q --hard HEAD~
public || fail "an older public commit"
touch "$work/repo/new"
if public; then fail "uncommitted changes"; fi
if "$here/build.sh" --store https://store.example --own-tests-with-unpublished-source --identity somebody >"$work/log" 2>&1; then fail "signed for others from unpublished source"; fi
grep "is for unsigned packages\|uncommitted changes" "$work/log" >/dev/null || fail "$(cat "$work/log")"

# --- the uninstaller names what it leaves ---
export HOME="$work/home"
mine="$HOME/Library/Audio/Plug-Ins/VST3/PluginCircuit.vst3" old="$work/root/Applications/PluginCircuit.app" ours="$work/root/Library/Audio/Plug-Ins/VST3/PluginCircuit.vst3"
mkdir -p "$mine" "$old" "$ours"
"$here/uninstall.sh" --yes --root "$work/root" > "$work/log"
[ ! -e "$ours" ] || fail "still installed"
for path in "$mine" "$old"; do
	[ -e "$path" ] || fail "deleted $path"
	grep -F "  $path" "$work/log" >/dev/null || fail "$path isn't mentioned"
done

# --- the licences with a bridge that has no webview-gui ---
if [ -d "$build/_deps/clap-wrapper-src" ] && [ -d "$build/builder-ui" ]; then
	mkdir -p "$work/build/_deps"
	ln -s "$build/cpm" "$build/builder-ui" "$work/build/"
	for dep in "$build"/_deps/*-src; do [ "$(basename "$dep")" = wclap-bridge-src ] || ln -s "$dep" "$work/build/_deps/"; done
	cp -Rc "$build/_deps/wclap-bridge-src" "$work/build/_deps/" 2>/dev/null || cp -R "$build/_deps/wclap-bridge-src" "$work/build/_deps/"
	rm -rf "${work:?}/build/_deps/wclap-bridge-src/modules/webview-gui"
	"$here/licences.py" "$work/build" "$work/licences" >/dev/null || fail "licences without webview-gui"
	[ ! -e "$work/licences/webview-gui.txt" ] && ! grep webview-gui "$work/licences/Read me.txt" >/dev/null || fail "webview-gui is still named"
fi
echo PASS
