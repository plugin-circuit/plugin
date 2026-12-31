# Backlog

Ideas and known issues for the Plugin Circuit host plugin, roughly by priority within each section. Fixes we carry
in upstream code are listed in `UPSTREAM.md`.

## Closed beta

[TESTERS.md](TESTERS.md) is the testers' guide, [INSTALLER.md](INSTALLER.md) how the package is made.

- **Values turned in the DAW don't replace settings a session keeps** (a plugin that didn't take them, or was started with
  default settings after it stopped): we can't tell a hand from automation. Turning something in our window does.
- **Kept settings on Windows and Linux:** a change in a plugin's own window counts if the plugin reports a gesture. Only the
  Mac's window also notices clicks and keys there, for plugins that report values alone (`uiTouched()`).
- **Publishing sends no invite.** The Build view's upload is the breadboard repo's own, so with a store that wants an
  invite the dialog says that uploads are closed (`Invite::uploads()`). It needs the header, once testers may upload.
- **The hardened runtime is untested where it counts.** `installer/check_jit.sh` needs a Mac with System Integrity
  Protection on; the apps' windows, and a signed and notarized package, need a try by hand.
- **The log has no messages of the bridge** (`BridgeLog.h`): they go to stderr until it has a log API.

## Hosted plugin GUIs

- **GUI size from the plugin or the catalog, not guessed.** WCLAPs with only `clap.webview` declare no size: the bridge
  defaults to 400x250, resizable, so a fixed panel like OpenRB 808 fills only the top of its area. Plan: prefer the
  WCLAP's `clap.gui` (`get_size` / `can_resize` / `adjust_size`); else the catalog's package metadata (preferred size,
  resizable), recorded by the upload checker, which already loads the GUI, and editable by the developer. A content
  measurement heuristic was tried and removed (unreliable for pages that build late or animate).
- **VoiceOver presses aren't seen as input.** The bridge lets a page open links and dialogs only after a mouse or key event
  in its view (`PageRequests`). VoiceOver's press (VO-Space) goes to WebKit's page process and brings the view no event,
  and WebKit's public headers have no way to recognise one. A refused save is explained by a message, a refused link isn't. Ways out:
  Tab and Enter, or VO-Shift-Space (a real mouse click). Not tried with VoiceOver running.
- **Several exports in one click on Linux.** WebKit starts only the last of several download links clicked at once; the
  bridge asks again for the others (`PageDownloads`). On Linux it can't see links outside of the document, so of several
  such files only the last is offered, without a message.
- **Catalog-wide GUI check.** Open every catalog plugin's GUI in the test harness (`tests/editor_resize_test.mm`):
  created, fills its area, a message round trip with the DSP, screenshots at a few sizes. Run on upload. The earlier
  catalog check only tested audio, which is how the GUI bugs in `UPSTREAM.md` went unnoticed.
- **Zoom stays the fallback** for fixed-size webview GUIs. To check: canvas-based UIs (Surge XT, Six Sines) under page
  zoom: sharp, or upscaled bitmaps?
- **White flashes on resize.** The webview now draws no background and the plugin's sampled edge color fills behind it.
  If flashes remain: freeze a snapshot during live resize, remove it once the page has redrawn. Longer term: propose a
  background color field for webview GUIs in the WebCLAP / webview-gui spec.
- **Picker embedded in the host** repeats our header (its own wordmark and "Choose an instrument"): hide both when
  embedded, keep the search.
- **Single webview (iframe) hosting.** Considered and parked: the two-view design works and is tested; an iframe would
  mean serving the WCLAP's files and relaying its messages ourselves.

## Platforms (Windows, Linux)

The plugin (CLAP, VST3, standalone apps) builds and shows its window on macOS, Windows and Linux; CI builds and tests
all three (`tests/editor_window_test.cpp` opens the window with a hosted GUI on Windows and Linux). None of it has run
in a real Windows or Linux DAW yet. The Windows plan: [WINDOWS.md](WINDOWS.md). The WCLAP features we don't support yet
on any platform (export/download, clipboard, links, storage, preset discovery, ...): [WCLAP_FEATURES.md](WCLAP_FEATURES.md).

How the window works on Linux (`src/gui/Editor_linux.cpp`): a `GtkPlug` inside the host's X11 window. DAWs don't speak
XEmbed, so we map the plug and take the keyboard ourselves, and the host's 16 ms CLAP timer runs GTK's events. Hosts
without `clap.timer-support` can't show it. Wayland-only hosts aren't supported (CLAP has no embedding there).

Open on Windows and Linux:

1. The hosted GUI's background colour sampling (no white flash) and forwarding note keys from a focused plugin GUI to
   the on-screen keyboard are macOS-only (an `NSEvent` monitor).
2. Windows: the save dialogs of plugin pages (exports, downloads) are written but untested; nobody has pressed one yet.
   If the window closes before the message that a file wasn't saved could show, nobody hears of it there (macOS and Linux
   show it anyway).
3. Windows: per-monitor DPI and CLAP's `set_scale`; fixed-size webview GUIs aren't zoomed (Linux and macOS do).
4. Linux: clap-wrapper gives every standalone app the id `org.gtk.example`, so a second app opens in the first one, and
   names the VST3's folder `x86_64-linux` on ARM too.

Already portable (no work expected): the bridge's non-blocking audio lock and dropout concealment (`cpuRelax` covers
x86 and ARM; `steady_clock` is QueryPerformanceCounter on Windows), the cache logic apart from the lock, settings,
the performance meter, networking (tanh-net has WinHTTP and curl backends).

## Caches

- Done: compiled code in `Plugin Circuit/compiled` (Wasmtime prunes it at 1 GiB); no duplicate archives; per package
  `usage.json` (last loaded, last saved in a DAW session); loaded packages are locked against deletion across processes;
  Settings > Cache lists them and deletes selected / unused for 30 days / all, and clears compiled code.
- **Automatic eviction** for packages: a size budget (e.g. 4 GB), evicting try-outs (never saved in a session) and the
  least recently used first, never anything in use. Today packages only go when the user deletes them.
- **Catalog keeps every published version** (content-addressed by sha256), so an evicted package an old session needs
  can be downloaded again. Server-side guarantee, not enforced yet.
- Wasmtime's old default cache (`~/Library/Caches/BytecodeAlliance.wasmtime`) is no longer used by us but isn't
  deleted automatically: other Wasmtime apps may share it.

## Session state and loading

- Done: **a bounce right after opening a session contains the plugin.** `state load` waits for a package that is in the
  cache (5 s at most: from the compile cache it takes about 0.1 s, but a module compiled for the first time can take
  minutes), and only downloads go on in the background. Once the DAW says it renders offline (`clap.render`), the main
  thread finishes a running load, a download too (10 minutes at most), before the render starts. After a wait in vain
  nobody else in the process waits until that load has ended (`src/plugin/LoadWait.h`), so a compile that hangs holds
  the DAW up once, not once for each track. The newest state always wins, whatever still loads. Tests:
  `offline-render`, `offline-render-vst3`, `offline-render-au`.
- **Still open for bounces:** clap-wrapper v0.12.1 passes the offline mode on for VST3 (`kOffline`; `kPrefetch` counts
  as real time), but its AUv2 doesn't know `kAudioUnitProperty_OfflineRender`. So in an AU, or in a VST3 DAW that
  doesn't announce the bounce, a plugin that must first be downloaded, or compiles for more than 5 s, is still missing
  if the bounce starts before it's there. The mode isn't forwarded to the hosted plugin, though the bridge could.
  Some DAWs set a state and render on a thread of their own, against the formats' rules (reported for GarageBand and
  some VST3 hosts on the JUCE forum, not seen by us). If their main thread doesn't take the state within 0.25 s, that
  thread applies it itself; only with our window open does the plugin come later, and the errors list says so. Until
  such a load is done, the DAW's main thread waits if it saves, activates or opens our window (parameter infos, values,
  the latency and the tail don't wait).
- **clap-wrapper isn't made for those DAWs either:** a state applied on another thread ends in its `param_rescan` and
  `register_timer` there, which it calls main-thread functions, and its AUv2 `SaveState` and `RestoreState` race for a
  member if two threads call them at once (ThreadSanitizer). A DAW whose `param_rescan`, `mark_dirty` or a timer call
  blocks for its main thread, while that waits for us, would hang; `request_restart` and the latency are only sent once
  nobody has to wait for us any more. For upstream.
- **A compile can't be cancelled:** a state that replaces a plugin still compiling waits behind it, as the bridge
  compiles one module at a time, and removing the track that compiles waits for its end (others don't). Bearable for
  the beta: of 164 packages compiled for the first time the median took 1.45 s, 6 more than 5 s, the worst 10.9 s, on
  a busy M-series Mac. Likewise a store that accepts the request for a plugin's metadata and stays silent holds up
  removing that track for up to 15 s; a silent download doesn't on macOS and Linux. On Windows it does for up to 600 s:
  tanh-net's WinHTTP backend looks for `cancel()` only between calls that block that long. To be fixed in tanh-lib
  (asynchronous WinHTTP, or closing the request from `cancel()`), as we only copy it, and tried on Windows.
- Done: **a session saved while its plugin loads keeps it.** `state save` writes the state that was asked for, unchanged,
  from the moment the DAW hands it over until the plugin has it, and after a load that failed. A newer state (another
  plugin, none, or the one that still plays) drops the load that runs. Until a plugin picked in the store is there, the
  session keeps what it replaces, or, with nothing there, its name. Test: `session-save`.
- **Data outside the session.** The session holds the plugin's full `clap.state` (plus a parameter snapshot), but not
  files it writes to its `/presets`, `/cache`, `/var` folders (per package, on this machine): samples loaded into it,
  its own user presets. A plugin that keeps only a path in its state breaks on another machine. Plan: WebCLAP docs
  require everything a session needs to be in `clap.state`; the upload checker flags plugins that write to `/var`;
  later CLAP's resource-directory extension (not in the bridge yet).
- Already handled: a plugin that fails to load keeps its saved state untouched (re-saved as is) and shows "unavailable",
  also when another plugin played on that track before. Retry loads it with that state.

## Plugin entries and I/O

- **FX with a note input** (vocoders, MIDI-triggered effects) and **Synth with a side-chain input** (synths that
  process audio). The latter is also how Logic hosts plugins that need both.

## Upstream

- PRs to wclap-bridge / webview-gui for each fix in `UPSTREAM.md` (drafted by us, submitted by Valentin).
- Issue for `wclap-cmajor-shell`: `value_to_text` drops the parameter's `unit` (Pro-54 shows "29.92" instead of "29.92 st").
- `/user`, `/factory` mounts: Surge XT and Six Sines expect a writable user folder ("User directory is non-writable"),
  so user presets can't be saved. Bridge mounts today: `/plugin.wclap`, `/presets`, `/cache`, `/var`.

## To verify in the real app

- MIDI-only note dialect conversion against a real plugin.
- Note keys forwarded from a focused plugin GUI to the on-screen keyboard.
- The play button (standalone, no host transport).
- Coopiano reports 140 samples of latency but measures 305 (same as the prototype).

## Not this repo

- Website: open source after a gitleaks scan of the full history and a licence choice (AGPL-3.0 or MIT).
- libplugincircuit: check the CI run of the last push.
