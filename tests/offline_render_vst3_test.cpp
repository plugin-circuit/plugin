// The same as offline_render_test.cpp through clap-wrapper's VST3: a DAW's offline mode (ProcessSetup::processMode)
// reaches us, and the first block of a bounce contains a plugin that was still downloading. Straight from the bundle, macOS.
// Usage: plugincircuit-offline-render-vst3-test <PluginCircuit.vst3> <folder with the test WCLAPs' archives>
#include "OpenSession.h"

#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>

#include <pluginterfaces/vst/ivstaudioprocessor.h>
#include <pluginterfaces/vst/ivstcomponent.h>
#include <pluginterfaces/vst/ivstevents.h>
#include <public.sdk/source/common/memorystream.h>

#include <cstring>

using namespace Steinberg;

namespace {
constexpr int32 kFrames = 256;
constexpr double kSlow = 1.5;

struct NoteOn final : Vst::IEventList { // one note at the block's start
	tresult PLUGIN_API queryInterface(const TUID, void **) override { return kNoInterface; }
	uint32 PLUGIN_API addRef() override { return 1; }
	uint32 PLUGIN_API release() override { return 1; }
	int32 PLUGIN_API getEventCount() override { return 1; }
	tresult PLUGIN_API getEvent(int32, Vst::Event &e) override {
		e = {};
		e.type = Vst::Event::kNoteOnEvent;
		e.noteOn.pitch = 69;
		e.noteOn.velocity = 1;
		e.noteOn.noteId = -1;
		return kResultOk;
	}
	tresult PLUGIN_API addEvent(Vst::Event &) override { return kResultFalse; }
};

IPluginFactory *open(const char *bundle) {
	void *library = dlopen((std::string(bundle) + "/Contents/MacOS/PluginCircuit").c_str(), RTLD_NOW);
	if (!library) return nullptr;
	const auto entry = reinterpret_cast<bool (*)(CFBundleRef)>(dlsym(library, "bundleEntry"));
	const auto factory = reinterpret_cast<IPluginFactory *(*)()>(dlsym(library, "GetPluginFactory"));
	auto url = CFURLCreateFromFileSystemRepresentation(nullptr, reinterpret_cast<const UInt8 *>(bundle), CFIndex(std::strlen(bundle)), true);
	return entry && factory && entry(CFBundleCreate(nullptr, url)) ? factory() : nullptr;
}

struct Context final : FUnknown {
	tresult PLUGIN_API queryInterface(const TUID, void **) override { return kNoInterface; }
	uint32 PLUGIN_API addRef() override { return 1; }
	uint32 PLUGIN_API release() override { return 1; }
};

// what the first block of a bounce holds: {its first sample, its peak}, and the latency the DAW is told
struct Bounce {
	float first = 0, peak = 0;
	uint32 latency = 0;
};

Bounce bounce(IPluginFactory *factory, const char *name, const std::vector<uint8_t> &state, int32 mode, double &loadSeconds) {
	Bounce b;
	const bool synth = std::strstr(name, "Synth");
	Vst::IComponent *component = nullptr;
	for (int32 i = 0; i < factory->countClasses(); ++i) {
		PClassInfo info{};
		factory->getClassInfo(i, &info);
		if (!std::strcmp(info.name, name) && !std::strcmp(info.category, kVstAudioEffectClass))
			factory->createInstance(info.cid, Vst::IComponent::iid, reinterpret_cast<void **>(&component));
	}
	CHECK(component, "no %s", name);
	if (!component) return b;
	Context context;
	CHECK(component->initialize(&context) == kResultOk);
	Vst::IAudioProcessor *processor = nullptr;
	component->queryInterface(Vst::IAudioProcessor::iid, reinterpret_cast<void **>(&processor));

	// the session, opened in real time and never played; the DAW's main loop doesn't run
	Vst::ProcessSetup setup{Vst::kRealtime, Vst::kSample32, kFrames, 48000};
	CHECK(processor->setupProcessing(setup) == kResultOk);
	MemoryStream stream(const_cast<uint8_t *>(state.data()), TSize(state.size()));
	const auto t = TestClock::now();
	CHECK(component->setState(&stream) == kResultOk);
	loadSeconds = secondsSince(t);

	setup.processMode = mode;
	CHECK(processor->setupProcessing(setup) == kResultOk);
	CHECK(component->setActive(true) == kResultOk);
	b.latency = processor->getLatencySamples();
	std::thread([&] {
		processor->setProcessing(true);
		std::vector<float> in(kFrames, kInput), left(kFrames, 9.0f), right(kFrames, 9.0f);
		float *ins[] = {in.data(), in.data()}, *outs[] = {left.data(), right.data()};
		Vst::AudioBusBuffers input, output;
		input.numChannels = output.numChannels = 2;
		input.channelBuffers32 = ins;
		output.channelBuffers32 = outs;
		NoteOn note;
		Vst::ProcessData data;
		data.processMode = mode;
		data.symbolicSampleSize = Vst::kSample32;
		data.numSamples = kFrames;
		data.numInputs = synth ? 0 : 1;
		data.inputs = synth ? nullptr : &input;
		data.numOutputs = 1;
		data.outputs = &output;
		data.inputEvents = synth ? &note : nullptr;
		CHECK(processor->process(data) == kResultOk);
		b.first = left[0];
		for (float s : left) b.peak = std::max(b.peak, std::fabs(s));
		processor->setProcessing(false);
	}).join();
	component->setActive(false);
	processor->release();
	component->terminate();
	component->release();
	return b;
}
} // namespace

int main(int argc, char **argv) {
	if (argc != 3) return 2;
	{
		Sessions sessions(argv[2]);
		auto *factory = open(argv[1]);
		if (!factory) return 1;
		const auto synth = sessions.state(sessions.sine, 0), effect = sessions.state(sessions.gain, kGainDb);
		double loading = 0;
		sessions.slow(sessions.sine, kSlow);
		auto b = bounce(factory, "Plugin Circuit Synth", synth, Vst::kOffline, loading);
		CHECK(b.peak > 0.001f && b.peak < 1 && loading < kSlow / 2, "synth, downloaded: peak %f, setState %.2f s", b.peak, loading);
		b = bounce(factory, "Plugin Circuit Synth", synth, Vst::kRealtime, loading);
		CHECK(b.peak > 0.001f && b.peak < 1, "synth, cached, a DAW that doesn't say it's offline: peak %f", b.peak);
		sessions.slow(sessions.gain, kSlow);
		b = bounce(factory, "Plugin Circuit FX", effect, Vst::kOffline, loading);
		CHECK(near(b.first, kGained) && loading < kSlow / 2, "effect, downloaded: %f, setState %.2f s", b.first, loading);
		b = bounce(factory, "Plugin Circuit FX", effect, Vst::kRealtime, loading);
		CHECK(near(b.first, kGained), "effect, cached: %f", b.first);
		sessions.slow(sessions.latency, kSlow);
		b = bounce(factory, "Plugin Circuit FX", sessions.state(sessions.latency, 0), Vst::kOffline, loading);
		CHECK(b.latency == 128, "latency: %u", b.latency);
		{ // a track the DAW never activates (clap-wrapper has no idle time for it) loads too slowly: the others still wait
			Vst::IComponent *idle = nullptr;
			for (int32 i = 0; i < factory->countClasses(); ++i) {
				PClassInfo info{};
				factory->getClassInfo(i, &info);
				if (!std::strcmp(info.name, "Plugin Circuit FX") && !std::strcmp(info.category, kVstAudioEffectClass))
					factory->createInstance(info.cid, Vst::IComponent::iid, reinterpret_cast<void **>(&idle));
			}
			static Context context;
			CHECK(idle && idle->initialize(&context) == kResultOk);
			auto state = sessions.state(sessions.latency, 0);
			MemoryStream stream(state.data(), TSize(state.size()));
			setEnv("PLUGINCIRCUIT_OPEN_WAIT_MS", "0");
			CHECK(idle->setState(&stream) == kResultOk);
			setEnv("PLUGINCIRCUIT_OPEN_WAIT_MS", "");
			CFRunLoopRunInMode(kCFRunLoopDefaultMode, 2, false);
			b = bounce(factory, "Plugin Circuit FX", effect, Vst::kRealtime, loading);
			CHECK(near(b.first, kGained), "effect, cached, after an idle track's slow load: %f", b.first);
			idle->terminate();
			idle->release();
		}
		// neither offline nor cached: the dry signal, at once
		sessions.slow(sessions.gain, kSlow);
		const auto t = TestClock::now();
		b = bounce(factory, "Plugin Circuit FX", effect, Vst::kPrefetch, loading);
		CHECK(b.first == kInput, "effect, real time: %f", b.first);
		std::printf("real time, downloading: %.2f s until the instance is gone\n", secondsSince(t));
	}
	std::printf(failures ? "%d failure(s)\n" : "PASS\n", failures);
	std::fflush(stdout);
	std::_Exit(failures ? 1 : 0);
}
