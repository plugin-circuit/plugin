#pragma once
// Plugin Circuit's own state: which WCLAP is loaded (by catalog id + content hashes), the macro map,
// the inner plugin's state blob, and a parameter-value snapshot as a fallback.
//
// Binary layout (little endian):  "PLCI" | u32 version | u32 jsonSize | json | u32 innerSize | inner bytes
// Version 2 adds "instance": the instance-scope settings (src/api/SettingsSchema.h). Version 1 loads with defaults.
// Version 3 adds "patch", what the builder holds, and after the inner bytes: u32 moduleSize | the patch's compiled module.
#include "plugin/Macros.h"

#include <choc/containers/choc_Value.h>

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace plugincircuit {

// What the Build view holds. `module` is there only while the patch is the loaded plugin: a session plays without the
// compiler, which needs the editor open.
struct PatchState {
	std::string draft;            // the editor's text, maybe not compiled
	std::string source, name;     // what `module` was compiled from
	std::string ui;               // its custom interface, an HTML page; empty for none
	std::string view = "generic"; // or "custom"
	std::string visual = "off";   // the live view: "wave" or "spectrum"
	std::string shape = "auto";   // of its window with the generic sliders: "square", "classic", "wide" or "tall"
	std::shared_ptr<const std::vector<uint8_t>> module;
};

struct HostState {
	std::string pluginId, pluginName, vendor, packageId, packageSha256, moduleSha256;
	MacroMap macros;
	std::array<double, kNumMacros> macroValues{};
	std::map<clap_id, double> innerParams; // snapshot, used if the inner state blob fails to load
	std::vector<uint8_t> innerState;
	choc::value::Value instance; // instance-scope settings, sanitized (decode fills in defaults)
	PatchState patch;
	std::shared_ptr<const std::vector<uint8_t>> newer; // a later version's state, whole: we can't read it, only give it back
	bool empty() const { return pluginId.empty() && !newer; }
	// Only names a plugin: a session saved while a plugin just chosen was still loading. It starts at its defaults.
	bool fresh() const;
};

std::vector<uint8_t> encodeState(const HostState &state);
std::optional<HostState> newerState(const std::vector<uint8_t> &bytes); // if it is one
std::optional<HostState> decodeState(const std::vector<uint8_t> &bytes, std::string &error);

} // namespace plugincircuit
