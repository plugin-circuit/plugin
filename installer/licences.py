#!/usr/bin/env python3
"""licences.py <build folder> <out folder> [--own-tests-with-unlicensed-webview-gui]: the licence texts of everything in the plugins and what they are for.
A part whose licence file isn't where it was stops the build: look what changed, don't leave it out."""
import json, pathlib, re, shutil, subprocess, sys

repo = pathlib.Path(__file__).resolve().parent.parent
own_tests = "--own-tests-with-unlicensed-webview-gui"
build, out = pathlib.Path(sys.argv[1]).resolve(), pathlib.Path(sys.argv[2])
deps, cpm = build / "_deps", build / "cpm"
bridge, modules = deps / "wclap-bridge-src", deps / "wclap-bridge-src/modules"
ui = deps / "breadboard-src/ui"
shutil.rmtree(out, ignore_errors=True)
out.mkdir(parents=True)

def git(folder, *a):
    return subprocess.run(["git", "-C", folder, *a], check=True, capture_output=True, text=True).stdout.strip()

def web(folder):  # where exactly this version's source is
    url = re.sub(r"\.git$", "", git(folder, "remote", "get-url", "origin"))
    return f"{url}/tree/{git(folder, 'rev-parse', 'HEAD')}"

parts = []  # name, licence, source, files
def part(name, licence, source, *files):
    texts = "\n\n".join(pathlib.Path(f).read_text(errors="replace").strip() for f in files)
    if texts: (out / f"{name}.txt").write_text(texts + "\n")
    parts.append((name, licence, source))

part("Plugin Circuit", "AGPL-3.0", web(repo), repo / "LICENSE")
part("Breadboard (the Build view)", "AGPL-3.0; its custom interface scripts MIT-0", web(deps / "breadboard-src"),
     deps / "breadboard-src/LICENSE", ui / "src/custom/LICENSE")
part("tanh-net", "AGPL-3.0 (the text is Plugin Circuit's)", "https://github.com/tanh-lab/tanh-lib, commit 5741527, and Plugin Circuit's patch")
part("wclap-bridge", "BSL-1.0", web(bridge), bridge / "LICENSE.txt")
part("wclap-cpp", "MIT", web(modules / "wclap-cpp"), modules / "wclap-cpp/LICENSE.txt")
if (webview := modules / "webview-gui").is_dir() and any(webview.iterdir()):  # a bridge from before its own web view
    if licence := list(webview.glob("LICEN*")):
        part("webview-gui", "see its text", web(webview), *licence)
    elif own_tests not in sys.argv[3:]:
        sys.exit("webview-gui is in this build and has no licence: nobody may get the package. Move WCLAP_BRIDGE_TAG to a bridge with "
                 f"its own web view, or give {own_tests} for one that stays on this Mac")
    else:
        print("WARNING: with webview-gui, which has no licence: this package may not be passed on", file=sys.stderr)
        part("webview-gui", "NONE STATED BY ITS AUTHOR", web(webview))
if (webview2 := deps / "webview2-sdk-src").exists():  # Windows: the bridge's window for hosted pages
    part("Microsoft WebView2 SDK", "BSD-3-Clause", "https://www.nuget.org/packages/Microsoft.Web.WebView2", webview2 / "LICENSE.txt",
         webview2 / "NOTICE.txt")
part("CHOC", "ISC", web(modules / "choc"), modules / "choc/LICENSE.md")
part("CLAP", "MIT", web(modules / "clap"), modules / "clap/LICENSE")
part("clap-wrapper", "MIT", web(deps / "clap-wrapper-src"), deps / "clap-wrapper-src/LICENSE")
fmt = (deps / "clap-wrapper-src/libs/fmt/fmt/format.h").read_text()
(out / "fmt.txt").write_text(fmt[fmt.index("/*") + 2 : fmt.index("*/")].strip() + "\n")
parts.append(("fmt", "MIT", "https://github.com/fmtlib/fmt"))
part("VST 3 SDK", "GPL-3.0 (of the SDK's two licences), parts BSD-3-Clause", web(cpm / "vst3sdk"),
     *(cpm / "vst3sdk" / d / "LICENSE.txt" for d in ("pluginterfaces", "base", "public.sdk")), repo / "installer/licences/GPL-3.0.txt")
part("AudioUnitSDK", "Apache-2.0", web(cpm / "AudioUnitSDK"), cpm / "AudioUnitSDK/LICENSE.txt")
part("RtAudio", "MIT", web(cpm / "rtaudio"), cpm / "rtaudio/LICENSE")
part("RtMidi", "MIT", web(cpm / "rtmidi"), cpm / "rtmidi/LICENSE")
wasmtime = re.search(r'WASMTIME_VERSION "([^"]+)"', (deps / "wasmtime-c-api-arm64-src/include/wasmtime.h").read_text())[1]
listed = repo / "installer/licences/wasmtime.txt"
if not listed.read_text().startswith(f"Wasmtime {wasmtime}\n"):
    sys.exit(f"{listed} is for another version than {wasmtime}: run installer/wasmtime_licences.py")
part("Wasmtime", "Apache-2.0 WITH LLVM-exception; its Rust crates MIT, Apache-2.0, BSD, Unicode-3.0, Zlib, ...",
     f"https://github.com/bytecodealliance/wasmtime/tree/v{wasmtime}", listed)
page = build / "builder-ui"
part("Faust compiler and libraries (faustwasm)", "LGPL-2.1, each library function its own",
     "https://github.com/grame-cncm/faustwasm and https://github.com/grame-cncm/faust", page / "faust/NOTICE.txt", page / "faust/COPYING.txt")
part("faustwasm-webclap", "MIT", "https://www.npmjs.com/package/@faustwave/faustwasm-webclap", page / "adapter/LICENSE",
     page / "adapter/THIRD-PARTY-NOTICES.md", page / "adapter/THIRD-PARTY-NOTICES-threads.md")

# what the Build view's page is bundled from
npm, todo = {}, [n for n in json.loads((ui / "package.json").read_text())["dependencies"]]
while todo:
    name = todo.pop()
    folder = ui / "node_modules" / name
    if name in npm or name == "@grame/faustwasm" or not folder.exists(): continue
    package = json.loads((folder / "package.json").read_text())
    npm[name] = (package, folder)
    todo += package.get("dependencies", {})
text = []
for name, (package, folder) in sorted(npm.items()):
    files = [f for f in folder.iterdir() if f.name.upper().startswith("LICEN")]
    if not files: sys.exit(f"{name}: no licence file")
    text += [f"{'=' * 80}\n{name} {package['version']}  {package.get('license')}\n{'=' * 80}\n", files[0].read_text().strip(), ""]
(out / "CodeMirror and other scripts.txt").write_text("\n".join(text))
parts.append(("CodeMirror and other scripts", ", ".join(sorted({p.get("license", "?") for p, _ in npm.values()})), "https://www.npmjs.com, names and versions in the text"))

lines = ["Plugin Circuit is free software under the GNU Affero General Public License, version 3. It comes without warranty.",
         "The source code of this version and how to build it:", parts[0][2], "",
         "It is made with the parts below. Their licence texts are in this folder.", ""]
for name, licence, source in parts: lines += [name, f"  {licence}", f"  {source}", ""]
lines += ["VST is a trademark of Steinberg Media Technologies GmbH.", ""]
(out / "Read me.txt").write_text("\n".join(lines))
print(f"{len(parts)} parts, {len(npm)} npm packages")
