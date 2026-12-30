// The Build view: its page (the breadboard repo's ui/) edits Faust and compiles it to a WCLAP. A patch then is the loaded
// plugin like any other: macros, automation, the Params view. This answers the page's requests (its src/host.ts).
#include "core/Invite.h"
#include "core/Util.h"
#include "plugin/PluginCircuitPlugin.h"

#include <Platform.h>
#include <choc/memory/choc_Base64.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace plugincircuit {

bool PluginCircuitPlugin::fits(const std::string &type) const {
	if (type.empty()) return true;
	return kind_ == (type == "instrument" ? Kind::Instrument : type == "note-effect" ? Kind::Midi : Kind::Effect);
}

using choc::value::Value;
using choc::value::ValueView;

// ---- audio thread -----------------------------------------------------------------------------------------------

void PluginCircuitPlugin::finishPatchBlock(float *const *out, uint32_t channels, uint32_t frames) {
	constexpr float kCeiling = 2.0f; // +6 dBFS: feedback gone wrong while live coding stays bearable
	for (uint32_t c = 0; c < channels; ++c) {
		float peak = 0;
		for (uint32_t i = 0; i < frames; ++i) {
			float &x = out[c][i];
			x = std::isfinite(x) ? std::clamp(x, -kCeiling, kCeiling) : 0.0f;
			peak = std::max(peak, std::abs(x));
		}
		if (c < 2 && peak > peak_[c].load(std::memory_order_relaxed)) peak_[c].store(peak, std::memory_order_relaxed);
	}
	if (!channels || !showSound_.load(std::memory_order_relaxed)) return;
	const float scale = 1.0f / float(channels);
	const auto at = scopeAt_.load(std::memory_order_relaxed);
	for (uint32_t i = 0; i < frames; ++i) {
		float sum = 0;
		for (uint32_t c = 0; c < channels; ++c) sum += out[c][i];
		scope_[(at + i) % scope_.size()].store(sum * scale, std::memory_order_relaxed);
	}
	scopeAt_.store(at + frames, std::memory_order_release);
}

// ---- the workbench ---------------------------------------------------------------------------------------------

Value PluginCircuitPlugin::describe() const {
	const auto controls = patchControls();
	auto *table = paramTable();
	auto out = choc::value::createObject({}, "plugin", std::string(plugin_.desc->name), "kind", std::string(kindName()));
	out.addMember("accepts", choc::value::createArray(1, [&](uint32_t) { return std::string(kindName()); }));
	out.addMember("host", std::string(host_->name ? host_->name : ""));
	out.addMember("running", patchLoaded() ? patch_.name : std::string());
	out.addMember("song", choc::value::createObject({}, "playing", songPlays_.load(std::memory_order_relaxed), "tempo", songTempo_.load(std::memory_order_relaxed)));
	out.addMember("controls", choc::value::createArray(uint32_t(controls.size()), [&](uint32_t i) {
		              const auto &p = table->info(controls[i]);
		              return choc::value::createObject({}, "name", p.name, "value", table->value(controls[i]), "min", p.minValue, "max", p.maxValue);
	              }));
	return out;
}

std::string PluginCircuitPlugin::turn(const std::string &name, std::optional<double> wanted) {
	if (!patchLoaded()) return "No patch is running";
	const auto *table = paramTable();
	for (const auto i : patchControls()) {
		const auto &p = table->info(i);
		if (p.name != name) continue;
		const double value = std::clamp(wanted.value_or(p.defaultValue), p.minValue, p.maxValue);
		for (const auto phase : {Phase::Begin, Phase::Update, Phase::End}) uiEdit(false, p.id, value, phase);
		return {};
	}
	return "There is no control named \"" + name + "\"";
}

std::string PluginCircuitPlugin::pageAway() const {
	return showSound_.load(std::memory_order_relaxed) ? "" : "Plugin Circuit shows another view. Ask the user to click Build in its window.";
}

// ---- main thread ------------------------------------------------------------------------------------------------

void PluginCircuitPlugin::loadPatch(std::string source, std::string name, std::vector<uint8_t> module) {
	LoadJob job;
	job.patch = std::make_shared<const std::vector<uint8_t>>(std::move(module));
	job.patchSource = std::move(source);
	job.patchName = std::move(name);
	startLoad(std::move(job));
}

std::vector<size_t> PluginCircuitPlugin::patchControls() const {
	std::vector<size_t> controls;
	if (auto *table = patchLoaded() ? paramTable() : nullptr)
		for (size_t i = 0; i < table->size(); ++i)
			if (!(table->info(i).flags & (CLAP_PARAM_IS_READONLY | CLAP_PARAM_IS_HIDDEN))) controls.push_back(i); // else: the transport's
	return controls;
}

Value PluginCircuitPlugin::describeInterface() const {
	return choc::value::createObject({}, "ui", patch_.ui, "view", patch_.view, "visual", patch_.visual, "shape", patch_.shape);
}

Value PluginCircuitPlugin::pollBuild(const ValueView &args) {
	housekeeping();
	auto *table = patchLoaded() ? paramTable() : nullptr;
	const auto controls = patchControls();
	const auto count = uint32_t(controls.size());
	const uint64_t generation = table ? table->generation() : 0;
	auto out = choc::value::createObject({});
	out.addMember("generation", int64_t(generation));
	out.addMember("revision", int64_t(patchRevision_));
	out.addMember("loading", load_ != nullptr);
	out.addMember("error", !patchError_.empty() || !patchLoaded() ? patchError_ : moduleError());
	out.addMember("name", patchLoaded() ? patch_.name : std::string());
	out.addMember("song", choc::value::createObject({}, "playing", songPlays_.load(std::memory_order_relaxed), "tempo", songTempo_.load(std::memory_order_relaxed)));
	out.addMember("peak", choc::value::createArray(2, [&](uint32_t c) { return double(peak_[c].exchange(0, std::memory_order_relaxed)); }));
	out.addMember("values", choc::value::createArray(count, [&](uint32_t i) { return table->value(controls[i]); }));
	out.addMember("texts", choc::value::createArray(count, [&](uint32_t i) { return paramTextCached(table->info(controls[i]).id, table->value(controls[i])); }));
	workbench_.addTo(out);
	if (!uploadRefused_.empty()) out.setMember("published", choc::value::createObject({}, "error", std::exchange(uploadRefused_, {})));
	if (uint64_t(args["revision"].getWithDefault<int64_t>(0)) != patchRevision_) {
		out.addMember("source", patch_.draft);
		out.addMember("interface", describeInterface());
	}
	if (uint64_t(args["generation"].getWithDefault<int64_t>(0)) != generation) {
		const auto *map = macros_.load(std::memory_order_acquire);
		out.addMember("controls", choc::value::createArray(count, [&](uint32_t i) {
			              const auto &p = table->info(controls[i]);
			              return choc::value::createObject({}, "id", int64_t(p.id), "name", p.name, "group", p.module, "min", p.minValue, "max",
			                                               p.maxValue, "def", p.defaultValue, "stepped", p.stepped(), "slot", int32_t(map->slotForParam(p.id)));
		              }));
	}
	return out;
}

Value PluginCircuitPlugin::buildRequest(const std::string &command, const ValueView &args) {
	auto text = [&](const char *name) { return args[name].getWithDefault<std::string>(""); };
	auto number = [&](const char *name) { return args[name].getWithDefault<double>(0); };
	if (command == "poll") return pollBuild(args);
	if (command == "upload" && !Invite::uploads()) { // the page hides it, unless the store said so just now
		uploadRefused_ = "Uploading is closed during the beta. Save your plugin as a file instead.";
		return {};
	}
	if (workbench_.request(command, args)) return {};
	if (command == "hello") {
		if (buildWindow_) workbench_.open(buildWindow_);
		auto hello = choc::value::createObject({}, "home", std::string(kindName()), "app", false, "embedded", true, "firstTime", false,
		                                       "source", patch_.draft, "interface", describeInterface(), "compiled",
		                                       patchLoaded() ? patch_.source : std::string(), "playing", patchLoaded());
		hello.addMember("revision", int64_t(patchRevision_));
		hello.addMember("version", std::string(PLUGINCIRCUIT_VERSION));
		hello.addMember("api", Paths::apiBase());
		hello.addMember("helper", breadboard::platform::text(breadboard::platform::helper()));
		hello.addMember("publisher", breadboard::Workbench::publisher());
		return hello;
	}
	if (command == "scope") {
		std::array<float, kScope> samples;
		const auto end = scopeAt_.load(std::memory_order_acquire);
		for (uint32_t i = 0; i < kScope; ++i) samples[i] = scope_[(end - kScope + i) % scope_.size()].load(std::memory_order_relaxed);
		return choc::value::createObject({}, "samples", choc::base64::encodeToString(samples.data(), sizeof(samples)), "sampleRate", sampleRate_);
	}
	if (command == "interface") {
		patch_.ui = text("ui");
		patch_.view = text("view");
		patch_.visual = text("visual");
		patch_.shape = text("shape");
		markDirty();
	} else if (command == "draft") {
		patch_.draft = text("source");
		markDirty();
	} else if (command == "load") {
		std::vector<uint8_t> module;
		if (choc::base64::decodeToContainer(module, text("module")) && !module.empty()) {
			patch_.draft = text("source");
			loadPatch(patch_.draft, text("name"), std::move(module));
		} else {
			patchError_ = "The compiled patch didn't arrive whole";
		}
	} else if (command == "edit") {
		const auto controls = patchControls();
		auto *table = paramTable();
		const auto index = size_t(number("index"));
		if (index >= controls.size() || uint64_t(number("generation")) != table->generation()) return {}; // of a patch that is gone
		const auto phase = text("phase");
		uiEdit(false, table->info(controls[index]).id, number("value"), phase == "begin" ? Phase::Begin : phase == "end" ? Phase::End : Phase::Update);
	} else if (command == "note") {
		uiNote(int16_t(number("key")), number("velocity"), args["on"].getWithDefault<bool>(false));
	}
	return {};
}

} // namespace plugincircuit
