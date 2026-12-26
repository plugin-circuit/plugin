// The Build view: a patch written in our window becomes the loaded plugin. It plays, keeps its macros and values when the
// code changes, and comes back with the project without the window. The window is never shown, no audio device is opened.
// plugincircuit-build-view-test <PluginCircuit.clap> <synth|fx|midi|agent> <breadboard's tests> <picture.png> <bun>
#include TEST_PROCESS
#include TEST_HOST
#include TEST_WINDOW

#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>

namespace fs = std::filesystem;

static const char *const kWindowApi =
#if defined(__APPLE__)
	CLAP_WINDOW_API_COCOA;
#elif defined(_WIN32)
	CLAP_WINDOW_API_WIN32;
#else
	CLAP_WINDOW_API_X11;
#endif

static std::string literal(const std::string &text) { // as a JavaScript string
	std::string out = "\"";
	for (char c : text) {
		if (c == '"' || c == '\\') out += '\\';
		if (c == '\n') out += "\\n";
		else if (c != '\r') out += c;
	}
	return out + "\"";
}

static void setVariable(const char *name, const std::string &value) {
#if defined(_WIN32)
	_putenv_s(name, value.c_str());
#else
	setenv(name, value.c_str(), 1);
#endif
}

static std::string helperOf(const std::string &plugin) {
#if defined(__APPLE__)
	return plugin + "/Contents/MacOS/breadboard-mcp";
#elif defined(_WIN32)
	return (fs::path(plugin).parent_path() / "PluginCircuit.resources" / "breadboard-mcp.exe").string();
#else
	return (fs::path(plugin).parent_path() / "PluginCircuit.resources" / "breadboard-mcp").string();
#endif
}

// What Publish saved is a plugin like any other: loaded from the file, without the code
static int exportedPlugin(const std::string &bundle, const std::string &kind, const char *control) {
	testwindow::start();
	countAudioAllocations();
	TestHost h(bundle, kind);
	h.input = 0.25f;
	h.start();
	auto *gui = static_cast<const clap_plugin_gui *>(h.plugin->get_extension(h.plugin, CLAP_EXT_GUI));
	uint32_t width = 0, height = 0;
	CHECK(gui->create(h.plugin, kWindowApi, false) && gui->get_size(h.plugin, &width, &height));
	const clap_window parent = testwindow::open(width, height);
	CHECK(gui->set_parent(h.plugin, &parent) && gui->show(h.plugin));
	auto timers = [] { TestHost::runTimers(); };
	auto pump = [&](double seconds) { testwindow::pump(seconds, timers); };
	for (int i = 0; i < 750 && h.paramNamed(control) < 0; ++i) h.idle(), pump(0.02);
	CHECK(h.paramNamed(control) >= 0, "the exported plugin doesn't load");
	if (kind != "fx") h.note(69, true);
	if (kind == "midi") {
		h.record(9600);
		CHECK(h.takeSent().size() >= 3, "the exported plugin plays no notes");
	} else {
		h.record(9600);
		CHECK(peak(h.record(9600)) > 0.01, "the exported plugin is silent");
	}
	gui->destroy(h.plugin);
	testwindow::close(parent);
	h.stop();
	checkAudioAllocations();
	std::fprintf(stderr, "the exported plugin plays\n");
	std::fflush(stderr);
	std::_Exit(0);
}

int main(int argc, char **argv) {
	CHECK(argc == 6);
	if (!std::strncmp(argv[2], "exported-", 9)) return exportedPlugin(argv[1], argv[2] + 9, argv[3]);
	const bool agent = !std::strcmp(argv[2], "agent");
	const std::string bundle = argv[1], kind = agent ? "synth" : argv[2], tests = argv[3], bun = argv[5];
	const bool synth = kind == "synth", midi = kind == "midi";
	const auto source = [&](const char *name) {
		std::ifstream in(fs::path(tests) / "patches" / name);
		CHECK(in, "%s", name);
		return std::string(std::istreambuf_iterator<char>(in), {});
	};
	testwindow::start();
	const auto home = fs::canonical(fs::temp_directory_path()) / ("plugincircuit-build-" + std::string(argv[2]) + "-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	setVariable("PLUGINCIRCUIT_HOME", home.string()); // not the user's
	Process server({bun, tests + "/upload-server.ts"}, true); // all of a catalog the view needs
	CHECK(server.started());
	const int port = std::atoi(server.readLine().c_str());
	CHECK(port > 0);
	setVariable("PLUGINCIRCUIT_API", "http://127.0.0.1:" + std::to_string(port));
	countAudioAllocations();

	TestHost h(bundle, kind);
	h.input = 0.25f;
	h.start();
	const auto balanced = [](const std::vector<TestHost::Sent> &notes) { // every note that started has ended
		std::map<int, int> sounding;
		for (const auto &n : notes) sounding[n.key] = n.on;
		for (const auto &[key, on] : sounding)
			if (on) return false;
		return !notes.empty();
	};
	if (midi) { // nothing loaded: notes pass
		h.note(60, true);
		h.record(1024);
		h.note(60, false);
		h.record(1024);
		const auto passed = h.takeSent();
		CHECK(passed.size() == 2 && passed[0].key == 60 && passed[0].on && !passed[1].on, "%zu notes", passed.size());
		h.playing = true;
	}
	auto *gui = (const clap_plugin_gui *)h.plugin->get_extension(h.plugin, CLAP_EXT_GUI);
	uint32_t width = 0, height = 0;
	CHECK(gui->create(h.plugin, kWindowApi, false) && gui->get_size(h.plugin, &width, &height));
	const clap_window parent = testwindow::open(width, height);
	CHECK(gui->set_parent(h.plugin, &parent) && gui->show(h.plugin));
	auto web = testwindow::find(parent);
	CHECK(web);
	auto timers = [] { TestHost::runTimers(); };
	auto pump = [&](double seconds) { testwindow::pump(seconds, timers); };
	auto page = [&](const std::string &code) { return testwindow::js(web, code, timers); };
	auto inside = [&](const std::string &code) { // in the Build view's page, as `document`
		return page("((document) => document ? (" + code + ") : '')(document.getElementById('builder').contentDocument)");
	};
	auto text = [&](const char *id) { return inside(std::string("document.getElementById('") + id + "')?.textContent"); };
	auto waitFor = [&](const char *what, const std::function<bool()> &ok) {
		for (int i = 0; i < 300; ++i) {
			h.idle();
			if (ok()) return std::fprintf(stderr, "%s\n", what), void();
			pump(0.05);
		}
		testwindow::picture(web, argv[4], timers);
		CHECK(false, "%s | view %s | status: %s | error: %s | publish: %s", what, page("document.body.dataset.view").c_str(), text("status").c_str(), text("error").c_str(), text("publish-message").c_str());
	};
	auto write = [&](const std::string &code) { // as if typed over everything
		inside("(() => { const c = document.querySelector('#editor .cm-content'); c.focus(); document.getSelection().selectAllChildren(c); "
		       "document.execCommand('insertText', false, " + literal(code) + "); return 1 })()");
	};

	waitFor("our page", [&] { return page("document.body.dataset.view") == "browse"; });
	CHECK(page("document.querySelector('meta[name=token]') === null") == "1", "the page keeps its secret");
	page("window.asked = 'waiting'; window.plugincircuitRequest('hello', {}, 'wrong').then(r => window.asked = String(r.ok)); 0");
	waitFor("others aren't answered", [&] { return page("window.asked") == "false"; });
	page("document.getElementById('buildBtn').click(); 0");
	CHECK(page("document.getElementById('buildBtn').getAttribute('aria-pressed')") == "true");
	// a hidden window runs no animation frames or transitions: the pictures need them done
	page("document.head.insertAdjacentHTML('beforeend', '<style>*{transition:none!important}</style>'); 0");
	waitFor("the page", [&] { return page("!!document.getElementById('builder').contentWindow?.document?.querySelector('.cm-content')") == "1"; });
	page("document.getElementById('builder').contentWindow.requestAnimationFrame = (f) => setTimeout(() => f(performance.now()), 16); 0");
	waitFor("the chooser", [&] { return inside("document.getElementById('start').open") == "1"; });
	const std::string first = synth ? "Ladder Synth" : midi ? "Arp" : "Dub Echo";
	const auto picture = [&](const char *suffix) {
		pump(0.4);
		testwindow::picture(web, std::string(argv[4]).insert(std::strlen(argv[4]) - 4, suffix), timers);
	};
	picture("-start");
	inside("document.querySelector('#start [data-example=\"" + first + "\"]').click()");
	waitFor("the first patch plays", [&] { return text("patch") == first; });
	CHECK(page("document.body.dataset.view") == "build", "the view stays");
	waitFor("the header names it", [&] { return page("document.getElementById('slotName').textContent") == first; });

	const auto click = [&](const std::string &selector) { inside("(() => { document.querySelector('" + selector + "').click(); return 1 })()"); };
	const auto fill = [&](const char *name, const char *value) { inside(std::string("(() => { document.querySelector('#publish [name=") + name + "]').value = '" + value + "'; return 1 })()"); };
	if (agent) { // breadboard's own agent test, with what it expects the user to have done
		click("[data-panel=sound]");
		inside("(() => { const w = document.defaultView, s = [...document.querySelectorAll('.control')].find(c => c.textContent.includes('Cutoff')).querySelector('input'); "
		       "s.value = s.max; s.dispatchEvent(new w.Event('input')); s.dispatchEvent(new w.Event('change')); "
		       "const c = document.querySelector('#editor .cm-content'); c.focus(); const mac = /Mac/.test(navigator.platform); const press = (key, keyCode, mod, shiftKey) => "
		       "c.dispatchEvent(new w.KeyboardEvent('keydown', {key, keyCode, metaKey: mod && mac, ctrlKey: mod && !mac, shiftKey, bubbles: true, cancelable: true})); "
		       "press('Home', 36, true, false); press('ArrowDown', 40, false, false); press('End', 35, false, true); return 1 })()");
		pump(0.3);
		const auto run = [&](const std::vector<std::string> &command) {
			Process task(command, false);
			CHECK(task.started());
			while (task.running()) h.idle(), pump(0.02);
			return task.status;
		};
		CHECK(run({bun, tests + "/mcp.test.ts", helperOf(bundle)}) == 0);
		CHECK(h.gestures > 0 && h.valuesOut > 0, "the DAW hears of the agent's control change");
		picture("");
		page("document.querySelector('.tabs [data-view=params]').click(); 0");
		waitFor("another view", [&] { return page("document.body.dataset.view") == "params"; });
		pump(0.3);
		CHECK(run({helperOf(bundle), "call", "get_code"}) == 1, "the agent is told that Build isn't open");
		gui->destroy(h.plugin);
		h.stop();
		server.kill();
		std::error_code ec;
		fs::remove_all(home, ec);
		checkAudioAllocations();
		std::fprintf(stderr, "ok\n");
		std::fflush(stderr);
		std::_Exit(0);
	}

	auto from = h.position();
	if (!synth) h.takeSent();
	if (synth || midi) h.note(57, true);
	h.record(midi ? 48000 : 9600);
	if (midi) {
		const auto notes = h.takeSent();
		CHECK(notes.size() > 4 && notes[0].key == 57, "%zu notes", notes.size());
	} else {
		CHECK(peak(h.since(from)) > 0.01, "sound");
	}
	if (synth) h.note(57, false);
	const char *const control = synth ? "Cutoff" : midi ? "Length" : "Feedback";
	const int knob = h.paramNamed(control);
	CHECK(knob >= 0, "its controls are macros");
	inside("(() => { const s = document.querySelector('.control input'); s.value = s.max; s.dispatchEvent(new document.defaultView.Event('input')); "
	       "s.dispatchEvent(new document.defaultView.Event('change')); return 1 })()");
	waitFor("a turned control reaches the DAW", [&] { return h.valuesOut > 0 && h.gestures == 1; });
	h.automate(clap_id(knob), 1);
	waitFor("automation moves the page's control", [&] {
		return inside(std::string("(() => { const s = [...document.querySelectorAll('.control')].find(c => c.textContent.startsWith('") + control +
		              "')).querySelector('input'); return s.value === s.max || Math.abs(s.valueAsNumber - Number(s.max)) < 1e-3 * Number(s.max) })()") == "1";
	});
	const auto shown = [&](const char *id) { return inside(std::string("document.getElementById('") + id + "').offsetHeight > 0") == "1"; };
	CHECK(!shown("editor") && !shown("graphics"), "no code until it is asked for");
	picture("");

	// the editor measures its lines in an animation frame, which a hidden window never runs: moving the cursor makes it do so
	const auto numbered = [&](const std::string &editor) {
		inside("(() => { const c = document.querySelector('" + editor + " .cm-content'); for (const [key, keyCode] of [['ArrowDown', 40], ['ArrowUp', 38]]) "
		       "c.dispatchEvent(new document.defaultView.KeyboardEvent('keydown', {key, keyCode, bubbles: true, cancelable: true})); return 1 })()");
		pump(0.3);
		const auto off = inside("(() => { const top = (e) => e.getBoundingClientRect().top; const line = document.querySelectorAll('" + editor + " .cm-line')[9]; "
		                        "const number = [...document.querySelectorAll('" + editor + " .cm-lineNumbers .cm-gutterElement')].find(e => e.textContent === '10' && e.style.visibility !== 'hidden'); "
		                        "return String(Math.round(top(number) - top(line))) })()");
		CHECK(off == "0", "line number 10 is %s px off its line", off.c_str());
	};

	// graphics: its code, started from a design that works, with the plugin beside it
	inside("document.querySelector('[data-panel=graphics]').click()");
	CHECK(shown("graphics") && !shown("editor"));
	picture("-sliders");
	const auto choose = [&](const char *id, const char *value) {
		inside(std::string("(() => { const s = document.getElementById('") + id + "'); s.value = '" + value + "'; s.dispatchEvent(new document.defaultView.Event('change')); return 1 })()");
	};
	if (!midi) choose("visual", "wave");
	inside("document.getElementById('back').click()");
	for (const auto &[shape, ratio] : {std::pair{"square", 1.0}, {"classic", 640.0 / 480}, {"wide", 2.0}, {"tall", 400.0 / 600}}) {
		choose("shape", shape);
		const double is = std::atof(inside("(r => String(r.width / r.height))(document.getElementById('interface').getBoundingClientRect())").c_str());
		CHECK(std::abs(is - ratio) < 0.02, "%s is %f", shape, is);
		CHECK(inside("(() => { const a = document.querySelector('aside').getBoundingClientRect(), r = document.getElementById('interface').getBoundingClientRect(); return r.top >= a.top - 1 && r.bottom <= a.bottom + 1 && r.left >= a.left && r.right <= a.right })()") == "1", "%s fits", shape);
		picture((std::string("-") + shape).c_str());
	}
	inside("document.querySelector('[data-panel=graphics]').click()");
	inside("document.querySelector('.tabs [data-view=custom]').click()");
	waitFor("a design of its own", [&] { return inside("document.querySelectorAll('#custom iframe').length") == "1"; });
	CHECK(inside("document.querySelector('#page-editor .cm-content').textContent.includes('plugin.params')") == "1");
	pump(0.8);
	CHECK(inside("document.getElementById('custom-error').hidden") == "1", "%s", text("custom-error").c_str());
	numbered("#page-editor");
	picture("-graphics");
	inside("document.getElementById('back').click()");
	picture("-own");
	CHECK(text("graphics-kind") == "Your own design");
	inside("document.querySelector('[data-panel=sound]').click()");
	CHECK(shown("editor") && !shown("graphics"));
	numbered("#editor");
	picture("-sound");

	if (midi) { // another patch while a key is down: what the old one played ends, the key plays on in the new one
		h.takeSent();
		choose("examples", "Chord");
		waitFor("another MIDI effect", [&] { return text("patch") == "Chord"; });
		h.record(9600);
		auto notes = h.takeSent();
		size_t ons = 0;
		for (const auto &n : notes) ons += n.on;
		CHECK(ons >= 3, "the held key plays the chord: %zu", ons);
		h.note(57, false);
		h.record(9600);
		for (const auto &n : h.takeSent()) notes.push_back(n);
		CHECK(balanced(notes), "a note hangs");
	}
	if (synth) {
		write(source("tone-a.dsp"));
		waitFor("typed code plays", [&] { return text("patch") == "Tone A"; });
		const int level = h.paramNamed("Level");
		CHECK(level >= 0);
		h.automate(clap_id(level), 0.2);
		h.note(69, true);
		h.record(9600);
		auto x = h.record(9600);
		CHECK(std::abs(peak(x) - 0.2) < 0.02 && std::abs(frequency(x) - 440) < 10, "peak %f, %f Hz", peak(x), frequency(x));

		// other code while the key is down: it plays on, an octave up, with the same Level, and doesn't click
		from = h.position();
		write(source("tone-b.dsp"));
		waitFor("changed code plays", [&] { return text("patch") == "Tone B"; });
		h.record(4800);
		const auto swapped = h.since(from);
		float jump = 0;
		for (size_t i = 1; i < swapped.size(); ++i) jump = std::max(jump, std::abs(swapped[i] - swapped[i - 1]));
		CHECK(jump < 0.04, "largest step %f", jump); // the tone's own: 0.2 * 2 pi * 880 / 48000 = 0.023, plus the fade
		x = h.record(9600);
		CHECK(std::abs(peak(x) - 0.2) < 0.02 && std::abs(frequency(x) - 880) < 10, "peak %f, %f Hz", peak(x), frequency(x));
		CHECK(h.paramNamed("Level") == level && h.paramNamed("Bright") >= 0, "Level keeps its macro");
		h.note(69, false);
		h.record(9600);
		CHECK(peak(h.record(4800)) < 1e-3, "the note ends in the new patch");

		// broken code: the last patch plays on
		write("process = nonsense;");
		waitFor("an error is shown", [&] { return inside("!document.getElementById('error').hidden") == "1"; });
		h.note(69, true);
		h.record(9600);
		CHECK(peak(h.record(4800)) > 0.15, "the last patch plays on");
		h.note(69, false);
		h.record(4800);
		write(source("tone-b.dsp"));
		waitFor("mended code", [&] { return inside("document.getElementById('error').hidden") == "1"; });
	}

	// the project, reopened without a window
	const auto saved = h.save();
	std::fprintf(stderr, "the project holds %zu KB\n", saved.size() / 1024);
	TestHost other(bundle, kind);
	other.input = 0.25f;
	CHECK(other.load(saved));
	other.start();
	const char *name = synth ? "Bright" : midi ? "Velocity" : "Feedback";
	for (int i = 0; i < 400 && other.paramNamed(name) < 0; ++i) other.idle(), pump(0.02);
	CHECK(other.paramNamed(name) == h.paramNamed(name), "%s is on another macro", name);
	pump(0.2);
	other.idle();
	if (synth || midi) other.note(69, true);
	other.record(9600);
	const auto x = other.record(9600);
	if (synth) CHECK(std::abs(peak(x) - 0.2) < 0.02 && std::abs(frequency(x) - 880) < 10, "peak %f, %f Hz", peak(x), frequency(x));
	else if (midi) CHECK(other.takeSent().size() >= 3, "it plays chords again");
	else CHECK(peak(x) > 0.01);
	CHECK(std::search(saved.begin(), saved.end(), std::begin("tall"), std::end("tall") - 1) != saved.end(), "the project keeps the shape");
	auto broken = saved;
	broken.resize(broken.size() / 2);
	CHECK(!other.load(broken), "half a project is refused");

	// publishing: a file, then the catalog
	inside("(() => { document.getElementById('back').click(); return 1 })()");
	const auto message = [&] { return text("publish-message"); };
	click("#publish-button");
	fill("name", "Made Here");
	fill("author", "Tester");
	fill("description", "Made by a test");
	fs::create_directories(home);
	const auto file = home / "made.wclap.tar.gz";
	testwindow::saveTo(file);
	click("[data-publish=export]");
	waitFor("saved as a file", [&] { return message().rfind("Saved to ", 0) == 0; });
	CHECK(fs::file_size(file) > 10000);
	picture("-publish");
	fill("user", "tester");
	inside("(() => { document.querySelector('#publish [name=rights]').checked = true; return 1 })()");
	click("[data-publish=upload]");
	waitFor("uploaded", [&] { return message() == "It\'s in the catalog"; });
	inside("(() => { document.getElementById('publish').close(); document.getElementById('agents').click(); return 1 })()");
	CHECK(text("instructions").find("breadboard-mcp") != std::string::npos, "%s", text("instructions").c_str());
	picture("-connect");
	gui->destroy(h.plugin);

	// in a process of its own, like the next start of the DAW (on Windows the plugin sees only the environment it was loaded with)
	setVariable("PLUGINCIRCUIT_AUTOLOAD_ARCHIVE", file.string());
	setVariable("PLUGINCIRCUIT_AUTOLOAD", "breadboard.tester.made-here");
	Process exported({argv[0], bundle, "exported-" + kind, name, argv[4], bun}, false);
	CHECK(exported.started());
	while (exported.running()) pump(0.02);
	CHECK(exported.status == 0, "the exported plugin");

	testwindow::close(parent);
	h.stop();
	other.stop();
	server.kill();
	std::error_code ec;
	fs::remove_all(home, ec);
	checkAudioAllocations();
	std::fprintf(stderr, "ok\n");
	std::fflush(stderr);
	std::_Exit(0);
}
