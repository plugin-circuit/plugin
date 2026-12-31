// A plugin whose own window changes a value without a gesture (test-gain's slider): that counts as the user's change once
// the user has clicked there, not before, nor for a click in our header. The window is never shown.
// Usage: plugincircuit-plugin-click-test <folder with the test WCLAPs' archives>
#include "OpenSession.h"
#include "TestWindow.h"
#include "Track.h"

#include "api/Api.h"
#include "plugin/PluginCircuitPlugin.h"

#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>

const void *plugincircuit_entry_get_factory(const char *id);

static WKWebView *pluginPage(NSView *view, void *ours) {
	if ([view isKindOfClass:[WKWebView class]] && (__bridge void *)view != ours) return (WKWebView *)view;
	for (NSView *child in view.subviews)
		if (WKWebView *found = pluginPage(child, ours)) return found;
	return nil;
}

static void click(NSWindow *window, NSPoint at) { // as from the system: through the app's queue, which the editor's monitor sees
	for (const auto type : {NSEventTypeLeftMouseDown, NSEventTypeLeftMouseUp})
		[NSApp postEvent:[NSEvent mouseEventWithType:type location:at modifierFlags:0 timestamp:NSProcessInfo.processInfo.systemUptime
		                                windowNumber:window.windowNumber context:nil eventNumber:0 clickCount:1 pressure:1]
		         atStart:NO];
	while (NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate dateWithTimeIntervalSinceNow:0.2] inMode:NSDefaultRunLoopMode dequeue:YES]) {
		if (std::getenv("CLICK_DEBUG")) std::fprintf(stderr, "event %ld window %ld/%ld at %.0f %.0f\n", long(e.type), long(e.windowNumber), long(window.windowNumber), e.locationInWindow.x, e.locationInWindow.y);
		[NSApp sendEvent:e];
	}
}

int main(int argc, char **argv) {
	if (argc != 2) return 2;
	testwindow::start();
	{
		Sessions sessions(argv[1]);
		sessions.cache(sessions.gain);
		factory = static_cast<const clap_plugin_factory *>(plugincircuit_entry_get_factory(CLAP_PLUGIN_FACTORY_ID));
		std::string error;
		auto state = *plugincircuit::decodeState(Sessions::state(sessions.gain, -10), error);
		state.innerState = {1, 2, 3}; // refused
		const auto session = plugincircuit::encodeState(state);
		Track track("fx");
		track.load(session);
		track.start();
		auto &ours = *static_cast<plugincircuit::PluginCircuitPlugin *>(track.plugin->plugin_data);
		CHECK(track.pump(10, [&] { return ours.paramTable() != nullptr; }));
		plugincircuit::Api api;
		ours.registerApi(api);
		const auto kept = [&] { return std::string(choc::value::Value(api.request("store.get", choc::value::createObject({}, "store", "plugin"))["result"]["value"])["kept"].getString()); };
		const auto round = [&] {
			track.bounceOne();
			track.plugin->on_main_thread(track.plugin);
		};

		const auto *gui = track.extension<clap_plugin_gui>(CLAP_EXT_GUI);
		uint32_t w = 0, h = 0;
		CHECK(gui->create(track.plugin, CLAP_WINDOW_API_COCOA, false) && gui->get_size(track.plugin, &w, &h));
		const auto window = testwindow::open(w, h);
		CHECK(gui->set_parent(track.plugin, &window));
		gui->show(track.plugin);
		auto *content = (__bridge NSView *)window.cocoa;
		auto *page = testwindow::find(window);
		testwindow::pump(2, round);
		testwindow::js(page, "setView('plugin'), 1", round);
		WKWebView *inner = nil;
		for (int i = 0; i < 100 && !inner; ++i) testwindow::pump(0.1, round), inner = pluginPage(content, page);
		CHECK(inner);
		testwindow::pump(2, round);
		const auto slide = [&](const char *db) {
			// the page is in a frame of the bridge's, which passes its messages on
			const auto code = std::string("(() => { const m = new Uint8Array(5); m[0] = 1; new DataView(m.buffer).setFloat32(1, ") + db +
			                  ", true); const f = document.querySelector('iframe'); const w = f ? f.contentWindow : window; const s = w.document.getElementById('gain'); s.value = '" + db +
			                  "'; s.dispatchEvent(new w.Event('input')); return 'sent' })()";
			const auto answer = testwindow::js((__bridge void *)inner, code, round);
			CHECK(answer == "sent", "%s", answer.c_str());
			testwindow::pump(0.5, round);
		};
		const auto level = [&] { double v = 0; return ours.paramTable()->valueById(0, v) ? v : -99; };
		slide("-20");
		CHECK(near(float(level()), -20), "the slider reaches the plugin: %f", level());
		CHECK(kept() == "refused" && track.save() == session, "its page moved it by itself: '%s'", kept().c_str());
		click(content.window, NSMakePoint(300, h - 20)); // our header
		slide("-25");
		CHECK(kept() == "refused", "a click in our header");
		click(content.window, [inner convertPoint:NSMakePoint(NSMidX(inner.bounds), NSMidY(inner.bounds)) toView:nil]);
		slide("-30");
		CHECK(kept().empty() && track.save() != session, "after a click in it: '%s'", kept().c_str());
		gui->destroy(track.plugin);
		testwindow::close(window);
	}
	std::printf(failures ? "%d failure(s)\n" : "PASS\n", failures);
	std::fflush(stdout);
	std::_Exit(failures ? 1 : 0);
}
