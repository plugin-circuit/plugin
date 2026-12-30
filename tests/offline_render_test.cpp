// A bounce right after a session was opened contains the plugin (docs/BACKLOG.md "Session state and loading"): the first
// block already plays it, whether its package was here or had to be downloaded, and without the main thread's help while
// rendering. In real time nothing waits.
// Usage: plugincircuit-offline-render-test <PluginCircuit.clap> <folder with the test WCLAPs' archives>
#include "OpenSession.h"
#include "core/PackageCache.h"
#include "plugin/LoadWait.h"

#include <clap/clap.h>

#include <array>
#include <cstring>
#include <functional>
#include <memory>

#include "../tools/ClapLoad.h"

namespace {
constexpr uint32_t kFrames = 256;
constexpr double kSlow = 1.5; // the store's delay

const clap_plugin_factory *factory = nullptr;

struct Block {
	float first = 0, peak = 0;
	double seconds = 0;
};

// one instance of ours in a DAW
struct Track {
	const clap_plugin *plugin;
	const clap_plugin_state *state;
	const clap_plugin_render *render;
	std::atomic<bool> callback{false};
	std::atomic<int> restarts{0};
	clap_host host{CLAP_VERSION_INIT, this, "offline-render-test", "plugincircuit", "", "0",
	               [](const clap_host *, const char *id) -> const void * {
		               static constexpr clap_host_latency latency{[](const clap_host *) {}};
		               return std::strcmp(id, CLAP_EXT_LATENCY) ? nullptr : &latency;
	               },
	               [](const clap_host *h) {
		               auto *t = static_cast<Track *>(h->host_data);
		               ++t->restarts;
		               if (t->onRestart) t->onRestart();
	               },
	               [](const clap_host *) {},
	               [](const clap_host *h) { static_cast<Track *>(h->host_data)->callback = true; }};
	std::function<void()> onRestart;
	bool active = false, synth;

	explicit Track(const char *kind) : synth(!std::strcmp(kind, "synth")) {
		plugin = factory->create_plugin(factory, &host, (std::string("studio.plugincircuit.host.") + kind).c_str());
		plugin->init(plugin);
		state = static_cast<const clap_plugin_state *>(plugin->get_extension(plugin, CLAP_EXT_STATE));
		render = static_cast<const clap_plugin_render *>(plugin->get_extension(plugin, CLAP_EXT_RENDER));
	}
	~Track() {
		stop();
		plugin->destroy(plugin);
	}
	void load(const std::vector<uint8_t> &bytes) {
		struct Cursor {
			const std::vector<uint8_t> &bytes;
			size_t at = 0;
		} cursor{bytes};
		clap_istream in{&cursor, [](const clap_istream *s, void *to, uint64_t n) -> int64_t {
			                auto *c = static_cast<Cursor *>(s->ctx);
			                const size_t k = std::min<size_t>(size_t(n), c->bytes.size() - c->at);
			                std::memcpy(to, c->bytes.data() + c->at, k);
			                c->at += k;
			                return int64_t(k);
		                }};
		CHECK(state->load(plugin, &in));
	}
	template <typename T> const T *extension(const char *id) const { return static_cast<const T *>(plugin->get_extension(plugin, id)); }
	uint32_t latency() const { return extension<clap_plugin_latency>(CLAP_EXT_LATENCY)->get(plugin); }
	std::string savedPlugin() {
		std::vector<uint8_t> bytes;
		clap_ostream out{&bytes, [](const clap_ostream *s, const void *from, uint64_t n) -> int64_t {
			                 auto *b = static_cast<const uint8_t *>(from);
			                 static_cast<std::vector<uint8_t> *>(s->ctx)->insert(static_cast<std::vector<uint8_t> *>(s->ctx)->end(), b, b + n);
			                 return int64_t(n);
		                 }};
		std::string error;
		if (!state->save(plugin, &out)) return {};
		const auto s = plugincircuit::decodeState(bytes, error);
		return s ? s->pluginId : std::string();
	}
	void offline(bool on) {
		CHECK(render, "no clap.render");
		if (render) CHECK(render->set(plugin, on ? CLAP_RENDER_OFFLINE : CLAP_RENDER_REALTIME));
	}
	void start() {
		CHECK(plugin->activate(plugin, 48000, 1, kFrames));
		std::thread([this] { CHECK(plugin->start_processing(plugin)); }).join();
		active = true;
	}
	void stop() {
		if (!active) return;
		std::thread([this] { plugin->stop_processing(plugin); }).join();
		plugin->deactivate(plugin);
		active = false;
	}
	bool pump(double seconds, const std::function<bool()> &until) { // the main thread's loop
		for (const auto t = TestClock::now(); secondsSince(t) < seconds;) {
			if (callback.exchange(false)) plugin->on_main_thread(plugin);
			if (until()) return true;
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
		return false;
	}
	// one block on the calling thread, with a note-on at its start for a synth
	Block block() {
		std::array<std::array<float, kFrames>, 2> in, out;
		for (auto &c : in) c.fill(kInput);
		for (auto &c : out) c.fill(9);
		float *ins[] = {in[0].data(), in[1].data()}, *outs[] = {out[0].data(), out[1].data()};
		clap_audio_buffer input{ins, nullptr, 2, 0, 0}, output{outs, nullptr, 2, 0, 0};
		clap_event_note note{{sizeof(note), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_NOTE_ON, 0}, -1, 0, 0, 69, 1};
		clap_input_events events{synth ? &note : nullptr, [](const clap_input_events *l) { return l->ctx ? 1u : 0u; },
		                         [](const clap_input_events *l, uint32_t) { return static_cast<const clap_event_header *>(l->ctx); }};
		clap_output_events sink{nullptr, [](const clap_output_events *, const clap_event_header *) { return true; }};
		clap_process p{};
		p.frames_count = kFrames;
		p.audio_inputs = &input;
		p.audio_inputs_count = synth ? 0 : 1;
		p.audio_outputs = &output;
		p.audio_outputs_count = 1;
		p.in_events = &events;
		p.out_events = &sink;
		const auto t = TestClock::now();
		plugin->process(plugin, &p);
		Block b;
		b.seconds = secondsSince(t);
		b.first = out[0][0];
		for (auto &c : out)
			for (float s : c) b.peak = std::max(b.peak, std::fabs(s));
		return b;
	}
	// The DAW's main thread does nothing but wait for the renderer
	Block bounceOne() {
		Block b;
		std::thread([&] { b = block(); }).join();
		return b;
	}
	bool plays(const Block &b) const { return synth ? b.peak > 0.001f && b.peak < 1 : near(b.first, kGained); }
	bool without(const Block &b) const { return b.peak == (synth ? 0.0f : kInput); }
};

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

void slowOnce(Sessions &sessions, const Case &c) { // a load that took too long holds nobody up, and doesn't stop the others' wait
	sessions.cache(c.wclap);
	setEnv("PLUGINCIRCUIT_OPEN_WAIT_MS", "0");
	Track idle(c.kind); // the DAW never activates it, nor calls it again
	idle.load(sessions.state(c.wclap, c.level));
	setEnv("PLUGINCIRCUIT_OPEN_WAIT_MS", "");
	std::this_thread::sleep_for(std::chrono::seconds(2));
	Track track(c.kind);
	track.load(sessions.state(c.wclap, c.level));
	track.start();
	CHECK(track.plays(track.bounceOne()), "%s, after another one's slow load", c.kind);
}

void newest(Sessions &sessions, const Case &c) { // the newest state wins, whatever it needs and whatever still loads
	const auto wanted = sessions.state(c.wclap, c.level), other = sessions.state(sessions.latency, 0);
	sessions.cache(c.wclap);
	{ // it is here
		sessions.slow(sessions.latency, kSlow);
		Track track(c.kind), next(c.kind);
		const auto t = TestClock::now();
		track.load(other);
		track.load(wanted);
		CHECK(secondsSince(t) < kSlow / 2, "%s waits for its own load: %.2f s", c.kind, secondsSince(t));
		track.start();
		CHECK(track.plays(track.bounceOne()), "%s, cached, while another plugin downloads", c.kind);
		next.load(wanted);
		next.start();
		CHECK(next.plays(next.bounceOne()), "%s, the next track", c.kind);
		track.pump(kSlow + 1, [] { return false; });
		CHECK(track.plays(track.bounceOne()) && track.savedPlugin() == c.wclap.id, "%s stays", c.kind);
	}
	for (const bool empty : {false, true}) { // it is playing already, or there is none
		sessions.slow(sessions.latency, kSlow);
		Track track(c.kind);
		track.load(wanted);
		track.start();
		track.load(other);
		track.load(empty ? plugincircuit::encodeState({}) : wanted);
		track.pump(kSlow + 1, [] { return false; });
		const auto b = track.bounceOne();
		CHECK(empty ? track.without(b) : track.plays(b), "%s, %s: first %f peak %f", c.kind, empty ? "empty" : "back again", b.first, b.peak);
		CHECK(track.savedPlugin() == (empty ? "" : c.wclap.id), "%s", track.savedPlugin().c_str());
	}
}

void hanging(Sessions &sessions, const Case &c) { // one wait for all tracks, not one for each
	sessions.slow(c.wclap, 3);
	setEnv("PLUGINCIRCUIT_RENDER_WAIT_MS", "500");
	{
		std::vector<std::unique_ptr<Track>> tracks;
		for (int i = 0; i < 5; ++i) tracks.push_back(std::make_unique<Track>(c.kind));
		for (auto &t : tracks) t->load(sessions.state(c.wclap, c.level));
		const auto t = TestClock::now();
		for (auto &track : tracks) track->offline(true), track->start();
		CHECK(secondsSince(t) > 0.45 && secondsSince(t) < 0.95, "%s: %.2f s", c.kind, secondsSince(t));
		setEnv("PLUGINCIRCUIT_RENDER_WAIT_MS", "");
		std::this_thread::sleep_for(std::chrono::milliseconds(3500));
		for (auto &track : tracks) { // it came: the next bounce has it
			track->offline(true);
			CHECK(track->plays(track->bounceOne()), "%s, the next bounce", c.kind);
		}
	}
	setEnv("PLUGINCIRCUIT_RENDER_WAIT_MS", "");
}

void together(Sessions &sessions, const Case &c) { // the same package for several tracks at once
	sessions.slow(c.wclap, 0.5);
	Track one(c.kind), two(c.kind);
	for (auto *t : {&one, &two}) t->load(sessions.state(c.wclap, c.level));
	for (auto *t : {&one, &two}) t->offline(true), t->start();
	CHECK(one.plays(one.bounceOne()) && two.plays(two.bounceOne()), "%s, the same download twice", c.kind);
}

// A DAW that sets up and renders on a thread of its own while its main thread waits for that one, or saves
void elsewhere(Sessions &sessions, const Case &c) {
	sessions.cache(c.wclap);
	const auto state = sessions.state(c.wclap, c.level);
	for (const bool offline : {false, true}) {
		Track track(c.kind);
		int dry = 0;
		const auto t = TestClock::now();
		std::thread([&] {
			track.load(state);
			track.offline(offline);
			track.start();
			for (int i = 0; i < 50; ++i)
				if (!track.plays(track.block())) ++dry;
		}).join();
		CHECK(dry == 0 && secondsSince(t) < 2, "%s: %d of 50 blocks without it, %.2f s", c.kind, dry, secondsSince(t));
		CHECK(track.savedPlugin() == c.wclap.id, "%s: the main thread saves '%s'", c.kind, track.savedPlugin().c_str());
	}
	Track busy(c.kind);
	busy.plugin->on_main_thread(busy.plugin); // so that the other thread counts on it
	std::thread other([&] { busy.load(state); });
	std::this_thread::sleep_for(std::chrono::milliseconds(60));
	const auto saved = busy.savedPlugin();
	other.join();
	CHECK(saved == c.wclap.id, "%s: saved while it was handed over: '%s'", c.kind, saved.c_str());
}

void cachedAfterVain(Sessions &sessions, const Case &c) { // a download that hangs doesn't keep a cached plugin out of the bounce
	sessions.cache(c.wclap);
	sessions.slow(sessions.latency, 1.5);
	setEnv("PLUGINCIRCUIT_RENDER_WAIT_MS", "300");
	{
		Track hangs(c.kind), cached(c.kind);
		hangs.load(sessions.state(sessions.latency, 0));
		hangs.offline(true);
		cached.offline(true);
		cached.load(sessions.state(c.wclap, c.level));
		cached.start();
		CHECK(cached.plays(cached.bounceOne()), "%s, cached, after a wait in vain", c.kind);
	}
	setEnv("PLUGINCIRCUIT_RENDER_WAIT_MS", "");
	{ // removing a track whose download is silent
		sessions.slow(sessions.latency, 4);
		auto silent = std::make_unique<Track>(c.kind);
		silent->load(sessions.state(sessions.latency, 0));
		std::this_thread::sleep_for(std::chrono::milliseconds(1700)); // the store has answered the download before by then
		const auto t = TestClock::now();
		silent.reset();
		CHECK(secondsSince(t) < 1, "%s: removed after %.2f s", c.kind, secondsSince(t));
	}
	sessions.store.delay = 0;
	std::this_thread::sleep_for(std::chrono::seconds(4));
}

// A module without a plugin that takes a while to compile
TestWclap heavy() {
	std::vector<uint8_t> m{0, 'a', 's', 'm', 1, 0, 0, 0, 1, 6, 1, 0x60, 1, 0x7f, 1, 0x7f}; // one type: i32 -> i32
	const auto number = [](std::vector<uint8_t> &to, uint32_t n) {
		do {
			to.push_back(uint8_t((n & 0x7f) | (n > 0x7f ? 0x80 : 0)));
			n >>= 7;
		} while (n);
	};
	const auto section = [&](uint8_t id, const std::vector<uint8_t> &bytes) {
		m.push_back(id);
		number(m, uint32_t(bytes.size()));
		m.insert(m.end(), bytes.begin(), bytes.end());
	};
	constexpr uint32_t kFunctions = 1000;
	std::vector<uint8_t> functions, code;
	number(functions, kFunctions);
	number(code, kFunctions);
	for (uint32_t f = 0; f < kFunctions; ++f) {
		number(functions, 0);
		std::vector<uint8_t> body{0, 0x20, 0};
		for (uint32_t i = 0; i < 400; ++i) {
			const std::vector<uint8_t> step{0x20, 0, 0x6c, 0x22, 0, 0x41, uint8_t((f + i) & 0x3f), 0x73}; // x = x * local; ^ constant
			body.insert(body.end(), step.begin(), step.end());
		}
		body.push_back(0x0b);
		number(code, uint32_t(body.size()));
		code.insert(code.end(), body.begin(), body.end());
	}
	section(3, functions);
	section(10, code);
	TestWclap w;
	w.id = "studio.plugincircuit.test.heavy";
	w.sha256 = plugincircuit::sha256Hex(m.data(), m.size());
	w.archive = std::move(m);
	return w;
}

void compilingElsewhere(Sessions &sessions) { // one track's compile holds up only that track
	const auto slow = heavy();
	for (const auto *w : std::initializer_list<const TestWclap *>{&slow, &sessions.gain, &sessions.latency}) sessions.cache(*w);
	Track plays("fx");
	plays.load(sessions.state(sessions.gain, kGainDb));
	setEnv("PLUGINCIRCUIT_OPEN_WAIT_MS", "0");
	auto compiles = std::make_unique<Track>("fx"), queues = std::make_unique<Track>("fx");
	const auto t = TestClock::now();
	compiles->load(sessions.state(slow, 0));
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	queues->load(sessions.state(sessions.latency, 0));
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	const auto began = TestClock::now();
	queues.reset();
	const double removed = secondsSince(began);
	plays.load(plugincircuit::encodeState({}));
	plays.plugin->on_main_thread(plays.plugin);
	const double unloaded = secondsSince(began) - removed;
	compiles.reset(); // waits for the compile
	const double compiled = secondsSince(t);
	setEnv("PLUGINCIRCUIT_OPEN_WAIT_MS", "");
	std::printf("a compile of %.2f s: %.3f s to remove a track that queues, %.3f s to unload a plugin\n", compiled, removed, unloaded);
	CHECK(removed < 0.4 && unloaded < 0.4);
}

void suspended(Sessions &sessions) { // another process holds the download, and does nothing
	sessions.slow(sessions.gain, 0);
	setEnv("PLUGINCIRCUIT_DOWNLOAD_WAIT_MS", "300");
	const auto downloads = plugincircuit::Paths::packages() / ".downloads";
	plugincircuit::fs::create_directories(downloads);
	{
		const plugincircuit::PackageCache::Downloading other(sessions.gain.sha256, [] { return true; });
		std::string error;
		const auto t = TestClock::now();
		const auto giveUp = [&](uint64_t, uint64_t) { return secondsSince(t) < 5; };
		CHECK(!plugincircuit::Catalog::ensurePackage(sessions.gain.sha256, giveUp, error).empty(), "%s", error.c_str());
	}
	setEnv("PLUGINCIRCUIT_DOWNLOAD_WAIT_MS", "");
	for (const auto &f : plugincircuit::fs::directory_iterator(downloads))
		CHECK(f.path().filename().string().find(sessions.gain.sha256) != 0 || f.path().extension() == ".lock", "left over: %s", f.path().string().c_str());
}

void leftovers(Sessions &sessions) { // of downloads on one's own: a killed process's goes, one still being written stays
	sessions.slow(sessions.gain, 0);
	const auto downloads = plugincircuit::Paths::packages() / ".downloads";
	const auto dead = sessions.gain.sha256 + ".part.1", alive = sessions.gain.sha256 + ".part.2";
	{
		const plugincircuit::PackageCache::Downloading writing(alive, [] { return false; });
		CHECK(writing.held());
		for (const auto &name : {dead, alive}) std::ofstream(downloads / name) << "x";
		std::ofstream(downloads / (dead + ".lock"));
		std::string error;
		CHECK(!plugincircuit::Catalog::ensurePackage(sessions.gain.sha256, {}, error).empty(), "%s", error.c_str());
		CHECK(!plugincircuit::fs::exists(downloads / dead) && !plugincircuit::fs::exists(downloads / (dead + ".lock")));
		CHECK(plugincircuit::fs::exists(downloads / alive) && writing.held());
	}
	for (const auto *end : {"", ".lock"}) plugincircuit::fs::remove(downloads / (alive + end));
}

// The main thread's calls while another thread saves (its stream takes a while) or waits for a load
void meanwhile(Sessions &sessions) {
	for (const auto *w : {&sessions.gain, &sessions.latency}) sessions.cache(*w);
	const auto gain = sessions.state(sessions.gain, kGainDb), late = sessions.state(sessions.latency, 0);
	const auto whileSaving = [](Track &t, const std::function<void()> &then) {
		std::atomic<bool> writing{false};
		clap_ostream out{&writing, [](const clap_ostream *s, const void *, uint64_t n) -> int64_t {
			                 *static_cast<std::atomic<bool> *>(s->ctx) = true;
			                 std::this_thread::sleep_for(std::chrono::milliseconds(200));
			                 return int64_t(n);
		                 }};
		std::thread saver([&] { t.state->save(t.plugin, &out); });
		while (!writing) std::this_thread::yield();
		then();
		saver.join();
	};
	{
		Track track("fx");
		track.load(late);
		track.start();
		whileSaving(track, [&] { CHECK(track.latency() == 128, "while another thread saves: %u", track.latency()); });
	}
	{ // a DAW that asks as soon as it's told, and no more
		int stale = 0;
		for (int i = 0; i < 60; ++i) {
			Track track("fx");
			track.load(gain);
			track.start();
			std::atomic<int> told{0};
			track.onRestart = [&] { ++told; };
			std::thread worker([&] { track.load(late); });
			while (!told) std::this_thread::yield();
			if (track.latency() != 128) ++stale;
			worker.join();
			track.onRestart = nullptr;
		}
		CHECK(stale == 0, "an old latency after the restart request: %d of 60", stale);
	}
	{ // a value that comes meanwhile isn't lost
		std::string error;
		auto mapped = *plugincircuit::decodeState(gain, error);
		mapped.macros.macros[0].targets = {{0, -60, 0, false}}; // the gain in dB
		mapped.macroValues[0] = (kGainDb + 60) / 60;
		Track track("fx");
		track.load(plugincircuit::encodeState(mapped));
		track.start();
		CHECK(track.plays(track.bounceOne()));
		const auto *params = track.extension<clap_plugin_params>(CLAP_EXT_PARAMS);
		whileSaving(track, [&] {
			clap_event_param_value value{{sizeof(value), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0}, 0, nullptr, -1, -1, -1, -1, 0.25};
			clap_input_events in{&value, [](const clap_input_events *) { return 1u; },
			                     [](const clap_input_events *l, uint32_t) { return static_cast<const clap_event_header *>(l->ctx); }};
			clap_output_events out{nullptr, [](const clap_output_events *, const clap_event_header *) { return true; }};
			params->flush(track.plugin, &in, &out);
		});
		const auto b = track.bounceOne();
		double now = -1;
		params->get_value(track.plugin, 0, &now);
		CHECK(near(float(now), 0.25f) && !near(b.first, kGained), "flushed while another thread saves: %f, plays %f", now, b.first);
	}
	{ // a DAW whose restart request waits for its main thread, which calls us
		Track track("fx");
		track.load(gain);
		track.start();
		std::atomic<bool> asked{false}, saved{false}, gaveUp{false};
		track.onRestart = [&] {
			asked = true;
			for (const auto t = TestClock::now(); !saved && !gaveUp; std::this_thread::yield()) gaveUp = secondsSince(t) > 3;
		};
		std::thread worker([&] { track.load(late); });
		while (!asked) std::this_thread::yield();
		track.savedPlugin();
		saved = true;
		worker.join();
		track.onRestart = nullptr;
		CHECK(!gaveUp, "the main thread's save waits for the restart request");
	}
	{
		sessions.slow(sessions.latency, kSlow);
		Track track("fx");
		track.offline(true);
		std::thread worker([&] { track.load(late); });
		std::this_thread::sleep_for(std::chrono::milliseconds(600));
		const auto *params = track.extension<clap_plugin_params>(CLAP_EXT_PARAMS);
		clap_param_info info;
		char text[64];
		const auto t = TestClock::now();
		CHECK(params->get_info(track.plugin, 0, &info) && params->value_to_text(track.plugin, 0, 0.5, text, sizeof(text)));
		CHECK(secondsSince(t) < 0.3, "a parameter's info and text took %.2f s", secondsSince(t));
		worker.join();
	}
}

// The DAW creates us on a thread that then ends; the system gives its id to another one
void creators(Sessions &sessions) {
	int dry = 0, same = 0;
	for (int i = 0; i < 5; ++i) {
		sessions.slow(sessions.gain, 0.7);
		std::unique_ptr<Track> track;
		std::thread::id creator;
		std::thread([&] {
			creator = std::this_thread::get_id();
			track = std::make_unique<Track>("fx");
		}).join();
		CHECK(track->plugin->activate(track->plugin, 48000, 1, kFrames));
		track->offline(true);
		std::atomic<bool> go{false};
		std::thread renderer([&] {
			same += std::this_thread::get_id() == creator;
			track->plugin->start_processing(track->plugin);
			while (!go) std::this_thread::yield();
			std::this_thread::sleep_for(std::chrono::milliseconds(300));
			for (int k = 0; k < 20; ++k) dry += track->without(track->block());
			track->plugin->stop_processing(track->plugin);
		});
		go = true;
		track->load(sessions.state(sessions.gain, kGainDb));
		renderer.join();
		track->plugin->deactivate(track->plugin);
	}
	CHECK(dry == 0, "%d of 100 blocks without the plugin; %d of 5 renderers had the creator's id", dry, same);
	std::fflush(stdout);
#if defined(__APPLE__) // our editor is open (never shown): only the main thread may touch it, also if another one created us
	sessions.cache(sessions.gain);
	std::unique_ptr<Track> track;
	std::atomic<int> step{0};
	std::thread creator([&] {
		track = std::make_unique<Track>("fx");
		step = 1;
		while (step < 2) std::this_thread::yield();
		track->load(sessions.state(sessions.gain, kGainDb));
		step = 3;
	});
	while (step < 1) std::this_thread::yield();
	const auto *gui = track->extension<clap_plugin_gui>(CLAP_EXT_GUI);
	CHECK(gui->create(track->plugin, CLAP_WINDOW_API_COCOA, false));
	step = 2;
	CHECK(track->pump(10, [&] { return step == 3; }), "the creator's state load returns");
	creator.join();
	track->plugin->on_main_thread(track->plugin);
	CHECK(track->savedPlugin() == sessions.gain.id, "'%s'", track->savedPlugin().c_str());
	gui->destroy(track->plugin);
#endif
}

#if !defined(_WIN32)
void processes(Sessions &sessions, const std::string &self) { // ... and in several DAWs
	for (int round = 0; round < 3; ++round) {
		sessions.slow(sessions.gain, 0.5);
		std::array<int, 3> results{};
		std::vector<std::thread> daws;
		for (auto &r : results) daws.emplace_back([&] { r = std::system(("'" + self + "' --fetch " + sessions.gain.sha256).c_str()); });
		for (auto &d : daws) d.join();
		CHECK(std::all_of(results.begin(), results.end(), [](int r) { return r == 0; }), "%d %d %d", results[0], results[1], results[2]);
	}
}
#endif

void swapping(Sessions &sessions) { // other plugins' presets while the DAW renders: each block has one of the plugins
	sessions.cache(sessions.gain);
	sessions.cache(sessions.latency);
	Track track("fx");
	track.offline(true);
	track.load(sessions.state(sessions.gain, kGainDb));
	track.start();
	std::atomic<bool> stop{false};
	std::atomic<int> dry{0}, blocks{0};
	std::thread renderer([&] {
		while (!stop) {
			if (track.without(track.block())) ++dry;
			++blocks;
		}
	});
	for (int i = 0; i < 100; ++i) {
		track.load(i % 2 ? sessions.state(sessions.gain, kGainDb) : sessions.state(sessions.latency, kGainDb));
		for (int k = 0; k < 5; ++k) {
			track.plugin->on_main_thread(track.plugin);
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
	}
	stop = true;
	renderer.join();
	CHECK(dry == 0, "%d of %d blocks without a plugin", dry.load(), blocks.load());
}

void restarts() { // asked for on another thread at the moment we are ready again: not lost
	plugincircuit::HeldCall call;
	int lost = 0;
	std::atomic<int> round{0}, answered{0}, sent{0};
	constexpr int kRounds = 200000;
	std::thread plugin([&] {
		for (int i = 1; i <= kRounds; ++i) {
			while (round < i) {}
			if (call.ask()) ++sent;
			answered = i;
		}
	});
	for (int i = 1; i <= kRounds; ++i) {
		sent = 0;
		call.hold();
		round = i;
		for (volatile int k = 0; k < i % 64; k = k + 1) {}
		if (call.release()) ++sent;
		while (answered < i) {}
		if (sent != 1) ++lost;
	}
	plugin.join();
	CHECK(lost == 0, "%d of %d", lost, kRounds);
}

void latency(Sessions &sessions) { // known when the DAW asks after activating, or announced
	sessions.slow(sessions.latency, kSlow);
	const auto state = sessions.state(sessions.latency, 0);
	Track track("fx");
	track.load(state);
	track.offline(true);
	track.start();
	CHECK(track.latency() == 128 && track.restarts == 0, "downloaded: %u", track.latency());
	Track cached("fx");
	cached.load(state);
	cached.start();
	CHECK(cached.latency() == 128 && cached.restarts == 0, "cached: %u", cached.latency());
	Track playing("fx");
	playing.start();
	playing.load(state);
	CHECK(playing.latency() == 128 && playing.restarts > 0, "while active: %u, %d restarts asked for", playing.latency(), playing.restarts.load());
}
} // namespace

int main(int argc, char **argv) {
	if (argc == 3 && !std::strcmp(argv[1], "--fetch")) { // another process, for processes()
		std::string error;
		const bool there = !plugincircuit::Catalog::ensurePackage(argv[2], {}, error).empty();
		if (!there) std::printf("--fetch: %s\n", error.c_str());
		return there ? 0 : 1;
	}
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
			run("slow once", slowOnce);
			run("newest", newest);
			run("hanging", hanging);
			run("together", together);
			run("elsewhere", elsewhere);
			run("cached after vain", cachedAfterVain);
		}
#if !defined(_WIN32)
		processes(sessions, argv[0]);
#endif
		swapping(sessions);
		restarts();
		compilingElsewhere(sessions);
		suspended(sessions);
		leftovers(sessions);
		latency(sessions);
		meanwhile(sessions);
		std::fflush(stdout);
		creators(sessions);
		entry->deinit();
	}
	std::printf(failures ? "%d failure(s)\n" : "PASS\n", failures);
	std::fflush(stdout);
	std::_Exit(failures ? 1 : 0);
}
