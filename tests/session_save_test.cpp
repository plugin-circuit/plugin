// A session saved while its plugin is still loading, or after it couldn't load, holds what the DAW asked for, unchanged
// (docs/BACKLOG.md "Session state and loading").
// Usage: plugincircuit-session-save-test <PluginCircuit.clap> <folder with the test WCLAPs' archives>
#include "OpenSession.h"
#include "Track.h"

#include "../tools/ClapLoad.h"

namespace {
using plugincircuit::HostState;

// a state with everything in it that a load applies or could lose
std::vector<uint8_t> fullState(const TestWclap &w, double level) {
	std::string error;
	auto s = *plugincircuit::decodeState(Sessions::state(w, level), error);
	s.pluginName = "Kept";
	s.vendor = "Tests";
	s.packageId = "test";
	s.moduleSha256 = std::string(64, 'b');
	s.innerParams[7] = 0.25; // one the plugin doesn't have
	s.macros.autoMapped = false;
	s.macros.macros[3].name = "Mine";
	s.macros.macros[3].customName = true;
	s.macros.macros[3].targets.push_back({0, -20, 0, false});
	s.macroValues[3] = 0.75;
	s.innerState = {1, 2, 3, 4, 5};
	s.instance.setMember("keyboardBase", 60.0);
	s.patch.draft = "process = _;";
	return plugincircuit::encodeState(s);
}

HostState decoded(const std::vector<uint8_t> &bytes) {
	std::string error;
	auto s = plugincircuit::decodeState(bytes, error);
	CHECK(s, "%s", error.c_str());
	return s ? *s : HostState{};
}

void sleep(double seconds) { std::this_thread::sleep_for(std::chrono::duration<double>(seconds)); }
bool playsGain(Track &t) { return near(t.bounceOne().first, kGained); }

void whileLoading(Sessions &sessions) {
	const auto state = fullState(sessions.gain, kGainDb);
	{ // fetching, downloading, then loaded but not yet handed to the main thread
		sessions.slow(sessions.gain, 1);
		sessions.store.catalogDelay = 1;
		Track track("fx");
		track.load(state);
		CHECK(track.save() == state, "at once");
		sleep(0.5);
		CHECK(track.save() == state, "fetching");
		sleep(1);
		CHECK(track.save() == state, "downloading");
		sleep(1.5);
		CHECK(track.save() == state, "loaded, but the main thread hasn't run");
		sessions.store.catalogDelay = 0;
		track.start();
		CHECK(track.pump(10, [&] { return playsGain(track); }), "it still arrives");
		const auto after = decoded(track.save());
		CHECK(after.pluginId == sessions.gain.id && near(float(after.innerParams.at(0)), float(kGainDb)));
	}
	{ // compiling
		sessions.cache(sessions.gain);
		setEnv("PLUGINCIRCUIT_OPEN_WAIT_MS", "0");
		Track track("fx");
		track.load(state);
		CHECK(track.save() == state, "compiling");
		setEnv("PLUGINCIRCUIT_OPEN_WAIT_MS", "");
	}
	{ // handed over by another thread (an AU), while the main thread is busy: it isn't even loading yet
		sessions.cache(sessions.gain);
		setEnv("PLUGINCIRCUIT_OPEN_WAIT_MS", "0");
		Track track("fx");
		std::vector<uint8_t> saved;
		std::thread([&] {
			track.load(state);
			saved = track.save();
		}).join();
		CHECK(saved == state && track.save() == state, "handed over");
		track.start();
		CHECK(track.pump(10, [&] { return playsGain(track); }));
		// and saved there all the time while the main thread loads and swaps
		std::atomic<bool> done{false};
		std::atomic<int> lost{0};
		std::thread saver([&] {
			while (!done) lost += track.savedPlugin().empty();
		});
		for (int i = 0; i < 6; ++i) {
			track.load(fullState(i % 2 ? sessions.gain : sessions.sine, kGainDb));
			track.pump(0.2, [] { return false; });
		}
		done = true;
		saver.join();
		CHECK(lost == 0, "%d sessions without a plugin", lost.load());
		setEnv("PLUGINCIRCUIT_OPEN_WAIT_MS", "");
	}
	{ // saved, closed, opened: the same as if it had never been closed
		sessions.slow(sessions.gain, 1);
		std::vector<uint8_t> saved;
		{
			Track track("fx");
			track.load(state);
			saved = track.save();
		}
		Track again("fx");
		again.offline(true);
		again.load(saved);
		again.start();
		CHECK(playsGain(again));
	}
}

void secondState(Sessions &sessions) {
	const auto first = fullState(sessions.sine, -60), second = fullState(sessions.gain, kGainDb);
	HostState nothing;
	const auto empty = plugincircuit::encodeState(nothing);
	{ // another plugin: the newest counts, during both loads
		sessions.slow(sessions.sine, 1);
		sessions.slow(sessions.gain, 1);
		Track track("fx");
		track.load(first);
		sleep(0.3);
		track.load(second);
		CHECK(track.save() == second, "queued behind the first");
		track.start();
		bool kept = true;
		CHECK(track.pump(10, [&] { return playsGain(track) || !(kept = kept && track.save() == second); }) && kept, "and until it plays");
	}
	{ // a session without a plugin: the one that was loading doesn't turn up later
		sessions.slow(sessions.gain, 1);
		Track track("fx");
		track.load(second);
		track.load(empty);
		CHECK(track.savedPlugin().empty());
		track.start();
		CHECK(!track.pump(3, [&] { return !track.without(track.bounceOne()); }), "a replaced state's plugin arrived");
		CHECK(track.savedPlugin().empty());
	}
	{ // back to the plugin that plays (undo), while another loads
		sessions.cache(sessions.gain);
		sessions.slow(sessions.sine, 1);
		Track track("fx");
		track.load(Sessions::state(sessions.gain, kGainDb));
		track.start();
		CHECK(playsGain(track));
		auto playing = track.save();
		track.load(first);
		CHECK(track.save() == first, "what is asked for, not what still plays");
		track.load(playing);
		CHECK(track.savedPlugin() == sessions.gain.id);
		CHECK(!track.pump(3, [&] { return !playsGain(track); }), "it goes on playing");
		CHECK(track.savedPlugin() == sessions.gain.id);
		// and an offline render isn't held up by a load nobody wants
		sessions.slow(sessions.sine, 3);
		track.load(first);
		track.load(playing);
		const auto t = TestClock::now();
		track.offline(true);
		CHECK(playsGain(track) && secondsSince(t) < 1, "%.2f s", secondsSince(t));
	}
}

void failedLoad(Sessions &sessions) {
	TestWclap gone = sessions.gain;
	gone.id = "studio.plugincircuit.test.gone";
	gone.sha256 = std::string(64, 'a');
	const auto state = fullState(gone, kGainDb);
	{
		Track track("fx");
		track.load(state);
		CHECK(track.save() == state);
		track.pump(1.5, [] { return false; });
		CHECK(track.save() == state, "after it failed");
	}
	{ // into a track where another plugin plays: the session's counts
		sessions.cache(sessions.gain);
		Track track("fx");
		track.load(Sessions::state(sessions.gain, kGainDb));
		track.start();
		CHECK(playsGain(track));
		track.load(state);
		CHECK(track.pump(5, [&] { return track.without(track.bounceOne()); }), "the replaced plugin is gone");
		CHECK(track.save() == state);
		track.load(Sessions::state(sessions.gain, kGainDb));
		CHECK(playsGain(track) && track.savedPlugin() == sessions.gain.id, "the next state works");
	}
	{ // here, but not a plugin; and the store is away
		TestWclap broken;
		broken.id = "studio.plugincircuit.test.broken";
		broken.archive = {0, 'a', 's', 'm', 1, 0, 0, 0};
		broken.sha256 = plugincircuit::sha256Hex(broken.archive.data(), broken.archive.size());
		sessions.cache(broken);
		Track track("fx");
		const auto bad = fullState(broken, 0);
		track.load(bad);
		CHECK(track.save() == bad);
		const std::string api = std::getenv("PLUGINCIRCUIT_API");
		sessions.slow(sessions.gain, 0);
		setEnv("PLUGINCIRCUIT_API", "http://127.0.0.1:9");
		const auto away = fullState(sessions.gain, kGainDb);
		track.load(away);
		track.pump(1.5, [] { return false; });
		CHECK(track.save() == away, "offline");
		setEnv("PLUGINCIRCUIT_API", api.c_str());
	}
	{ // a state we can't read changes nothing
		sessions.slow(sessions.gain, 1);
		Track track("fx");
		const auto good = fullState(sessions.gain, kGainDb);
		track.load(good);
		CHECK(!track.tryLoad({'n', 'o'}));
		CHECK(track.save() == good);
	}
}

// what a session saved while a plugin just chosen was loading looks like: only its name
void onlyChosen(Sessions &sessions) {
	sessions.cache(sessions.gain);
	HostState s;
	s.pluginId = sessions.gain.id;
	s.packageSha256 = sessions.gain.sha256;
	CHECK(s.fresh() && !decoded(fullState(sessions.gain, 0)).fresh());
	Track track("fx");
	track.load(plugincircuit::encodeState(s));
	const auto loaded = decoded(track.save());
	CHECK(loaded.pluginId == s.pluginId && !loaded.macros.macros[0].targets.empty(), "its parameters are on the macros");
}

// a plugin that stops can't save any more: the session keeps the last state it had from it, or the one it came with
void stopped(Sessions &sessions) {
	sessions.cache(sessions.events);
	std::vector<uint8_t> saved;
	{
		Track track("synth");
		track.load(Sessions::state(sessions.events, -10));
		track.start();
		saved = track.save();
		const auto before = decoded(saved);
		CHECK(!before.innerState.empty() && near(float(before.innerParams.at(0)), -10));
		track.bounceOne(62); // stops
		track.pump(0.2, [] { return false; });
		const auto after = decoded(track.save());
		CHECK(after.innerState == before.innerState && after.innerParams == before.innerParams, "%zu bytes were %zu", after.innerState.size(), before.innerState.size());
	}
	Track track("synth");
	track.load(saved);
	track.start();
	track.bounceOne(62);
	CHECK(track.save() == saved, "not saved in between");
	track.load(saved);
	CHECK(track.pump(5, [&] { return track.bounceOne().peak > 0.001f; }), "the DAW sets the state again (undo): it runs again");
}

// a plugin that doesn't take the session's settings doesn't replace them by its own
void refused(Sessions &sessions) {
	sessions.cache(sessions.broken);
	auto s = decoded(fullState(sessions.broken, -10));
	s.innerParams.erase(7);
	const auto state = plugincircuit::encodeState(s);
	Track track("fx");
	track.load(state);
	track.start();
	CHECK(!track.without(track.bounceOne()), "it runs");
	CHECK(track.save() == state);
}

// saved by a later version of ours: given back as it came
void newer(Sessions &sessions) {
	sessions.cache(sessions.gain);
	auto state = fullState(sessions.gain, kGainDb);
	state[4] = 99;
	state.insert(state.end(), {7, 7, 7});
	Track track("fx");
	const auto playing = Sessions::state(sessions.gain, kGainDb);
	track.load(playing);
	track.start();
	CHECK(track.tryLoad(state) && track.save() == state);
	track.pump(0.2, [] { return false; });
	CHECK(track.save() == state && track.without(track.bounceOne()), "nor does the plugin before it stay");
	track.load(playing);
	CHECK(playsGain(track) && track.savedPlugin() == sessions.gain.id);
	std::thread([&] { track.load(state); }).join();
	CHECK(track.save() == state, "from another thread");
	CHECK(!track.tryLoad({'P', 'L', 'C', 'I', 99, 0, 0, 0}), "a piece of one");
}
} // namespace

int main(int argc, char **argv) {
	if (argc != 3) return 2;
	{
		Sessions sessions(argv[2]);
		auto *entry = loadClapEntry(argv[1]);
		if (!entry || !entry->init(argv[1])) return 1;
		factory = static_cast<const clap_plugin_factory *>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
		whileLoading(sessions);
		secondState(sessions);
		failedLoad(sessions);
		onlyChosen(sessions);
		stopped(sessions);
		refused(sessions);
		newer(sessions);
		entry->deinit();
	}
	std::printf(failures ? "%d failure(s)\n" : "PASS\n", failures);
	std::fflush(stdout);
	std::_Exit(failures ? 1 : 0);
}
