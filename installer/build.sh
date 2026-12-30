#!/bin/bash
# Builds the Mac installer: release, Apple Silicon, the CLAP, VST3, Audio Unit and the two apps.
#
#   installer/build.sh --store https://store.example [options]
#     --build <folder>            build folder (build-release)
#     --out <folder>              where the .pkg and the debug symbols go (<build>/installer)
#     --jobs <n>                  compile jobs (all cores)
#     --identity <name>           "Developer ID Application: ..." for the code; default "-": ad-hoc, for tests only
#     --installer-identity <name> "Developer ID Installer: ..." for the .pkg; default: not signed
#     --notary-profile <name>     notarytool's keychain profile: notarizes and staples the .pkg (needs both identities)
#     --own-tests-with-unlicensed-webview-gui  package a build that contains webview-gui; nobody else may get it
#     --own-tests-with-unpublished-source      package a commit that isn't public, or changes on top; nobody else may get it
#     -D...                       passed on to CMake
#
# Nothing here looks for certificates by itself: without the options no identity of this Mac is used.
set -euo pipefail

repo="$(cd "$(dirname "$0")/.." && pwd)"
store= identity=- installer_identity= notary= build="$repo/build-release" out= jobs="$(sysctl -n hw.ncpu)" cmake_args=() own_tests=()
unpublished=
while [ $# -gt 0 ]; do
	case "$1" in
	--store) store="$2"; shift ;;
	--build) build="$2"; shift ;;
	--out) out="$2"; shift ;;
	--jobs) jobs="$2"; shift ;;
	--identity) identity="$2"; shift ;;
	--installer-identity) installer_identity="$2"; shift ;;
	--notary-profile) notary="$2"; shift ;;
	--own-tests-with-unlicensed-webview-gui) own_tests=("$1") ;;
	--own-tests-with-unpublished-source) unpublished="$1" ;;
	-D*) cmake_args+=("$1") ;;
	*) echo "unknown option $1" >&2; exit 2 ;;
	esac
	shift
done
fail() { echo "error: $*" >&2; exit 1; }
if [ -n "$notary" ] && { [ "$identity" = - ] || [ -z "$installer_identity" ]; }; then fail "Apple only notarizes with --identity and --installer-identity"; fi
if [ "$identity" != - ] && [ -n "$(git -C "$repo" status --porcelain)" ]; then
	fail "uncommitted changes: the package names its commit as the source code"
fi
if [ ${#own_tests[@]} -gt 0 ] && [ "$identity$installer_identity" != - ]; then fail "${own_tests[0]} is for unsigned packages"; fi
if [ -z "$unpublished" ]; then
	"$repo/installer/check_source.sh" "$repo" || fail "whoever gets the package must be able to get its source: push the commit, or give --own-tests-with-unpublished-source for a package that stays on this Mac"
elif [ "$identity$installer_identity" != - ]; then
	fail "$unpublished is for unsigned packages"
fi
out="${out:-$build/installer}"

# --- build ---
# line tables for crash reports: taken out into a .dSYM below
cmake -S "$repo" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=arm64 -DPLUGINCIRCUIT_STORE_URL="$store" \
	-DCMAKE_CXX_FLAGS_RELEASE="-O3 -DNDEBUG -gline-tables-only" -DCMAKE_OBJCXX_FLAGS_RELEASE="-O3 -DNDEBUG -gline-tables-only" \
	${cmake_args[@]+"${cmake_args[@]}"}
cmake --build "$build" --parallel "$jobs" --target sign-PluginCircuit_clap sign-PluginCircuit_vst3 sign-PluginCircuit_auv2 \
	sign-PluginCircuit_standalone sign-PluginCircuit_standalone_fx
version="$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$build/CMakeCache.txt")"
minimum="$(sed -n 's/^CMAKE_OSX_DEPLOYMENT_TARGET:[A-Z]*=//p' "$build/CMakeCache.txt")"
[ -n "$version" ] && [ -n "$minimum" ] || fail "no version in $build/CMakeCache.txt"

# --- stage: one folder per component, with what goes into its folder on the user's Mac ---
stage="$build/stage"
rm -rf "$stage"
mkdir -p "$stage" "$out"
destination() { # not in the package's file list: it would set the owner and mode of folders that aren't ours
	case "$1" in
	clap) echo /Library/Audio/Plug-Ins/CLAP ;;
	vst3) echo /Library/Audio/Plug-Ins/VST3 ;;
	au) echo /Library/Audio/Plug-Ins/Components ;;
	apps) echo /Applications ;;
	support) echo "/Library/Application Support/Plugin Circuit" ;;
	esac
}
ditto "$build/plugins/PluginCircuit.clap" "$stage/clap/PluginCircuit.clap"
ditto "$build/plugins/PluginCircuit.vst3" "$stage/vst3/PluginCircuit.vst3"
ditto "$build/plugins/PluginCircuit.component" "$stage/au/PluginCircuit.component"
ditto "$build/plugins/PluginCircuit.app" "$stage/apps/Plugin Circuit.app"
ditto "$build/plugins/PluginCircuit FX.app" "$stage/apps/Plugin Circuit FX.app"
support="$stage/support"
mkdir -p "$support"
python3 "$repo/installer/licences.py" "$build" "$support/Licences" ${own_tests[@]+"${own_tests[@]}"}
cp "$repo/installer/uninstall.sh" "$support/Uninstall Plugin Circuit.command"
chmod -R u=rwX,go=rX "$stage"
chmod 755 "$support/Uninstall Plugin Circuit.command"

bundles=()
while IFS= read -r -d '' bundle; do bundles+=("$bundle"); done < <(find "$stage" \( -name '*.clap' -o -name '*.vst3' -o -name '*.component' -o -name '*.app' \) -prune -print0)
[ ${#bundles[@]} = 5 ] || fail "5 bundles expected, not ${#bundles[@]}"

# --- symbols out, then sign from the inside out ---
rm -rf "$build/symbols"
mkdir -p "$build/symbols"
sign() { # file or bundle, more options
	local target="$1"; shift
	local time=(--timestamp)
	[ "$identity" != - ] || time=(--timestamp=none)
	codesign --force --sign "$identity" --options runtime "${time[@]}" "$@" "$target"
}
for bundle in "${bundles[@]}"; do
	name="$(basename "$bundle")"
	main="$bundle/Contents/MacOS/$(plutil -extract CFBundleExecutable raw "$bundle/Contents/Info.plist")"
	dsymutil "$main" -o "$build/symbols/$name.dSYM" 2>/dev/null
	strip -S -x "$main" "$bundle/Contents/MacOS/breadboard-mcp" 2>/dev/null
	sign "$bundle/Contents/MacOS/breadboard-mcp" --identifier studio.plugincircuit.breadboard-mcp
	case "$name" in
	*.app) sign "$bundle" --entitlements "$repo/installer/app.entitlements" ;;
	*) sign "$bundle" ;;
	esac
done

# --- packages ---
packages="$build/packages"
rm -rf "$packages"
mkdir -p "$packages" "$build/scripts-au"
# macOS keeps a list of the Audio Units: its keeper starts again by itself and finds the new one
printf '#!/bin/sh\nkillall -9 AudioComponentRegistrar 2>/dev/null\nexit 0\n' > "$build/scripts-au/postinstall"
chmod 755 "$build/scripts-au/postinstall"
for component in clap vst3 au apps support; do
	options=()
	if [ "$component" != support ]; then
		# where it is chosen here, not where the user has moved an older copy; and any version over any other
		plist="$build/$component.plist"
		pkgbuild --analyze --root "$stage/$component" "$plist" >/dev/null
		count="$(grep -c RootRelativeBundlePath "$plist")"
		for ((i = 0; i < count; i++)); do
			for key in BundleIsRelocatable BundleIsVersionChecked; do # a .clap comes without them
				/usr/libexec/PlistBuddy -c "Delete :$i:$key" "$plist" 2>/dev/null || true
				/usr/libexec/PlistBuddy -c "Add :$i:$key bool false" "$plist"
			done
		done
		options=(--component-plist "$plist")
	fi
	[ "$component" != au ] || options+=(--scripts "$build/scripts-au")
	pkgbuild --quiet --root "$stage/$component" --identifier "studio.plugincircuit.pkg.$component" --version "$version" \
		--install-location "$(destination "$component")" --ownership recommended ${options[@]+"${options[@]}"} "$packages/$component.pkg"
done
pages="$build/pages"
rm -rf "$pages"
mkdir -p "$pages"
for page in welcome conclusion; do sed "s/@VERSION@/$version/g" "$repo/installer/pages/$page.html" > "$pages/$page.html"; done
sed -e "s/@VERSION@/$version/g" -e "s/@MINIMUM@/$minimum/g" "$repo/installer/distribution.xml" > "$build/distribution.xml"
package="$out/PluginCircuit-$version-mac-arm64.pkg"
rm -f "$package"
signing=()
[ -z "$installer_identity" ] || signing=(--sign "$installer_identity" --timestamp)
productbuild --quiet --distribution "$build/distribution.xml" --package-path "$packages" --resources "$pages" ${signing[@]+"${signing[@]}"} "$package"
if [ -n "$notary" ]; then
	xcrun notarytool submit "$package" --keychain-profile "$notary" --wait
	xcrun stapler staple "$package"
fi
(cd "$build/symbols" && zip -qry "$out/PluginCircuit-$version-mac-arm64-symbols.zip" .)
"$repo/installer/check.sh" "$package" "$build/expanded"
echo "$package"
