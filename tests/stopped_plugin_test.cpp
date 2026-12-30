// What a user can do about a plugin that stopped or that didn't take its session's settings, without our window: Retry, the
// start with default settings, and what the session keeps meanwhile. And what the page is told.
// Usage: plugincircuit-stopped-plugin-test <folder with the test WCLAPs' archives>
#include "OpenSession.h"
#include "Track.h"

#include "api/Api.h"
#include "plugin/PluginCircuitPlugin.h"

const void *plugincircuit_entry_get_factory(const char *id);

namespace {
using plugincircuit::HostState;
using plugincircuit::PluginCircuitPlugin;

struct Ours : Track { // with what the page can do
	PluginCircuitPlugin &p{*static_cast<PluginCircuitPlugin *>(plugin->plugin_data)};
	plugincircuit::Api api;
	explicit Ours(const char *kind) : Track(kind) { p.registerApi(api); }
	choc::value::Value page() { return choc::value::Value(api.request("store.get", choc::value::createObject({}, "store", "plugin"))["result"]["value"]); }
	std::string kept() { return std::string(page()["kept"].getString()); }
	HostState saved() {
		std::string error;
		auto s = plugincircuit::decodeState(save(), error);
		CHECK(s, "%s", error.c_str());
		return s ? *s : HostState{};
	}
	void stopIt() {
		bounceOne(62);
		CHECK(!p.moduleError().empty(), "it should have stopped");
	}
	bool runs() {
		return pump(10, [&] { return p.moduleError().empty() && !page()["status"].toString().empty() && page()["status"].getString() == "ready"; });
	}
	void edit(double value) {
		p.uiEdit(false, 0, value, plugincircuit::Phase::Begin);
		p.uiEdit(false, 0, value, plugincircuit::Phase::End);
		bounceOne();
		plugin->on_main_thread(plugin);
	}
};

void stopped(Sessions &sessions) {
	const auto &w = sessions.events;
	sessions.cache(w);
	Ours track("synth");
	track.load(Sessions::state(w, -10));
	track.start();
	const auto before = track.save();
	track.stopIt();
	CHECK(!track.page()["retried"].getBool());
	track.p.uiLoad(w.id, w.sha256);
	track.p.uiLoad(w.id, w.sha256);
	CHECK(track.save() == before, "while it loads again, asked for twice");
	CHECK(track.runs() && track.bounceOne().peak > 0.001f && track.save() == before, "Retry brings it back with its settings");
	CHECK(track.kept().empty());

	track.stopIt();
	CHECK(track.page()["retried"].getBool(), "now the page offers the default settings");
	track.p.uiLoad(w.id, w.sha256, true);
	CHECK(track.save() == before, "while it loads");
	CHECK(track.runs() && track.kept() == "defaults");
	CHECK(track.save() == before, "the session has the old ones still");
	track.stopIt();
	CHECK(track.save() == before, "and if it stops even so");
	track.p.uiLoad(w.id, w.sha256, true);
	CHECK(track.runs());
	track.edit(-3);
	CHECK(track.kept().empty() && near(float(track.saved().innerParams.at(0)), -3), "changed: the new ones count (%f)", track.saved().innerParams.at(0));
}

void refused(Sessions &sessions) {
	const auto &w = sessions.broken;
	sessions.cache(w);
	std::string error;
	auto s = *plugincircuit::decodeState(Sessions::state(w, -10), error);
	s.innerState = {1, 2, 3};
	Ours track("fx");
	track.load(plugincircuit::encodeState(s));
	track.start();
	CHECK(track.runs() && track.kept() == "refused" && track.saved().innerState == s.innerState);
	bool told = false;
	const auto list = track.p.errorsValue();
	for (uint32_t i = 0; i < list.size(); ++i) told = told || list[i]["source"].getString() == "state";
	CHECK(told, "in the list of errors");
	track.edit(-3);
	const auto after = track.saved();
	CHECK(track.kept().empty() && after.innerState != s.innerState && near(float(after.innerParams.at(0)), -3));
}

void newer(Sessions &sessions) {
	sessions.cache(sessions.gain);
	auto state = Sessions::state(sessions.gain, kGainDb);
	state[4] = 99;
	Ours track("fx");
	track.load(state);
	CHECK(track.page()["missing"]["newer"].getBool());
	track.p.uiLoad("studio.plugincircuit.test.gone", ""); // picked, but it can't be had
	track.pump(2, [&] { return track.page()["status"].getString() == "missing"; });
	CHECK(track.save() == state);
	track.p.uiLoad(sessions.gain.id, sessions.gain.sha256);
	CHECK(track.runs() && track.savedPlugin() == sessions.gain.id, "until something is there in its place");
}
} // namespace

int main(int argc, char **argv) {
	if (argc != 2) return 2;
	{
		Sessions sessions(argv[1]);
		factory = static_cast<const clap_plugin_factory *>(plugincircuit_entry_get_factory(CLAP_PLUGIN_FACTORY_ID));
		stopped(sessions);
		refused(sessions);
		newer(sessions);
	}
	std::printf(failures ? "%d failure(s)\n" : "PASS\n", failures);
	std::fflush(stdout);
	std::_Exit(failures ? 1 : 0);
}
