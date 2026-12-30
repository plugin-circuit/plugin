#!/bin/bash
# Removes Plugin Circuit. Your downloaded plugins, settings and invite stay unless you say otherwise.
#   uninstall.sh [--yes] [--data] [--root <folder>]   (--yes: don't ask; --data: the data, too; --root: for tests)
set -euo pipefail
root= yes= data=
while [ $# -gt 0 ]; do
	case "$1" in
	--yes) yes=1 ;;
	--data) data=1 ;;
	--root) root="${2:?--root needs a folder}"; shift ;;
	*) echo "unknown option $1" >&2; exit 2 ;;
	esac
	shift
done
support="$root/Library/Application Support/Plugin Circuit"
installed=(
	"$root/Library/Audio/Plug-Ins/CLAP/PluginCircuit.clap"
	"$root/Library/Audio/Plug-Ins/VST3/PluginCircuit.vst3"
	"$root/Library/Audio/Plug-Ins/Components/PluginCircuit.component"
	"$root/Applications/Plugin Circuit.app"
	"$root/Applications/Plugin Circuit FX.app"
	"$support"
)
yours=(
	"$HOME/Library/Application Support/Plugin Circuit"
)
for app in studio.plugincircuit.host.standalone studio.plugincircuit.host.standalone-fx; do
	yours+=("$HOME/Library/WebKit/$app" "$HOME/Library/Caches/$app" "$HOME/Library/HTTPStorages/$app"
		"$HOME/Library/Preferences/$app.plist" "$HOME/Library/Saved Application State/$app.savedState")
done

ask() { # question: yes or no
	local answer
	read -r -p "$1 [y/N] " answer
	[[ "$answer" == [yY]* ]]
}
if [ -z "$yes" ]; then
	echo "This removes Plugin Circuit from this Mac. Quit your DAW first."
	ask "Go on?" || exit 0
	if [ -z "$data" ] && ask "Delete your downloaded plugins, their data, your settings and your invite, too?"; then data=1; fi
fi
sudo=()
if [ -z "$root" ] && [ "$(id -u)" != 0 ]; then
	echo "macOS asks for your password to remove the installed files."
	sudo=(sudo)
fi
for path in "${installed[@]}"; do
	if [ -e "$path" ]; then ${sudo[@]+"${sudo[@]}"} rm -rf "$path"; echo "removed $path"; fi
done
if [ -z "$root" ]; then
	for id in $(pkgutil --pkgs | grep '^studio\.plugincircuit\.pkg\.' || true); do
		${sudo[@]+"${sudo[@]}"} pkgutil --forget "$id" >/dev/null
	done
fi
if [ -n "$data" ]; then
	for path in "${yours[@]}"; do
		if [ -e "$path" ]; then rm -rf "$path"; echo "removed $path"; fi
	done
fi
echo "Plugin Circuit is removed."
# what the installer didn't put there: a DAW would go on using it
others=()
for path in "$HOME/Library/Audio/Plug-Ins/CLAP/PluginCircuit.clap" "$HOME/Library/Audio/Plug-Ins/VST3/PluginCircuit.vst3" \
	"$HOME/Library/Audio/Plug-Ins/Components/PluginCircuit.component" \
	"$root/Applications/PluginCircuit.app" "$root/Applications/PluginCircuit FX.app" \
	"$HOME/Applications/PluginCircuit.app" "$HOME/Applications/PluginCircuit FX.app"; do
	if [ -e "$path" ]; then others+=("$path"); fi
done
if [ ${#others[@]} -gt 0 ]; then
	echo "Other copies are still there. This doesn't delete them: move them to the Trash if you don't need them."
	printf '  %s\n' "${others[@]}"
fi
