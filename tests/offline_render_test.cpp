// A bounce right after a session was opened contains the plugin (docs/BACKLOG.md "Session state and loading"): the first
// block already plays it, whether its package was here or had to be downloaded, and without the main thread's help while
// rendering. In real time nothing waits.
// Usage: plugincircuit-offline-render-test <PluginCircuit.clap> <folder with the test WCLAPs' archives>
#include "OpenSession.h"
#include "Track.h"

#include <memory>

#include "../tools/ClapLoad.h"

namespace {
constexpr double kSlow = 1.5; // the store's delay

struct Case {
	const char *kind;
	const TestWclap &wclap;
	double level;
};

void opened(Sessions &sessions, const Case &c) { // cached, no word of an offline mode (an AU, some DAWs)
	sessions.cache(c.wclap);
	const int requests = sessions.store.requests;
	Track track(c.kind);
	track.load(sessions.state(c.wclap, c.level));
	track.start();
	const auto b = track.bounceOne();
	CHECK(track.plays(b), "%s, cached: first %f peak %f", c.kind, b.first, b.peak);
	CHECK(sessions.store.requests == requests, "the store isn't asked for what is here");

	// a preset the DAW loads while playing: with the plugin already there, and without
	track.load(sessions.state(c.wclap, c.level));
	CHECK(track.plays(track.bounceOne()));
	Track playing(c.kind);
	playing.start();
	CHECK(playing.without(playing.bounceOne()));
	playing.load(sessions.state(c.wclap, c.level));
	const auto next = playing.bounceOne();
	CHECK(playing.plays(next), "%s, loaded while playing: first %f peak %f", c.kind, next.first, next.peak);
}

void downloading(Sessions &sessions, const Case &c) {
	{ // the DAW goes offline while it loads: clap-wrapper's VST3 does so before it activates
		sessions.slow(c.wclap, kSlow);
		Track track(c.kind);
		auto t = TestClock::now();
		track.load(sessions.state(c.wclap, c.level));
		CHECK(secondsSince(t) < kSlow / 2, "opening a session doesn't wait for a download: %.2f s", secondsSince(t));
		track.offline(true);
		track.start();
		const auto b = track.bounceOne();
		CHECK(track.plays(b), "%s, downloaded: first %f peak %f", c.kind, b.first, b.peak);
		CHECK(b.seconds < kSlow / 2, "it was there before the first block: %.2f s", b.seconds);
	}
	{ // opened by an offline renderer
		sessions.slow(c.wclap, kSlow);
		Track track(c.kind);
		track.offline(true);
		track.load(sessions.state(c.wclap, c.level));
		track.start();
		CHECK(track.plays(track.bounceOne()), "%s, opened offline", c.kind);
	}
	{ // the newest state counts, also if it comes while another loads
		sessions.slow(c.wclap, kSlow);
		Track track(c.kind);
		track.load(sessions.state(c.wclap, -60));
		track.load(sessions.state(c.wclap, c.level));
		track.offline(true);
		track.start();
		const auto b = track.bounceOne();
		CHECK(track.synth ? b.peak > 0.01f : track.plays(b), "%s, second state: first %f peak %f", c.kind, b.first, b.peak);
	}
	{ // while another thread renders: its blocks wait
		sessions.slow(c.wclap, kSlow);
		Track track(c.kind);
		track.offline(true);
		track.start();
		std::atomic<bool> loading{false}, stop{false};
		std::atomic<int> late{0}, played{0};
		std::thread renderer([&] {
			while (!stop) {
				const bool during = loading;
				const auto b = track.block();
				if (during) ++(track.plays(b) ? played : late);
			}
		});
		std::thread flag([&] {
			std::this_thread::sleep_for(std::chrono::duration<double>(kSlow / 3));
			loading = true;
		});
		track.load(sessions.state(c.wclap, c.level));
		flag.join();
		track.pump(5, [&] { return played > 3; });
		stop = true;
		renderer.join();
		CHECK(late == 0 && played > 3, "%s, rendering meanwhile: %d blocks without the plugin, %d with it", c.kind, late.load(), played.load());
	}
	{ // ... and the DAW stops its renderer as soon as it is asked for a restart, from within the state load
		sessions.slow(c.wclap, kSlow);
		Track track(c.kind);
		track.offline(true);
		track.start();
		std::atomic<bool> stop{false};
		std::thread renderer([&] {
			while (!stop) track.block();
		});
		track.onRestart = [&] {
			stop = true;
			if (renderer.joinable()) renderer.join();
		};
		const auto t = TestClock::now();
		track.load(sessions.state(c.wclap, c.level));
		CHECK(track.restarts > 0 && secondsSince(t) < kSlow + 5, "%.2f s", secondsSince(t));
		stop = true;
		if (renderer.joinable()) renderer.join();
		CHECK(track.plays(track.bounceOne()));
	}
}

void realtime(Sessions &sessions, const Case &c) { // downloads: the sound goes on without the plugin, then with it
	for (const bool told : {false, true}) {
		sessions.slow(c.wclap, kSlow);
		Track track(c.kind);
		if (told) track.offline(true), track.offline(false);
		const auto t = TestClock::now();
		track.load(sessions.state(c.wclap, c.level));
		track.start();
		std::vector<Block> blocks;
		std::thread([&] {
			for (int i = 0; i < 100; ++i) blocks.push_back(track.block());
		}).join();
		CHECK(secondsSince(t) < kSlow / 2, "%s, real time: 100 blocks took %.2f s", c.kind, secondsSince(t));
		CHECK(std::all_of(blocks.begin(), blocks.end(), [&](const Block &b) { return track.without(b); }), "%s passes through", c.kind);
		CHECK(track.pump(10, [&] { return track.plays(track.bounceOne()); }), "%s arrives while playing", c.kind);
	}
}

void failing(Sessions &sessions, const Case &c) {
	{ // the store doesn't have it
		TestWclap gone = c.wclap;
		gone.id = "studio.plugincircuit.test.gone";
		gone.sha256 = std::string(64, 'a');
		Track track(c.kind);
		const auto t = TestClock::now();
		track.load(sessions.state(gone, c.level));
		track.offline(true);
		track.start();
		const auto b = track.bounceOne();
		CHECK(track.without(b), "%s, missing: first %f peak %f", c.kind, b.first, b.peak);
		CHECK(secondsSince(t) < 5, "a failed load ends the wait: %.2f s", secondsSince(t));
		CHECK(track.savedPlugin() == gone.id, "the session keeps it");
	}
	{ // it's here, but isn't a plugin: the wait in state load ends, too
		TestWclap broken;
		broken.id = "studio.plugincircuit.test.broken";
		broken.archive = {0, 'a', 's', 'm', 1, 0, 0, 0}; // a module with nothing in it
		broken.sha256 = plugincircuit::sha256Hex(broken.archive.data(), broken.archive.size());
		sessions.cache(broken);
		Track track(c.kind);
		const auto t = TestClock::now();
		track.load(sessions.state(broken, c.level));
		CHECK(track.savedPlugin() == broken.id, "the session keeps it");
		track.start();
		CHECK(track.without(track.bounceOne()));
		CHECK(secondsSince(t) < 4, "%.2f s", secondsSince(t));
	}
	{ // too slow: rendered without it, held up once, and it still arrives
		sessions.slow(c.wclap, kSlow);
		setEnv("PLUGINCIRCUIT_RENDER_WAIT_MS", "300");
		Track track(c.kind);
		const auto t = TestClock::now();
		track.load(sessions.state(c.wclap, c.level));
		track.offline(true);
		CHECK(secondsSince(t) > 0.29, "waits as long as it may");
		track.start();
		for (int i = 0; i < 50; ++i) CHECK(track.without(track.bounceOne()));
		CHECK(secondsSince(t) < kSlow - 0.2, "held up once, not by every block: %.2f s", secondsSince(t));
		CHECK(track.pump(10, [&] { return track.plays(track.bounceOne()); }), "%s arrives late", c.kind);
		setEnv("PLUGINCIRCUIT_RENDER_WAIT_MS", "");
	}
}

void compilingLong(Sessions &sessions, const Case &c) { // cached, but not ready within the time a DAW may be held up
	sessions.cache(c.wclap);
	setEnv("PLUGINCIRCUIT_OPEN_WAIT_MS", "0");
	Track track(c.kind), second(c.kind);
	track.load(sessions.state(c.wclap, c.level));
	second.load(sessions.state(c.wclap, c.level));
	track.offline(true);
	second.offline(true);
	track.start();
	second.start();
	CHECK(track.plays(track.bounceOne()) && second.plays(second.bounceOne()), "%s, compiled late", c.kind);
	setEnv("PLUGINCIRCUIT_OPEN_WAIT_MS", "");
}

void latency(Sessions &sessions) { // known when the DAW asks after activating, or announced
	sessions.slow(sessions.latency, kSlow);
	const auto of = [](Track &t) {
		return static_cast<const clap_plugin_latency *>(t.plugin->get_extension(t.plugin, CLAP_EXT_LATENCY))->get(t.plugin);
	};
	const auto state = sessions.state(sessions.latency, 0);
	Track track("fx");
	track.load(state);
	track.offline(true);
	track.start();
	CHECK(of(track) == 128 && track.restarts == 0, "downloaded: %u", of(track));
	Track cached("fx");
	cached.load(state);
	cached.start();
	CHECK(of(cached) == 128 && cached.restarts == 0, "cached: %u", of(cached));
	Track playing("fx");
	playing.start();
	playing.load(state);
	CHECK(of(playing) == 128 && playing.restarts > 0, "while active: %u, %d restarts asked for", of(playing), playing.restarts.load());
}
} // namespace

int main(int argc, char **argv) {
	if (argc != 3) return 2;
	{
		Sessions sessions(argv[2]);
		auto *entry = loadClapEntry(argv[1]);
		if (!entry || !entry->init(argv[1])) return 1;
		factory = static_cast<const clap_plugin_factory *>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
		for (const Case &c : {Case{"synth", sessions.sine, 0}, Case{"fx", sessions.gain, kGainDb}}) {
			const auto run = [&](const char *name, void (*test)(Sessions &, const Case &)) {
				const auto t = TestClock::now();
				const int before = failures;
				test(sessions, c);
				std::printf("%s %s: %s (%.1f s)\n", c.kind, name, failures == before ? "ok" : "FAILED", secondsSince(t));
				std::fflush(stdout);
			};
			run("opened", opened);
			run("downloading", downloading);
			run("realtime", realtime);
			run("failing", failing);
			run("compiling long", compilingLong);
		}
		latency(sessions);
		entry->deinit();
	}
	std::printf(failures ? "%d failure(s)\n" : "PASS\n", failures);
	std::fflush(stdout);
	std::_Exit(failures ? 1 : 0);
}
