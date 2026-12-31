# Upstream dependencies and our fixes

The plugin fetches wclap-bridge from our fork's `own-webview` branch. It continues the fork's `plugin-circuit` branch:

- **On both:** the fixes in the table below (`34f15dd` to `458a3c6`), one commit each, on top of the upstream commit we
  started from.
- **Only on `own-webview`:** the bridge's own web view and all fixes to it (`831d8f4` and later).

Each fix in the table is general, not Plugin Circuit-specific, and meant to go upstream as its own pull request. None has
been sent yet. When upstream merges one, rebase the branches and the commit drops out.

| Fork | Upstream | Branch | Based on |
| --- | --- | --- | --- |
| [plugin-circuit/wclap-bridge](https://github.com/plugin-circuit/wclap-bridge) | [WebCLAP/wclap-bridge](https://github.com/WebCLAP/wclap-bridge) | `own-webview` | `cd11d22` |

The window for a WCLAP's web page is the bridge's own code on its branch `own-webview` (`source/webview`: WKWebView, WebView2,
WebKitGTK; tests in `tests/webview`). It replaces the webview-gui submodule, which states no licence. webview-gui's source
wasn't opened for it. A comparison by somebody else afterwards found nothing of webview-gui's author in it, but two places
in the Linux part close to our own commit `1366ebc` in the webview-gui fork; they were written again from the XEmbed
specification and Xlib's and GTK's documentation, without looking at the fork.
Its author (an AI agent) had read CHOC's `choc_WebView.h`, though, and our own `src/gui/Editor_linux.cpp` contains nearly the
same XEmbed block as the bridge's Linux part. The webview-gui commits below are history. Pages moved from `webview-gui://<id>/` to
`wclap://<id>/` (Windows: `https://<id>.localhost/`), so what they had stored in the browser is not found again.

## Patches without a fork

| Patch | Module | Fix |
| --- | --- | --- |
| `cmake/patches/wclap-cpp-msvc-scoped.patch` | `wclap-cpp` (bridge submodule, upstream [WebCLAP/wclap-cpp](https://github.com/WebCLAP/wclap-cpp) `4ad3003`) | `MemoryArenaPool::scoped()`: take the arena reference before moving the `unique_ptr`; MSVC evaluated the move first and every WCLAP crashed on load on Windows. Applied by `CMakeLists.txt` after fetching the bridge (skipped when already applied). Drop it once upstream has the fix. |
| `cmake/patches/clap-wrapper-no-component-handler.patch` | clap-wrapper v0.12.1 | `param_rescan()` and `tail_changed()` of the VST3 follow the component handler without checking it: a DAW that sets the state or the offline mode before a handler crashed once the plugin was loaded by then. Applied the same way. |
| `cmake/patches/tanh-net-bearer-post.patch` | tanh-net, vendored from tanh-lib (`third_party/tanh-net`) | `HttpClient`: a bearer token (`Options::m_bearer_token`) that goes to the URL's own origin only, also when a redirect leads elsewhere, and `post_to_string()`, for NSURLSession, WinHTTP and curl. `CMakeLists.txt` applies it to a copy in the build folder. Drop it once tanh-lib has both. |
| `cmake/patches/tanh-net-windows-cancel.patch` | the same, after it | WinHTTP in its asynchronous mode, so that `cancel()` works while a server is silent, as with NSURLSession and curl: removing a track waited for the store's answer, for up to 10 minutes. The first request pins our module: WinHTTP may call it after a host has unloaded the plugin. |

## Updating

Work in a checkout of the fork (e.g. `../external/wclap-bridge`), one commit per fix, push the `own-webview`
branch, then set `GIT_TAG` in `CMakeLists.txt` to the new commit.

## wclap-bridge commits

| Commit | Fix | Exposed by |
| --- | --- | --- |
| `34f15dd` | Enable Wasmtime's exceptions proposal (`wasmtime_config_wasm_exceptions_set`). Legacy EH (`try`/`catch`) is still unsupported by Wasmtime; the catalog translates it with Binaryen (`scripts/normalize-wclap.sh`). | every C++ WCLAP built with `-fwasm-exceptions` (JUCE ports) |
| `f565766` | Use a parent project's `wasmtime` target when it provides one. | the iOS build |
| `6bc26a2` | `WCLAP_WASMTIME_TARGET` CMake option for Wasmtime's compile target, e.g. `pulley64`: the portable interpreter, no executable memory (iOS). Review: replaces the iOS spike's runtime environment variables (a shipped plugin shouldn't change its engine from the user's environment); the `WCLAP_WASMTIME_OPT` knob was dropped (it didn't help: OB-Xf still needed 12 GB and crashed). | iOS |
| `1e8ee00` | Hand WCLAPs a host struct with a CLAP version, name, vendor, url and version. It was zeroed, so plugins checking `clap_version_is_compatible(host->clap_version)` refused to create an instance. | every JUCE-kit port in open-webclap (ZL, Surge XT, Six Sines, RipplerX, ...) |
| `1c5a46a` | Resolve the webview host extension before the plugin lookup: WCLAPs may query it inside `create()`, before the instance is registered. | WCLAPs that query extensions in `create()` |
| `76ade06` | Initialise the WCLAP before the webview helper queries its extensions. Known edge: a webview message the WCLAP sends during its own `init()` is dropped (the relay is set up right after). | clap-helpers-based plugins (Tapa) abort otherwise |
| `56ca86c` | Stream proxies transfer whole requests (looping in 1 kB chunks; short reads/writes and partial counts on error handled) instead of at most 1 kB per call. | Tapa's GUI was blank: `get_resource` returned 1 kB of HTML and `false` |
| `7143682` | Call the WCLAP's `clap.gui` methods only between a successful `create()` and `destroy()`. | clap-helpers aborts otherwise |
| `8bf7670` | Provide `clap.gui` for WCLAPs that implement only `clap.webview`, and only when the webview extension exists (the bridge can only draw a GUI through it). Also fixes the old line that cast the gui extension's pointer as the webview extension. | OpenRB 808 had no GUI (and 14 of the cached catalog packages are webview-only) |
| `b7dec90` | Serve relative webview resources the WCLAP doesn't provide from its bundle. Paths are percent-decoded (`%20`), the query and hash dropped (also for the MIME guess), and refused if they could leave the bundle: `..` components, backslashes, NUL bytes. | the JUCE-kit ports (`get_resource` returns false: "hosts serve the bundle"); files with spaces |
| `2e8eea0` | Point the `webview-gui` submodule at our fork. | |
| `380bc83` | `wclap_global_init_with_cache()`: Wasmtime's compile cache configured from a TOML file (folder, size limit); a broken config falls back to Wasmtime's defaults instead of failing every load. | Plugin Circuit keeps compiled code in its own folder (`Plugin Circuit/compiled`, 1 GiB) |
| `1253ed1` | Point the `webview-gui` submodule at the file-dialog commit. | |
| `4692aad` | Single-threaded WCLAPs (no shared memory, most of the catalog) share one instance between the main and audio threads, behind a mutex the audio thread blocked on: a long main-thread call (Spiral303's Export WAV renders offline inside `webview_receive`) stalled the whole audio device. Now the instance lock is a recursive atomic spin-lock (`source/realtime-lock.h`); the audio thread only tries it, spinning against a clock deadline of `ratio x block duration` (default 0.2, `wclap_set_audio_wait_ratio()`), then skips the block (silence) and replays its events in the next one; `wclap_audio_skipped_blocks()` counts. Measured on Spiral303, 128 frames at 48 kHz: 10 exports caused 10 device underruns (worst block 41.5 ms) before, none after (about 15 blocks of that plugin skipped per export); a busy UI skipped half the blocks with ratio 0, none with 0.2. Upstream README calls this out: "the audio thread _may_ block". | Spiral303: clicks on every Export WAV |
| `6f6e08d` | A skipped block (see `4692aad`) no longer cuts to silence: `source/dropout-concealer.h` continues each output channel with a Burg linear-prediction model (order 32, fitted once per gap on the last 25 ms, from direct sums so |k| < 1), fades it out over 30 ms, and crossfades back into real audio over 3 ms. No added latency; ~130 us per gap for two channels. `wclap_set_conceal_dropouts()` (default on). Measured on Spiral303's Export WAV, 128 frames at 48 kHz: the step at a gap's start went from 0.41-0.45 to 0.011-0.016 and at its end from 0.42-0.46 to 0.000 (the plugin's own 99.9th-percentile step is 0.078). Unit tests: `plugin/tests/dropout_concealer_test.cpp`. | Spiral303: clicks at the edges of skipped blocks |
| `f33cd85` | Point the `webview-gui` submodule at `637f38c` (downloads, links, dialogs on macOS). | |
| `c913ef3` | Point the `webview-gui` submodule at `7047041` (a page origin per plugin on macOS). | |
| `fc2dcfc` | Point the `webview-gui` submodule at `d83b455` (pointer lock on macOS). | |
| `f670e68` | A threaded WCLAP that exports `wclap_thread_attach` and its siblings runs `process` on a second WebAssembly instance over the same shared memory, so the main thread's calls and the audio never share a stack. Without the exports nothing changes. | Threaded plugins built with circuit-forge or Breadboard |
| `89b71f7` | A threaded test WCLAP and a multi-instance harness for it (`test-plugins/`). | |
| `adfa077` | Host callbacks look up their plugin wait-free (an array of atomic pointers) instead of through a `shared_mutex`. | |
| `099482f` | No call lock on an attached audio instance: only its plugin calls it, never concurrently. | |
| `36fda01` | The event list's mutex stays off an attached plugin's audio path; its flush while active runs on the audio instance. | |
| `a43ef78` | An attached plugin gets a fixed audio arena at `activate`, sized from its ports: the audio path never locks, allocates or grows it. | |
| `fa36d82` | RealtimeSanitizer check of the attached audio path in the harness. | |
| `2758137` | Bundle files are found on Linux and Windows: a request path is split as text (as a native path `//` made it absolute and Windows added a drive letter). Paths given to the bridge are UTF-8 on every platform. | every hosted GUI served from its bundle, outside macOS |
| `458a3c6` | Point the `webview-gui` submodule at `d6e6375` (the window on Linux and Windows). | |

## webview-gui commits (macOS backend, `apple-osx.h`)

| Commit | Fix | Exposed by |
| --- | --- | --- |
| `25e0f55` | Messages sent to the page get `event.source == window` (the spec's `window.parent` for the page); only trusted (real `postMessage`) binary messages are forwarded to the plugin, so our own synthetic ones aren't echoed back; non-binary messages are left to the page; the base64 fallback decoder allocates the right length. Review: replaced a global "incoming" flag with the browser's own `event.isTrusted`. | Surge XT: presets changed in the UI but not the sound (its page drops messages from any other source) |
| `0c72daa` | Hide scroll bars and the browser context menu in plugin pages. The document itself doesn't scroll; panels inside it still scroll, without bars. The page still gets the `contextmenu` event and can draw its own menu. Host policy rather than a bug: propose upstream as an option. Windows (the CHOC backend) needs the same. | Helm showed scroll bars; right-click showed Reload / Inspect Element |
| `efbf1f5` | `<input type="file">` opens a file dialog: a `WKUIDelegate` with `runOpenPanelWithParameters` shows a modal `NSOpenPanel` (the page's multiple/directory flags). Without one, WebKit silently ignores file pickers. | Radar: its Load button did nothing (drag and drop worked) |
| `637f38c` | Downloads (`<a download>`, blob URLs, responses the page can't show) become a `WKDownload` saved where the user picks in an `NSSavePanel` (a navigation delegate, macOS 11.3+); http(s)/mailto links to other sites, `target="_blank"` and `window.open` open in the default browser (the GUI page stays); `alert`, `confirm` and `prompt` are native `NSAlert` dialogs. Without these WebKit dropped downloads and new windows and returned from dialogs at once. Tested with the web-features test WCLAP (ctest `webview-features`, `docs/WCLAP_FEATURES.md`). | Spiral303's Export MIDI and Polarity's preset export did nothing; Polarity's license link opened nothing |
| `7047041` | Each plugin's page has its own origin, `webview-gui://<plugin id>/` (the CLAP helper passes the plugin id, made a valid hostname; `WebviewGui::create` takes an origin host; the scheme handler skips it), so plugins no longer share `localStorage` and the like. The CHOC backend (Windows, Linux) accepts the host and ignores it for now. What pages stored under the old shared origin isn't visible any more. | every plugin page shared one origin (`webview-gui://`): a page could read or overwrite another plugin's storage |
| `d83b455` | Grant pointer lock: the UI delegate implements WebKit's private `_webViewDidRequestPointerLock:completionHandler:` (WKUIDelegatePrivate, macOS 10.14.4+) and answers yes; without it WebKit refuses every request (`UIDelegate.mm`). Private API: if WebKit stops calling it, requests are refused as before. Checked by hand with a real click (`pointerLock: locked`). | Slide, MNO, coopiano: endless knob drags fell back to plain drags |

## webview-gui commits (CHOC backend, `choc.h`)

| Commit | Fix | Exposed by |
| --- | --- | --- |
| `1366ebc` | Linux: a `GtkPlug` in the host's plain X11 window, with the keyboard focus taken on a click. Windows: the message binding is made once WebView2 is ready (CHOC refuses it before, silently). Both: the message, menu and scroll bar behaviour of the macOS backend. | no hosted GUI could talk to its plugin on Windows; black windows on Linux |
| `d6e6375` | An absolute start path no longer reaches the resource getter as `//path`. | Breadboard's exports: a page named by a `file:` address stayed blank |

Known bridge limitation, worked around in Plugin Circuit rather than fixed: the host `thread-check` extension, when
offered, is called from the bridge's audio-thread instance and traps there (out-of-bounds table access). The inner
host doesn't offer `thread-check` (`src/core/InnerHost.cpp`).

## Worked around in our code

- **clap-wrapper v0.12.1 names the VST3 and AUv2 bundles `.vst3` / `.auv2`:** `make_clapfirst.cmake` reads
  `C1ST_BUNDLE_IDENTIFER` (typo) instead of `C1ST_BUNDLE_IDENTIFIER` for those two formats. `CMakeLists.txt` sets the
  misspelled variable too. Upstream fix to send.

- **clap-wrapper's standalone and AUv2 hosts resize the window but return `false` from `request_resize`.** The
  editor lays out from its real bounds, not the return value (`src/gui/Editor.mm`; tests in `tests/`).
- **WCLAPs that declare no GUI size** (webview-only, e.g. OpenRB 808) get the bridge's 400x250 resizable default, so
  a fixed panel fills only the top of its area. Open, see `BACKLOG.md`.
- **Value text without units** (Pro-54, built with `wclap-cmajor-shell`, whose `value_to_text` drops the patch's
  `unit`). We show the plugin's text as is. Upstream issue to file.
