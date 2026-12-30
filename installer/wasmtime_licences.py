#!/usr/bin/env python3
"""Writes installer/licences/wasmtime.txt: the crates in Wasmtime's C API for Apple Silicon and their licence texts.
Run it again when WCLAP_BRIDGE_TAG brings another Wasmtime version (installer/build.sh compares it):
  git clone --depth 1 -b v<version> https://github.com/bytecodealliance/wasmtime && installer/wasmtime_licences.py wasmtime
Needs cargo (it downloads the crates)."""
import json, pathlib, subprocess, sys

root = pathlib.Path(sys.argv[1]).resolve()
target = ["--locked", "--filter-platform", "aarch64-apple-darwin"]
# the features of its CMake build: the default ones and logging
cargo = lambda *a: subprocess.run(["cargo", *a], cwd=root, check=True, capture_output=True, text=True).stdout
packages = {(p["name"], p["version"]): p for p in json.loads(cargo("metadata", "--format-version", "1", *target))["packages"]}
tree = cargo("tree", "-p", "wasmtime-c-api", "--features", "logging", "--locked", "--target", "aarch64-apple-darwin", "-e", "normal", "--prefix", "none", "-f", "{p}")
used = sorted({(w[0], w[1].lstrip("v")) for w in (line.split() for line in tree.splitlines()) if len(w) > 1})

texts, crates, without = {}, [], []
for key in used:
    p = packages[key]
    folder = pathlib.Path(p["manifest_path"]).parent
    ours = folder.is_relative_to(root)
    files = [f for f in sorted(folder.iterdir()) if f.is_file() and f.name.upper().startswith(("LICEN", "COPYING", "COPYRIGHT", "NOTICE", "UNLICENSE"))]
    if ours and not files: files = [root / "LICENSE"]
    crates.append(f"{key[0]} {key[1]}  {p['license']}")
    if not files: without.append(f"{key[0]} {key[1]}  {p['license']}  {', '.join(a.split(' <')[0] for a in p['authors'])}  {p['repository'] or ''}")
    for f in files:
        text = "\n".join(line.rstrip() for line in f.read_text(errors="replace").strip().splitlines())
        texts.setdefault(text, []).append(f"{key[0]} {key[1]}")
version = packages[next(k for k in used if k[0] == "wasmtime")]["version"]
out = [f"Wasmtime {version}", "", "Its C API library is built from these Rust crates:", "", *crates, "",
       "These packages carry no licence file of their own (the licence texts are those of the others below):", "", *without]
for text, of in sorted(texts.items(), key=lambda t: t[1]):
    out += ["", "=" * 80, ", ".join(sorted(set(of))), "=" * 80, "", text]
pathlib.Path(__file__).with_name("licences").joinpath("wasmtime.txt").write_text("\n".join(out) + "\n")
print(f"Wasmtime {version}: {len(used)} crates, {len(texts)} texts, {len(without)} without a file")
