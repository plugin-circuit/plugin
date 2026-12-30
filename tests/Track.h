#pragma once
// For tests with sessions (OpenSession.h): one instance of our plugin in a DAW that shows no window and makes no sound.
#include "OpenSession.h"

#include <clap/clap.h>

#include <array>
#include <cstring>
#include <functional>

constexpr uint32_t kFrames = 256;
inline const clap_plugin_factory *factory = nullptr;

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
	void load(const std::vector<uint8_t> &bytes) { CHECK(tryLoad(bytes)); }
	bool tryLoad(const std::vector<uint8_t> &bytes) {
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
		return state->load(plugin, &in);
	}
	std::vector<uint8_t> save() {
		std::vector<uint8_t> bytes;
		clap_ostream out{&bytes, [](const clap_ostream *s, const void *from, uint64_t n) -> int64_t {
			                 auto *b = static_cast<const uint8_t *>(from);
			                 static_cast<std::vector<uint8_t> *>(s->ctx)->insert(static_cast<std::vector<uint8_t> *>(s->ctx)->end(), b, b + n);
			                 return int64_t(n);
		                 }};
		CHECK(state->save(plugin, &out));
		return bytes;
	}
	template <typename T> const T *extension(const char *id) const { return static_cast<const T *>(plugin->get_extension(plugin, id)); }
	uint32_t latency() const { return extension<clap_plugin_latency>(CLAP_EXT_LATENCY)->get(plugin); }
	std::string savedPlugin() {
		std::string error;
		const auto s = plugincircuit::decodeState(save(), error);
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
	Block block(int16_t key = 69) {
		std::array<std::array<float, kFrames>, 2> in, out;
		for (auto &c : in) c.fill(kInput);
		for (auto &c : out) c.fill(9);
		float *ins[] = {in[0].data(), in[1].data()}, *outs[] = {out[0].data(), out[1].data()};
		clap_audio_buffer input{ins, nullptr, 2, 0, 0}, output{outs, nullptr, 2, 0, 0};
		clap_event_note note{{sizeof(note), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_NOTE_ON, 0}, -1, 0, 0, key, 1};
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
	Block bounceOne(int16_t key = 69) {
		Block b;
		std::thread([&] { b = block(key); }).join();
		return b;
	}
	bool plays(const Block &b) const { return synth ? b.peak > 0.001f && b.peak < 1 : near(b.first, kGained); }
	bool without(const Block &b) const { return b.peak == (synth ? 0.0f : kInput); }
};
