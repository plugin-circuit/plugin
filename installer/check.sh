#!/bin/bash
# check.sh <package> <folder>: unpacks the installer into the folder, laid out as on a Mac, and checks what is in it.
# Installs nothing.
set -euo pipefail
# grep without -q: it would stop reading, and with pipefail the writer's SIGPIPE would count as "not found"
package="$1" folder="$2"
fail() { echo "error: $*" >&2; exit 1; }
rm -rf "$folder"
pkgutil --expand-full "$package" "$folder.pkg"
mkdir -p "$folder"
for component in "$folder.pkg"/*.pkg; do
	ditto "$component/Payload" "$folder$(sed -n 's/.*install-location="\([^"]*\)".*/\1/p' "$component/PackageInfo")"
done
if grep -l '<relocate>' "$folder.pkg"/*.pkg/PackageInfo; then fail "a component may be installed elsewhere"; fi
rm -rf "$folder.pkg"

count=0
while IFS= read -r -d '' bundle; do
	count=$((count + 1))
	codesign --verify --deep --strict "$bundle" || fail "signature of $bundle"
	for file in "$bundle"/Contents/MacOS/*; do
		codesign -dv "$file" 2>&1 | grep 'flags=.*runtime' >/dev/null || fail "no hardened runtime: $file"
		[ "$(lipo -archs "$file")" = arm64 ] || fail "not arm64 only: $file"
		# only what every Mac has, nothing of the build machine
		if otool -L "$file" | tail -n +2 | grep -v '^[[:space:]]*\(/usr/lib/\|/System/Library/\)'; then fail "links to a library of the build machine: $file"; fi
		if otool -l "$file" | grep LC_RPATH >/dev/null; then fail "has an rpath: $file"; fi
		if strings - "$file" | grep -F -e "$HOME/" -e "$(cd "$(dirname "$0")/.." && pwd)/"; then fail "contains paths of the build machine: $file"; fi
	done
done < <(find "$folder" \( -name '*.clap' -o -name '*.vst3' -o -name '*.component' -o -name '*.app' \) -prune -print0)
[ "$count" = 5 ] || fail "5 bundles expected, not $count"
[ -x "$folder/Library/Application Support/Plugin Circuit/Uninstall Plugin Circuit.command" ] || fail "no uninstaller"
[ -s "$folder/Library/Application Support/Plugin Circuit/Licences/Read me.txt" ] || fail "no licences"
[ -z "$(find "$folder" -perm +022 ! -type l)" ] || fail "files others may write"
echo "checked: $count bundles"
