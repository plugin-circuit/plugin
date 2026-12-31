// The editor in a plain window of the system, as a DAW gives it. On Linux that is X11 without GTK: only the plugin's own
// timers run GTK's events.
// It must show our page and the hosted WCLAP's own GUI, follow the host's size, and open again after closing.
// [xvfb-run] plugincircuit-editor-window-test <PluginCircuit.clap> <bundle.wclap.tar.gz> <plugin id> <pictures' prefix>
#include <clap/clap.h>

#if defined(_WIN32)
#	define NOMINMAX
#	include <windows.h>
#	include <objbase.h>
#	include "DisplayScale.h"
#else
#	include <X11/Xlib.h>
#	include <X11/Xutil.h>
#	include <dlfcn.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#define CHECK(ok, ...)                                                                                                 \
	do {                                                                                                               \
		if (!(ok)) {                                                                                                   \
			std::fprintf(stderr, "FAILED %s:%d: %s  ", __FILE__, __LINE__, #ok);                                       \
			std::fprintf(stderr, "" __VA_ARGS__);                                                                      \
			std::fprintf(stderr, "\n");                                                                                \
			std::_Exit(1);                                                                                             \
		}                                                                                                              \
	} while (0)

struct Instance { // what the host keeps for each
	const clap_plugin *plugin = nullptr;
	bool callback = false;
	std::set<clap_id> timers;
	uint32_t askedW = 0, askedH = 0;
};
static Instance instances[2];
static Instance *current = &instances[0]; // whose window `window` is
static const clap_plugin *plugin;         // its plugin
static Instance &of(const clap_host *host) { return *static_cast<Instance *>(host->host_data); }

struct Child {
	int x = 0, y = 0, w = 0, h = 0;
	bool visible = false;
};
struct Pixels { // of the screen, or of what the window draws
	int w = 0, h = 0;
	std::vector<uint32_t> data;
};

#if defined(_WIN32)
static HWND window = nullptr;
static const char *const kApi = CLAP_WINDOW_API_WIN32;

static void setVariable(const char *name, const std::string &value) { _putenv_s(name, value.c_str()); }
static void startWindows() {
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	OleInitialize(nullptr);
}
static double scale() { return window ? GetDpiForWindow(window) / 96.0 : 1; }
static void events() {
	for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) {
		TranslateMessage(&m);
		DispatchMessageW(&m);
	}
}
static void openWindow(uint32_t w, uint32_t h, clap_window &out) {
	WNDCLASSW kind{};
	kind.lpfnWndProc = DefWindowProcW;
	kind.hInstance = GetModuleHandleW(nullptr);
	kind.lpszClassName = L"PluginCircuitTestHost";
	RegisterClassW(&kind);
	window = CreateWindowW(kind.lpszClassName, L"test", WS_POPUP, 0, 0, int(w), int(h), nullptr, nullptr, kind.hInstance, nullptr);
	ShowWindow(window, SW_SHOWNOACTIVATE);
	out.win32 = window;
}
static void resizeWindow(uint32_t w, uint32_t h) { SetWindowPos(window, nullptr, 0, 0, int(w), int(h), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE); }
static void closeWindow() { DestroyWindow(window); }
static std::vector<HWND> childrenOf(HWND of) {
	std::vector<HWND> out;
	for (HWND c = GetWindow(of, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) out.push_back(c);
	return out;
}
static Child info(HWND h) {
	RECT r{};
	GetWindowRect(h, &r);
	POINT at{r.left, r.top};
	ScreenToClient(GetParent(h), &at);
	return {at.x, at.y, int(r.right - r.left), int(r.bottom - r.top), IsWindowVisible(h) != 0};
}
static Pixels pixels() {
	RECT r{};
	GetClientRect(window, &r);
	Pixels out{int(r.right), int(r.bottom), {}};
	out.data.resize(size_t(out.w) * size_t(out.h));
	HDC screen = GetDC(nullptr), memory = CreateCompatibleDC(screen);
	HBITMAP bitmap = CreateCompatibleBitmap(screen, out.w, out.h);
	const auto before = SelectObject(memory, bitmap);
	PrintWindow(window, memory, PW_CLIENTONLY | 2 /* PW_RENDERFULLCONTENT: what the GPU draws, too */);
	SelectObject(memory, before);
	BITMAPINFO format{};
	format.bmiHeader = {sizeof(BITMAPINFOHEADER), out.w, -out.h, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
	GetDIBits(memory, bitmap, 0, UINT(out.h), out.data.data(), &format, DIB_RGB_COLORS);
	DeleteObject(bitmap);
	DeleteDC(memory);
	ReleaseDC(nullptr, screen);
	return out;
}
static const clap_plugin_entry *load(const char *file) {
	HMODULE lib = LoadLibraryA(file);
	CHECK(lib, "error %lu", GetLastError());
	return reinterpret_cast<const clap_plugin_entry *>(GetProcAddress(lib, "clap_entry"));
}
#else
static Display *display;
static ::Window window;
static const char *const kApi = CLAP_WINDOW_API_X11;
static double scale() { return 1; }

static void setVariable(const char *name, const std::string &value) { setenv(name, value.c_str(), 1); }
static void startWindows() {
	display = XOpenDisplay(nullptr);
	CHECK(display, "no X display: use xvfb-run");
	XSetErrorHandler([](Display *, XErrorEvent *e) { // ours; GTK installs its own when it starts
		std::fprintf(stderr, "X error %d for request %d\n", e->error_code, e->request_code);
		return 0;
	});
}
static void events() {
	for (XEvent e; XPending(display);) XNextEvent(display, &e);
}
static void openWindow(uint32_t w, uint32_t h, clap_window &out) {
	window = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, w, h, 0, 0, 0);
	XMapWindow(display, window);
	XSync(display, False);
	out.x11 = window;
}
static void resizeWindow(uint32_t w, uint32_t h) {
	XResizeWindow(display, window, w, h);
	XSync(display, False);
}
static void closeWindow() {
	XDestroyWindow(display, window);
	XSync(display, False);
}
static std::vector<::Window> childrenOf(::Window of) {
	::Window root, parent, *list = nullptr;
	unsigned n = 0;
	XQueryTree(display, of, &root, &parent, &list, &n);
	std::vector<::Window> out(list, list + n);
	if (list) XFree(list);
	return out;
}
static Child info(::Window h) {
	XWindowAttributes a{};
	XGetWindowAttributes(display, h, &a);
	return {a.x, a.y, a.width, a.height, a.map_state == IsViewable};
}
static Pixels pixels() {
	const auto size = info(window);
	XImage *image = XGetImage(display, window, 0, 0, unsigned(size.w), unsigned(size.h), AllPlanes, ZPixmap);
	CHECK(image);
	Pixels out{size.w, size.h, {}};
	for (int y = 0; y < size.h; ++y)
		for (int x = 0; x < size.w; ++x) out.data.push_back(uint32_t(XGetPixel(image, x, y)));
	XDestroyImage(image);
	return out;
}
static const clap_plugin_entry *load(const char *file) {
	void *lib = dlopen(file, RTLD_NOW);
	CHECK(lib, "%s", dlerror());
	return static_cast<const clap_plugin_entry *>(dlsym(lib, "clap_entry"));
}
#endif

static void pump(double seconds) {
	const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
	while (std::chrono::steady_clock::now() < end) {
		events();
		for (auto &i : instances) {
			if (!i.plugin) continue;
			auto *timer = (const clap_plugin_timer_support *)i.plugin->get_extension(i.plugin, CLAP_EXT_TIMER_SUPPORT);
			if (std::exchange(i.callback, false)) i.plugin->on_main_thread(i.plugin);
			for (auto id : std::set<clap_id>(i.timers)) timer->on_timer(i.plugin, id);
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
}

// the number of colours between two heights: a view that draws nothing has one
static size_t colours(const Pixels &p, int top, int bottom) {
	std::set<uint32_t> seen;
	for (int y = top; y < std::min(bottom, p.h); y += 2)
		for (int x = 0; x < p.w; x += 2) seen.insert(p.data[size_t(y) * size_t(p.w) + size_t(x)] & 0xffffff);
	return seen.size();
}

// for a look at it: a PPM picture
static void write(const Pixels &p, const std::string &file) {
	if (FILE *f = std::fopen(file.c_str(), "wb")) {
		std::fprintf(f, "P6 %d %d 255\n", p.w, p.h);
		for (auto c : p.data) std::fputc(int(c >> 16 & 255), f), std::fputc(int(c >> 8 & 255), f), std::fputc(int(c & 255), f);
		std::fclose(f);
	}
}

int main(int argc, char **argv) {
	CHECK(argc == 5);
	startWindows();
	std::string pictures = argv[4];
	setVariable("PLUGINCIRCUIT_AUTOLOAD_ARCHIVE", argv[2]);
	setVariable("PLUGINCIRCUIT_AUTOLOAD", argv[3]);

	auto *entry = load(argv[1]);
	CHECK(entry && entry->init(argv[1]));

	static const clap_host_timer_support hostTimers = {
		.register_timer = [](const clap_host *h, uint32_t, clap_id *id) {
			static clap_id next = 1;
			of(h).timers.insert(*id = next++);
			return true;
		},
		.unregister_timer = [](const clap_host *h, clap_id id) { return of(h).timers.erase(id) > 0; },
	};
	static const clap_host_gui hostGui = {
		.resize_hints_changed = [](const clap_host *) {},
		.request_resize = [](const clap_host *host, uint32_t w, uint32_t h) { // answered later, as REAPER does
			of(host).askedW = w, of(host).askedH = h;
			return true;
		},
		.request_show = [](const clap_host *) { return false; },
		.request_hide = [](const clap_host *) { return false; },
		.closed = [](const clap_host *, bool) {},
	};
	static const clap_host host = {CLAP_VERSION_INIT, &instances[0], "window test", "", "", "1",
	                               [](const clap_host *, const char *id) -> const void * {
		                               if (!std::strcmp(id, CLAP_EXT_TIMER_SUPPORT)) return &hostTimers;
		                               if (!std::strcmp(id, CLAP_EXT_GUI)) return &hostGui;
		                               return nullptr;
	                               },
	                               [](const clap_host *) {}, [](const clap_host *) {}, [](const clap_host *h) { of(h).callback = true; }};
	auto *factory = (const clap_plugin_factory *)entry->get_factory(CLAP_PLUGIN_FACTORY_ID);
	const auto *descriptor = factory->get_plugin_descriptor(factory, 0);
	plugin = factory->create_plugin(factory, &host, descriptor->id);
	CHECK(plugin && plugin->init(plugin));
	instances[0].plugin = plugin;
	auto *gui = (const clap_plugin_gui *)plugin->get_extension(plugin, CLAP_EXT_GUI);
	CHECK(gui->is_api_supported(plugin, kApi, false));

	uint32_t w = 0, h = 0, openedW = 0, openedH = 0;
	auto resize = [&](uint32_t toW, uint32_t toH) {
		gui->adjust_size(plugin, &toW, &toH);
		resizeWindow(toW, toH);
		CHECK(gui->set_size(plugin, toW, toH));
		w = toW, h = toH;
	};
	auto run = [&](double seconds) {
		for (int i = 0; i < seconds * 10; ++i) {
			pump(0.1);
			if (current->askedW) resize(std::exchange(current->askedW, 0), current->askedH);
		}
	};
	// the hosted plugin's window: in a window of ours that starts below the header
	auto header = [] { return int(std::lround(56 * scale())); };
	auto hosted = [&] {
		for (auto container : childrenOf(window))
			for (auto holder : childrenOf(container)) {
				if (info(holder).y != header() || !info(holder).visible) continue;
				for (auto view : childrenOf(holder))
					if (const auto a = info(view); a.visible && a.w > 50 && a.h > 50) return true;
			}
		return false;
	};
	// the test plugins' pages have a fixed size: zoomed to the window's width
	auto fills = [&] {
		for (auto container : childrenOf(window))
			for (auto holder : childrenOf(container))
				if (info(holder).y == header())
					for (auto view : childrenOf(holder))
						if (std::abs(info(view).w - int(w)) <= 2) return true;
		return false;
	};
	auto check = [&](const char *when) {
		const auto children = childrenOf(window);
		CHECK(children.size() == 1, "%s: %zu windows", when, children.size());
		const auto a = info(children[0]);
		const auto picture = pixels();
		write(picture, pictures + ".ppm");
		const size_t ours = colours(picture, 0, header()), inner = colours(picture, header(), int(h));
		std::fprintf(stderr, "%s: %ux%u, scale %.2f, colours: header %zu, plugin %zu\n", when, w, h, scale(), ours, inner);
		CHECK(a.visible, "%s", when);
		CHECK(a.x == 0 && a.y == 0 && uint32_t(a.w) == w && uint32_t(a.h) == h, "%s: %dx%d in %ux%u", when, a.w, a.h, w, h);
		CHECK(ours > 4, "%s: our page is empty", when);
		CHECK(hosted(), "%s: the hosted plugin has no window", when);
		CHECK(inner > 4, "%s: the hosted plugin is empty", when);
		CHECK(fills(), "%s: the hosted plugin doesn't fill the width", when);
	};
	auto open = [&] {
		CHECK(gui->create(plugin, kApi, false) && gui->get_size(plugin, &w, &h));
		openedW = w, openedH = h;
		std::fprintf(stderr, "opens at %ux%u\n", w, h);
		clap_window parent{};
		parent.api = kApi;
		openWindow(w, h, parent);
		CHECK(gui->set_parent(plugin, &parent) && gui->show(plugin));
	};
	auto close = [&] {
		gui->destroy(plugin);
		closeWindow();
	};

	// a big plugin compiles first, and WebView2's first start on a machine takes several seconds
	auto settle = [&](const char *when) {
		const auto start = std::chrono::steady_clock::now();
		auto drawn = [&] {
			const auto picture = pixels();
			return hosted() && colours(picture, 0, header()) > 4 && colours(picture, header(), int(h)) > 4;
		};
		for (int i = 0; i < 60 && !drawn(); ++i) run(0.5);
		std::fprintf(stderr, "%s: drawn after %.1f s\n", when, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
		run(1);
	};
#if defined(_WIN32)
	CHECK(setDisplayScale(100)); // whatever a failed test left
#endif
	open();
	settle("open");
	check("open");
	resize(1100, 760);
	run(1);
	check("larger");
	resize(800, 520);
	run(1);
	check("smaller");
	close();
	run(0.3);
	open();
	settle("open again");
	check("open again");
	CHECK(openedW == w && openedH == h, "opened at %ux%u, then %ux%u", openedW, openedH, w, h); // the loaded plugin's size from the start
#if defined(_WIN32)
	{ // another scale while it is open, then from the start: the same size in the page's units
		const auto w100 = w, h100 = h;
		const std::string all = pictures;
		auto scaled = [&](double s) { return std::abs(int(w) - int(std::lround(w100 * s))) <= 1 && std::abs(int(h) - int(std::lround(h100 * s))) <= 1; };
		CHECK(setDisplayScale(150));
		run(2);
		CHECK(scale() == 1.5, "the window is at %.2f", scale());
		pictures = all + "-150";
		check("150 %");
		CHECK(scaled(1.5), "%ux%u was %ux%u", w, h, w100, h100);
		resize(1333, 901); // keeps an odd size
		const auto oddW = w, oddH = h;
		run(0.5);
		check("150 %, odd");
		CHECK(w == oddW && h == oddH, "%ux%u was %ux%u", w, h, oddW, oddH);
		close();
		run(0.3);
		open();
		CHECK(scaled(1.5), "opens at %ux%u, was %ux%u", w, h, w100, h100); // at once: the hosted plugin is loaded and knows its size
		settle("opened at 150 %");
		CHECK(scaled(1.5), "%ux%u was %ux%u", w, h, w100, h100);
		pictures = all + "-150-new";
		check("opened at 150 %");
		CHECK(setDisplayScale(100));
		run(2);
		CHECK(scaled(1), "back to %ux%u", w, h);
		pictures = all;
		check("100 % again");
	}
#endif
	// some hosts destroy their window, and ours in it, before they tell the plugin
	closeWindow();
	gui->hide(plugin);
	gui->destroy(plugin);
	run(0.5);
	std::fprintf(stderr, "closed after its window\n");
	open();
	settle("open a third time");
	closeWindow();
	run(0.5); // and the plugin's timers go on meanwhile
	gui->destroy(plugin);
	run(0.5);
	std::fprintf(stderr, "closed long after its window\n");
#if !defined(_WIN32)
	{ // GTK's events are those of all instances: one's timers must not trip over the other's window
		static clap_host second = host;
		second.host_data = &instances[1];
		instances[1].plugin = factory->create_plugin(factory, &second, descriptor->id);
		CHECK(instances[1].plugin && instances[1].plugin->init(instances[1].plugin));
		::Window windows[2]{};
		auto use = [&](int i) {
			windows[current - instances] = window;
			current = &instances[i];
			plugin = current->plugin;
			window = windows[i];
			gui->get_size(plugin, &w, &h);
		};
		open();
		settle("the first of two");
		use(1);
		open();
		settle("the second of two");
		for (int gone : {0, 1}) {
			use(gone);
			closeWindow();
			run(2);
			std::fprintf(stderr, "window %d is gone, the timers of both went on\n", gone);
			use(1 - gone);
			check("the other one");
			use(gone);
			gui->hide(plugin);
			gui->destroy(plugin);
			run(0.5);
			open();
			settle("open beside the other one");
			check("open beside the other one");
		}
		for (int i : {0, 1}) {
			use(i);
			close();
			run(0.3);
		}
	}
#endif
	for (auto &i : instances) {
		if (i.plugin) i.plugin->destroy(i.plugin);
		CHECK(i.timers.empty(), "%zu timers are left", i.timers.size());
		i.plugin = nullptr;
	}
	std::puts("ok");
	std::fflush(stdout);
	std::_Exit(0);
}
