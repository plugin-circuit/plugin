# The Mac installer

`installer/build.sh --store https://store.example` builds the release for Apple Silicon and makes
`build-release/installer/PluginCircuit-<version>-mac-arm64.pkg` (CLAP, VST3, Audio Unit and the two apps, each to choose;
an uninstaller and the licences always) and a zip with the debug symbols: keep it, crash reports can't be read without.
The version is `project(... VERSION)` in `CMakeLists.txt`. `installer/check.sh` unpacks the package and checks it, without
installing it. The workflow `installer` does the same on GitHub, started by hand, ad-hoc signed.

## Signing

Without options everything is ad-hoc signed: macOS refuses such a package after a download. For testers:

```
xcrun notarytool store-credentials <profile>        # once
installer/build.sh --store https://... --identity "Developer ID Application: ..." \
  --installer-identity "Developer ID Installer: ..." --notary-profile <profile>
```

Entitlements (`installer/app.entitlements`) count for the apps only. A plugin runs with the DAW's: Wasmtime needs
`allow-unsigned-executable-memory` there (it uses `mprotect`, not `MAP_JIT`), which Ableton Live 12, Bitwig Studio, REAPER
and macOS's own host for Audio Units have. The web view needs none: its code runs in WebKit's processes. The apps load no
foreign library, so library validation stays on. `installer/check_jit.sh` tests them on a Mac with System Integrity
Protection.

## Only from public source

`installer/check_source.sh` stops a build whose commit isn't on a branch of the public repository, as the package names it
as its source. For a package that stays on this Mac: `--own-tests-with-unpublished-source`.

## Licences

`installer/licences.py` collects the texts, and the build stops if one is missing. `installer/wasmtime_licences.py` lists
Wasmtime's Rust crates; run it again for another version.

- **webview-gui states no licence.** No package goes to others while it is in there: `licences.py` stops if the build's bridge
  still has it, unless `build.sh` got `--own-tests-with-unlicensed-webview-gui`, which only makes unsigned packages. It goes when `WCLAP_BRIDGE_TAG` moves to the bridge's own web view:
- The window for hosted pages is then the bridge's own code (`source/webview`, BSL-1.0). On Windows it contains Microsoft's WebView2
  loader (BSD-3-Clause), on Linux it uses the system's WebKitGTK (LGPL, linked dynamically).
- The plugin is under AGPL-3.0, and so are Breadboard and tanh-net. Whoever gets the package has to be able to get the
  source of exactly this version, and may pass both on. `Licences/Read me.txt` names the commits.
- The VST 3 SDK (3.7.6, from clap-wrapper) is used under GPL-3.0, which goes with the AGPL. A closed-source edition would
  need Steinberg's agreement.
- The Faust compiler is LGPL-2.1: its files are apart, unchanged and replaceable, with the text and the address of the source.
- Everything else is permissive (MIT, ISC, BSL-1.0, BSD, Apache-2.0, Zlib, Unicode). No fonts are included.

## The source offer

What somebody needs to build the same package, all at the commits `Licences/Read me.txt` names:

- this repository at the package's commit, pushed: `CMakeLists.txt`, `cmake/` with its patches, `src/`, `host-ui/`,
  `resources/`, `third_party/tanh-net/`, `installer/`, `LICENSE`
- [breadboard](https://github.com/plugin-circuit/breadboard) with `ui/bun.lock` and `ui/vendor/`
- [wclap-bridge](https://github.com/plugin-circuit/wclap-bridge) (our fork) with its submodules: webview-gui (our fork),
  wclap-cpp, clap, choc
- clap-wrapper and what it downloads: the VST 3 SDK, AudioUnitSDK, RtAudio, RtMidi
- the Faust compiler: the npm package `@grame/faustwasm` and the sources of that version
- Wasmtime comes as its project's release build; its licence asks for no source

CMake fetches all of it. `installer/build.sh` is the build instruction.
