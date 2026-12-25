#include "plugin/Macros.h"

#include <algorithm>

namespace plugincircuit {

std::string MacroMap::displayName(uint32_t slot) const {
	if (slot >= kNumMacros) return {};
	auto &m = macros[slot];
	if (!m.name.empty()) return m.name;
	return "Macro " + std::to_string(slot + 1);
}

int MacroMap::slotForParam(clap_id paramId) const {
	for (uint32_t i = 0; i < kNumMacros; ++i) {
		auto &t = macros[i].targets;
		if (t.size() == 1 && t[0].paramId == paramId) return (int)i;
	}
	return -1;
}

MacroMap MacroMap::autoMap(const std::vector<ParamInfo> &params) {
	MacroMap map;
	map.autoMapped = true;
	uint32_t slot = 0;
	for (auto &p : params) {
		if (slot >= kNumMacros) break;
		if (!p.automatable() || (p.flags & CLAP_PARAM_IS_HIDDEN)) continue;
		Macro &m = map.macros[slot++];
		m.name = p.name;
		m.targets = {MacroTarget{p.id, p.minValue, p.maxValue, p.stepped()}};
		m.defaultValue = m.targets[0].unmap(p.defaultValue);
	}
	return map;
}

MacroMap MacroMap::follow(const std::vector<ParamInfo> &params) const {
	MacroMap map = *this;
	auto exists = [&](const MacroTarget &t) {
		return std::any_of(params.begin(), params.end(), [&](const ParamInfo &p) { return p.id == t.paramId; });
	};
	std::vector<const ParamInfo *> fresh;
	for (auto &p : params) {
		if (!p.automatable() || (p.flags & CLAP_PARAM_IS_HIDDEN)) continue;
		bool mapped = false;
		for (uint32_t i = 0; i < kNumMacros; ++i) {
			Macro &m = map.macros[i];
			for (auto &t : m.targets) {
				if (t.paramId != p.id) continue;
				mapped = true;
				t.stepped = p.stepped();
				if (autoMapped) t.minValue = p.minValue, t.maxValue = p.maxValue;
				else t.minValue = std::clamp(t.minValue, p.minValue, p.maxValue), t.maxValue = std::clamp(t.maxValue, p.minValue, p.maxValue);
				if (m.targets.size() > 1) continue;
				if (!m.customName) m.name = p.name;
				m.defaultValue = t.unmap(p.defaultValue);
			}
		}
		if (!mapped) fresh.push_back(&p);
	}
	if (!autoMapped) return map;
	for (auto *p : fresh) {
		auto it = std::find_if(map.macros.begin(), map.macros.end(), [](const Macro &m) { return m.targets.empty(); });
		if (it == map.macros.end())
			it = std::find_if(map.macros.begin(), map.macros.end(), [&](const Macro &m) { return std::none_of(m.targets.begin(), m.targets.end(), exists); });
		if (it == map.macros.end()) break;
		*it = {};
		it->name = p->name;
		it->targets = {MacroTarget{p->id, p->minValue, p->maxValue, p->stepped()}};
		it->defaultValue = it->targets[0].unmap(p->defaultValue);
	}
	return map;
}

} // namespace plugincircuit
