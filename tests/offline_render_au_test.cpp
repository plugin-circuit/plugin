// The same as offline_render_test.cpp through clap-wrapper's AUv2, which doesn't pass a DAW's offline mode on: a session
// whose packages are here plays from the first block, and the DAW hears of the latency. Straight from the bundle.
// Usage: plugincircuit-offline-render-au-test <PluginCircuit.component> <folder with the test WCLAPs' archives>
#include "OpenSession.h"

#include <AudioToolbox/AudioToolbox.h>
#include <dlfcn.h>

namespace {
constexpr UInt32 kFrames = 256;

struct Unit {
	AudioUnit unit = nullptr;
	bool synth;
	std::atomic<int> latencyChanges{0};
	double position = 0;

	Unit(void *library, bool isSynth) : synth(isSynth) {
		static std::map<bool, AudioComponent> components;
		auto &component = components[synth];
		if (!component) {
			const char *name = synth ? "wrapAsAUV2_inst1Factory" : "wrapAsAUV2_inst0Factory"; // by Kind
			const auto factory = reinterpret_cast<AudioComponentFactoryFunction>(dlsym(library, name));
			const AudioComponentDescription description{synth ? kAudioUnitType_MusicDevice : kAudioUnitType_Effect, synth ? OSType('OrSy') : OSType('OrFx'), 'Test', 0, 0};
			component = AudioComponentRegister(&description, CFSTR("Test: Offline render"), 1, factory);
		}
		CHECK(component && AudioComponentInstanceNew(component, &unit) == noErr);
		const AURenderCallbackStruct input{[](void *, AudioUnitRenderActionFlags *, const AudioTimeStamp *, UInt32, UInt32 frames, AudioBufferList *data) -> OSStatus {
			for (UInt32 b = 0; b < data->mNumberBuffers; ++b) std::fill_n(static_cast<float *>(data->mBuffers[b].mData), frames, kInput);
			return noErr;
		}, nullptr};
		if (!synth) CHECK(AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &input, sizeof(input)) == noErr);
		AudioUnitAddPropertyListener(unit, kAudioUnitProperty_Latency,
		                             [](void *self, AudioUnit, AudioUnitPropertyID, AudioUnitScope, AudioUnitElement) { ++static_cast<Unit *>(self)->latencyChanges; }, this);
		CHECK(AudioUnitInitialize(unit) == noErr);
	}
	~Unit() {
		AudioUnitUninitialize(unit);
		AudioComponentInstanceDispose(unit);
	}
	void load(const std::vector<uint8_t> &bytes) {
		CFPropertyListRef saved = nullptr;
		UInt32 size = sizeof(saved);
		CHECK(AudioUnitGetProperty(unit, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &saved, &size) == noErr);
		auto session = CFDictionaryCreateMutableCopy(nullptr, 0, static_cast<CFDictionaryRef>(saved));
		auto data = CFDataCreate(nullptr, bytes.data(), CFIndex(bytes.size()));
		CFDictionarySetValue(session, CFSTR(kAUPresetDataKey), data);
		CFPropertyListRef list = session;
		CHECK(AudioUnitSetProperty(unit, kAudioUnitProperty_ClassInfo, kAudioUnitScope_Global, 0, &list, sizeof(list)) == noErr);
		CFRelease(data);
		CFRelease(session);
		CFRelease(saved);
	}
	std::pair<float, float> render() { // the first sample and the peak
		if (synth) CHECK(MusicDeviceMIDIEvent(unit, 0x90, 69, 127, 0) == noErr);
		std::vector<float> left(kFrames, 9.0f), right(kFrames, 9.0f);
		struct {
			AudioBufferList list;
			AudioBuffer second;
		} buffers{};
		buffers.list.mNumberBuffers = 2;
		buffers.list.mBuffers[0] = {1, kFrames * sizeof(float), left.data()};
		buffers.list.mBuffers[1] = {1, kFrames * sizeof(float), right.data()};
		AudioTimeStamp time{};
		time.mSampleTime = position += kFrames; // the same time again gets the same block again
		time.mFlags = kAudioTimeStampSampleTimeValid;
		AudioUnitRenderActionFlags flags = 0;
		std::pair<float, float> r;
		std::thread([&] {
			CHECK(AudioUnitRender(unit, &flags, &time, 0, kFrames, &buffers.list) == noErr);
			const auto *out = static_cast<const float *>(buffers.list.mBuffers[0].mData);
			r.first = out[0];
			for (UInt32 i = 0; i < kFrames; ++i) r.second = std::max(r.second, std::fabs(out[i]));
		}).join();
		return r;
	}
	double latency() {
		Float64 seconds = 0;
		UInt32 size = sizeof(seconds);
		AudioUnitGetProperty(unit, kAudioUnitProperty_Latency, kAudioUnitScope_Global, 0, &seconds, &size);
		return seconds;
	}
};
} // namespace

int main(int argc, char **argv) {
	if (argc != 3) return 2;
	{
		Sessions sessions(argv[2]);
		for (const auto *w : {&sessions.sine, &sessions.gain, &sessions.latency}) sessions.cache(*w);
		void *library = dlopen((std::string(argv[1]) + "/Contents/MacOS/PluginCircuit").c_str(), RTLD_NOW);
		if (!library) return 1;
		Unit synth(library, true), effect(library, false), late(library, false);
		synth.load(sessions.state(sessions.sine, 0));
		auto [first, peak] = synth.render();
		CHECK(peak > 0.001f && peak < 1, "synth: peak %f", peak);
		effect.load(sessions.state(sessions.gain, kGainDb));
		std::tie(first, peak) = effect.render();
		CHECK(near(first, kGained), "effect: %f", first);
		late.latencyChanges = 0;
		late.load(sessions.state(sessions.latency, 0));
		CHECK(late.latencyChanges > 0 && late.latency() > 0, "the DAW hears of the latency: %d changes, %f s", late.latencyChanges.load(), late.latency());
		// Logic calls some of the AU's functions on other threads than the main one: a state, too, may come from there. The
		// main thread applies it, and goes on using the AU meanwhile (for ThreadSanitizer).
		Unit elsewhere(library, false);
		int wrong = 0;
		std::atomic<bool> done{false};
		std::thread loader([&] {
			for (int i = 0; i < 31; ++i) {
				elsewhere.load(i % 2 ? sessions.state(sessions.latency, 0) : sessions.state(sessions.gain, kGainDb));
				if (i % 2 == 0 && !near(elsewhere.render().first, kGained)) ++wrong;
			}
			done = true;
		});
		while (!done) {
			CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.002, false);
			elsewhere.latency();
		}
		loader.join();
		CHECK(wrong == 0, "loaded on another thread: %d times without it", wrong);
		// a DAW that asks for the latency once it's told, and no more, has the right one
		int stale = 0;
		for (int i = 0; i < 60; ++i) {
			Unit told(library, false);
			told.load(sessions.state(sessions.gain, kGainDb));
			int seen = told.latencyChanges;
			double known = 0;
			std::atomic<bool> set{false};
			std::thread worker([&] {
				told.load(sessions.state(sessions.latency, 0));
				set = true;
			});
			while (!set || seen != told.latencyChanges)
				if (const int now = told.latencyChanges; now != seen) seen = now, known = told.latency();
			worker.join();
			if (known != told.latency() || known == 0) ++stale;
		}
		CHECK(stale == 0, "the DAW is left with an old latency: %d of 60", stale);
		// a main thread that waits for that other one: held up for a moment, not for each AU, and the plugins are there
		Unit blocked(library, false), blockedToo(library, false);
		const auto t = TestClock::now();
		std::thread([&] {
			for (auto *u : {&blocked, &blockedToo}) u->load(sessions.state(sessions.gain, kGainDb));
		}).join();
		CHECK(secondsSince(t) < 2, "%.2f s", secondsSince(t));
		CHECK(near(blocked.render().first, kGained) && near(blockedToo.render().first, kGained), "loaded while the main thread waited");
	}
	std::printf(failures ? "%d failure(s)\n" : "PASS\n", failures);
	std::fflush(stdout);
	std::_Exit(failures ? 1 : 0);
}
