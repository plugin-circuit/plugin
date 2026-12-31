// What a user can do about a plugin that stopped or that didn't take its session's settings, without our window: Retry, the
// start with default settings, and what the session keeps meanwhile. And what the page is told.
// Usage: plugincircuit-stopped-plugin-test <folder with the test WCLAPs' archives> [<another archive> <its plugin's id> <fx|synth>]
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

// A plugin that reports values by itself changes nothing the user did (String Machine does, and has a LFO light)
void restless(Sessions &sessions, const TestWclap &w, const char *kind, double seconds) {
	sessions.cache(w);
	std::string error;
	auto s = *plugincircuit::decodeState(Sessions::state(w, 0), error);
	s.innerParams.clear();
	s.innerState = {1, 2, 3};
	const auto session = plugincircuit::encodeState(s);
	for (const char *what : {"left alone", "clicked", "turned"}) {
		Ours track(kind);
		track.load(session);
		track.start();
		CHECK(track.runs() && track.kept() == "refused", "%s: '%s'", w.id.c_str(), track.kept().c_str());
		const bool alone = !std::strcmp(what, "left alone");
		if (!std::strcmp(what, "clicked")) track.p.uiTouched();
		if (!std::strcmp(what, "turned")) track.edit(track.page()["plugin"].isVoid() ? 0 : 0.5);
		const auto blocks = int(seconds * 48000 / kFrames);
		std::thread([&] { for (int i = 0; i < blocks; ++i) track.block(); }).join();
		std::this_thread::sleep_for(std::chrono::milliseconds(alone ? 2100 : 0)); // nor is it a matter of time
		std::thread([&] { for (int i = 0; i < blocks; ++i) track.block(); }).join();
		track.plugin->on_main_thread(track.plugin);
		if (alone) CHECK(track.kept() == "refused" && track.save() == session, "%s changed its session by itself", w.id.c_str());
		else CHECK(track.kept().empty() && track.save() != session, "%s: %s", w.id.c_str(), what);
	}
}

// It lives, but never saves a state: its parameters are what there is to keep
void neverSaves(Sessions &sessions) {
	const auto &w = sessions.restless;
	sessions.cache(w);
	const auto level = [](const HostState &s) { return float(s.innerParams.at(0)); };
	Ours track("fx");
	track.load(Sessions::state(w, -10));
	track.start();
	CHECK(track.runs() && near(level(track.saved()), -10));
	track.edit(-3);
	CHECK(near(level(track.saved()), -3), "%f", level(track.saved()));
	const auto again = track.save();
	Ours reopened("fx");
	reopened.load(again);
	reopened.start();
	CHECK(reopened.runs() && near(level(reopened.saved()), -3));
	reopened.edit(-20);
	CHECK(near(level(reopened.saved()), -20), "%f", level(reopened.saved()));
}

// While the DAW is stopped, what our window sends waits. A state loaded after it counts
void queued(Sessions &sessions) {
	const auto &w = sessions.gain;
	sessions.cache(w);
	Ours track("fx");
	track.load(Sessions::state(w, kGainDb));
	track.start();
	CHECK(track.runs() && track.plays(track.bounceOne()));
	const auto session = track.save();
	track.p.uiEdit(false, 0, -50, plugincircuit::Phase::Set);
	track.p.uiEdit(true, 0, 0.1, plugincircuit::Phase::Set);
	track.load(session);
	CHECK(track.plays(track.bounceOne()) && track.plays(track.bounceOne()), "an edit from before the state");
	CHECK(near(float(track.saved().innerParams.at(0)), kGainDb));
	track.p.uiEdit(false, 0, -50, plugincircuit::Phase::Begin); // a drag that a state interrupts
	track.bounceOne();
	track.p.uiEdit(false, 0, -50, plugincircuit::Phase::End);
	track.load(session);
	track.bounceOne();
	track.edit(-20);
	CHECK(near(float(track.saved().innerParams.at(0)), -20), "edits work afterwards");
}

// A state for a plugin that plays and has parameters only
void whilePlaying(Sessions &sessions) {
	for (const auto *w : {&sessions.noState, &sessions.restless}) {
		sessions.cache(*w);
		Ours track("fx");
		track.load(Sessions::state(*w, 0));
		track.start();
		CHECK(track.runs() && !track.plays(track.bounceOne()));
		std::string error;
		auto s = *plugincircuit::decodeState(Sessions::state(*w, kGainDb), error);
		if (w == &sessions.restless)
			for (clap_id id = 2; id < 1500; ++id) s.innerParams[id] = id / 1500.0;
		const auto same = [&](const HostState &now) {
			for (auto &[id, v] : s.innerParams)
				if (const auto at = now.innerParams.find(id); at == now.innerParams.end() || std::abs(at->second - v) > 1e-9) return false;
			return true;
		};
		track.p.uiEdit(false, 0, -50, plugincircuit::Phase::Set);
		track.load(plugincircuit::encodeState(s));
		CHECK(same(track.saved()), "%s: saved before the next block", w->id.c_str());
		track.plugin->on_main_thread(track.plugin);
		CHECK(same(track.saved()), "%s: and after housekeeping", w->id.c_str());
		CHECK(track.plays(track.bounceOne()), "%s: the next block has it", w->id.c_str());
		track.plugin->on_main_thread(track.plugin); // reads the plugin's own values
		CHECK(same(track.saved()), "%s: every value arrived", w->id.c_str());
		// two in a row, and an edit after them
		track.load(Sessions::state(*w, 0));
		track.load(plugincircuit::encodeState(s));
		CHECK(track.plays(track.bounceOne()));
		track.load(Sessions::state(*w, 0));
		track.edit(kGainDb);
		CHECK(track.plays(track.bounceOne()), "%s: an edit after the state", w->id.c_str());
	}
}
} // namespace

int main(int argc, char **argv) {
	if (argc != 2 && argc != 5) return 2;
	{
		Sessions sessions(argv[1]);
		factory = static_cast<const clap_plugin_factory *>(plugincircuit_entry_get_factory(CLAP_PLUGIN_FACTORY_ID));
		if (argc == 5) {
			restless(sessions, sessions.addFile(argv[2], argv[3]), argv[4], 5);
		} else {
		stopped(sessions);
		restless(sessions, sessions.restless, "fx", 0.1);
		neverSaves(sessions);
		queued(sessions);
		whilePlaying(sessions);
		refused(sessions);
		newer(sessions);
		}
	}
	std::printf(failures ? "%d failure(s)\n" : "PASS\n", failures);
	std::fflush(stdout);
	std::_Exit(failures ? 1 : 0);
}
