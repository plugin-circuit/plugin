# Windows: the plugin, the SDK and the WCLAP features we don't support yet

Status: W1 and W2 done, W3 mostly done: the plugin (CLAP, VST3, standalone apps) builds on Windows, and CI runs all tests there, the window with a hosted GUI included (`tests/editor_window_test.cpp`); untested on a real machine yet (2026-12-25). CI (`.github/workflows/build_test.yml`, with the shared actions in
[plugin-circuit/ci-actions](https://github.com/plugin-circuit/ci-actions)) builds the core with MSVC on
`windows-2022` and runs its 8 tests there (editor-layout, param-table, gestures, api, settings, package-cache,
catalog-health with WinHTTP, dropout-concealer): green.

Fixed for Windows so far: Objective-C enabled only on Apple; MSVC warning flags (`/W3 /utf-8`); sccache with
embedded debug info (`/Z7`, in ci-actions); `THL_PLATFORM_WINDOWS` for tanh-net's WinHTTP backend; per-platform data
folders (`%APPDATA%\Plugin Circuit`, `$XDG_DATA_HOME/plugin-circuit`); the package lock with `LockFileEx` (released
before the folder is moved on delete; the loader checks the file identity) with a `package-cache` test; portable
`setenv` in the SDK and tests; the catalog-health test's stand-in server on Winsock.

Done when: Plugin Circuit (CLAP, VST3 and both standalone apps) installs and runs on Windows 10/11 x64 in at least
three DAWs, with the same behaviour as on macOS (browse, load, GUI, macros, params, keyboard, settings), the C SDK
builds and passes its tests there, CI builds and tests every push on Windows, and the WCLAP features in W5 work on
both platforms.

## Where things are (read first)

Paths are relative to the workspace `~/Code/work/plugin-circuit/` (this file is `plugin/docs/WINDOWS.md`).

| Part | Path | Windows state |
| --- | --- | --- |
| Plugin core (catalog, cache, inner host) | `plugin/src/core/` | mostly portable; see W2 |
| Plugin glue (CLAP plugin, params, gestures, API) | `plugin/src/plugin/`, `plugin/src/api/` | portable C++; never compiled with MSVC |
| Editor | `plugin/src/gui/EditorCore.cpp`, with `Editor_win.cpp`, `Editor_mac.mm`, `Editor_linux.cpp` | works in CI |
| Host UI page | `plugin/host-ui/` (HTML/JS, CHOC webview) | portable; WebView2 differences untested |
| C SDK | `plugin/src/sdk/PluginCircuitC.cpp` (today's), `libplugincircuit/` (the planned standalone SDK; only ABI versioning so far, tanh conventions: branch on `TANH_OPERATING_SYSTEM`) | `PluginCircuitC.cpp` uses POSIX `setenv` |
| Bridge | `external/wclap-bridge` (our fork, branch `plugin-circuit`; pinned by `GIT_TAG` in `plugin/CMakeLists.txt`) | upstream builds on Windows; our additions (`realtime-lock.h`, `dropout-concealer.h`) are written portable but never compiled there |
| Webview GUI for WCLAPs | `external/webview-gui` (our fork) | our fixes are in the macOS backend (`apple-osx.h`) only; the CHOC backend (Windows, Linux) lacks them |
| Backlog notes | `plugin/docs/BACKLOG.md`, section "Platforms" | the list W1-W4 starts from |

## W1. CI on Windows first

Without a Windows machine in the loop, CI is how we find out what breaks.
- [x] GitHub Actions job (`windows-2022`, x64) for the plugin: configure, build core + tests, run the non-GUI
      tests (param-table, gestures, api, settings, dropout-concealer, catalog-health, plugin-errors,
      plugin-param-events, main-thread-block with the test WCLAPs).
- [x] Toolchain: MSVC (VS 2022, the default on the runner) first; clang-cl later if needed. C++20.
- [x] The test WCLAPs (`plugin/tests/wclaps`) need clang with the wasm32 target and `wasm-ld`: built by
      `tests/wclaps/build.cmake` with the runner's standalone LLVM (`C:\Program Files\LLVM`; Visual Studio's bundled
      clang, first on PATH in a VS shell, has no wasm32 target). CI runs smoke-test-gain/sine/lookahead and
      plugin-errors on them: 12 tests green on Windows (2026-11-19).
- [ ] Cost: Actions minutes on private repos count double on Windows (2,000 free minutes a month on the Free plan);
      public repos are free. The plugin repo is private today.
- [ ] Later: `windows-11-arm` (ARM64) runner, since Windows on Apple Silicon (Parallels) is ARM64.

## W2. The core compiles and runs on Windows

From the backlog and a grep (verify each; don't assume):
- [x] `Paths::root()` uses `$HOME/Library/Application Support/Plugin Circuit`: Windows `%APPDATA%\Plugin Circuit`
      (`SHGetKnownFolderPath(FOLDERID_RoamingAppData)`); Linux `$XDG_DATA_HOME/plugin-circuit`.
- [x] `PackageCache` in-use lock is a no-op on Windows (`#if !defined(_WIN32)` around `flock`): `LockFileEx` /
      `UnlockFileEx` on `<package>/.lock`, shared for "in use", exclusive for delete.
- [x] `PluginCircuitC.cpp`: `setenv` → `_putenv_s` (or pass the cache dir without the environment).
- [x] Every `std::filesystem::path` to string conversion: UTF-8 on Windows needs `u8string()` / `path(u8string)`
      (user names with non-ASCII characters break `.string()`).
- [x] tanh-net: the WinHTTP backend exists (`HttpClient_windows.cpp`); test HTTPS, redirects, proxies, progress.
- [x] Wasmtime C API for Windows x64: the bridge downloads v39.0.1's `x86_64-windows-c-api.zip`; WCLAPs load, run
      and trap correctly. ARM64: the bridge refuses non-AMD64 Windows (open).
- [x] wclap-cpp's `MemoryArenaPool::scoped()` crashed under MSVC (`return {*arena, std::move(arena)}`: MSVC built
      the by-value `unique_ptr` argument first, so the arena was null). Patched at configure time
      (`cmake/patches/wclap-cpp-msvc-scoped.patch`, see UPSTREAM.md).
- [ ] `realtime-lock.h` `cpuRelax` on MSVC (`_mm_pause` / `__yield`), `steady_clock` (QueryPerformanceCounter).
- [ ] Compile cache folder, `settings.json` atomic rename (`MoveFileEx` with `MOVEFILE_REPLACE_EXISTING`; is
      `std::filesystem::rename` enough over an existing file on Windows? verify), file locking during rename.
- [ ] `CatalogHealth` thread and its join at DLL unload (Windows: no joining threads in `DllMain`; we join in the
      entry's deinit and a static destructor: check the static destructor doesn't run under the loader lock).

## W3. The editor on Windows (`Editor_win.cpp`)

Done (2026-11-19): the editor is `EditorCore` (all logic: API, views, sizing, tick; `src/gui/EditorCore.*`) plus a
platform part, `Editor_mac.mm` (AppKit) and `Editor_win.cpp` (Win32: a child window, our CHOC WebView2 view, a holder
window above it for the inner GUI). macOS passes all GUI tests after the split. The Windows part compiles and links
(static MSVC runtime project-wide, as clap-wrapper uses; `runtimeobject` for clap-wrapper's standalone) and CI
uploads `build/plugins/` as an artifact; nobody has opened it on Windows yet. Inner WCLAP GUIs need the webview-gui
fork's Windows `attach`/`setSize` (commit `c968e26`, not pushed or pinned yet). Open below: note keys from the inner GUI, the background colour.
- [x] Parent: CLAP gives an `HWND`; create a child window, our CHOC WebView (WebView2) for the header and views, and
      a child host for the WCLAP's own GUI (webview-gui's Windows backend gives it its `HWND`).
- [ ] Layout and resize: `gui_set_size`, `adjust_size`, host-driven resizes, the keyboard strip growing the window
      (the macOS logic in `requestSize` / `layout`).
- [x] DPI: the editor counts in CSS pixels, the host in real ones (`EditorLayout.h`). Our window's DPI is the scale, as for
      WebView2; CLAP's `set_scale` counts only until there is a parent. Fixed-size GUIs are zoomed as on macOS.
      `editor-window-*` runs at 150 %, changed while open and from the start. Open: two real monitors.
- [ ] Message loop and timers: our 50 ms editor tick (`choc::messageloop::Timer`) on Windows; the plugin's
      housekeeping timer when the host has no timer support.
- [ ] Note keys typed into the hosted plugin's GUI reaching the on-screen keyboard (macOS: an `NSEvent` monitor;
      Windows: WebView2 `AcceleratorKeyPressed` or a thread keyboard hook; DAWs also steal keys: test).
- [ ] The hosted GUI's background colour sampling (no white flash on load).
- [ ] WebView2 runtime: present on Windows 11 and most Windows 10; detect and explain if missing. User data folder:
      per user under `%LOCALAPPDATA%`, not next to the DAW (WebView2 refuses folders it can't write).
- [ ] The editor resize GUI test (`tests/editor_resize_test.mm`) as a Windows test with a small Win32 host.

## W4. webview-gui's CHOC backend catches up with macOS

From `plugin/docs/BACKLOG.md`: messages to the page without `event.source` (Surge XT's presets would fail), the
base64 fallback's length bug, non-binary page messages forwarded, no context-menu or scroll-bar policy (WebView2
shows its browser menu). Fix with one shared init script for both backends, so they can't drift again.

## W5. WCLAP features we don't support (both platforms)

Scanned and planned in [WCLAP_FEATURES.md](WCLAP_FEATURES.md): export/download (Spiral303, Polarity), file inputs
(Spiral303, Xenon, Radar, Polarity), drag and drop (Radar, Xenon, OpenRB), clipboard (the 12 JUCE-kit ports), links,
`localStorage` (Spiral303), pointer lock, dialogs, and the CLAP extensions the bridge doesn't forward (preset
discovery, resource directory, undo, tuning). Several are missing on macOS too; the Windows column there is what to
verify in W3/W4.

## W6. Real-time and performance on Windows

- [ ] The non-blocking audio lock and dropout concealment under WASAPI and ASIO at 64 and 128 frames.
- [ ] Wasmtime compile times and the compile cache on Windows (antivirus scanning of the cache folder: measure).
- [ ] The Performance tab's numbers on Windows.

## W7. Testing on real Windows

- [ ] A machine: a Windows x64 PC is the reference; Parallels on Apple Silicon runs Windows on ARM64 (x64 plugins
      run emulated there, which hides or adds problems).
- [ ] DAWs: REAPER, Bitwig, Ableton Live, FL Studio, Cubase (VST3). Validators on Windows: clap-validator,
      pluginval, Steinberg's VST3 validator (in CI where they run headless).

## W8. Packaging

- [ ] Installer (Inno Setup or WiX) to `%COMMONPROGRAMFILES%\CLAP` and `%COMMONPROGRAMFILES%\VST3`, the standalone
      apps to `Program Files`.
- [ ] Code signing (Authenticode; e.g. Azure Trusted Signing) so SmartScreen doesn't block it.

## Order

W1 → W2 (CI green on core and tests) → W3 + W4 (the editor) → W7 (real machine, DAWs) → W5 (features, both
platforms) → W6 → W8. W5's audit can start any time on macOS.

## Open questions

1. A Windows machine for testing: x64 PC, or Parallels (ARM64) only?
2. CI on private repos costs double on Windows; or make the repos public (Actions free)?
3. MSVC only, or clang-cl too?
4. Which DAWs matter most on Windows?

## Notes and decisions (fill in while working)
