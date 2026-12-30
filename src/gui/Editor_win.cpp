// The editor's Windows part (Win32): a child window in the host's HWND holding our CHOC WebView (WebView2) and,
// above it, a holder window for the inner plugin's GUI. The logic is in EditorCore.cpp and counts in CSS pixels;
// windows here are in real ones. WebView2 draws its pages for the DPI of our window, so that is our scale, too.
#include "gui/EditorCore.h"

#include "plugin/PluginCircuitPlugin.h"

#ifndef NOMINMAX
#	define NOMINMAX
#endif
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>

namespace plugincircuit {

const char *EditorCore::windowApi() { return CLAP_WINDOW_API_WIN32; }

namespace {

std::wstring widen(const std::string &s) {
	if (s.empty()) return {};
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
	std::wstring w(size_t(n), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
	return w;
}

HINSTANCE thisModule() {
	HMODULE m = nullptr;
	GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
	                   reinterpret_cast<LPCWSTR>(&thisModule), &m);
	return m;
}

// Make a window a child of `parent` (CHOC creates its WebView2 host as a hidden popup).
void adopt(HWND child, HWND parent) {
	auto style = GetWindowLongPtrW(child, GWL_STYLE);
	style = (style & ~LONG_PTR(WS_POPUP)) | LONG_PTR(WS_CHILD | WS_CLIPSIBLINGS);
	SetWindowLongPtrW(child, GWL_STYLE, style);
	SetParent(child, parent);
	SetWindowPos(child, nullptr, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

class WinEditor;

// WebView2's controls of a page in this process, ours or a hosted plugin's (wclap-bridge pins two copies of CHOC, alike
// in their Windows part; editor-window-* fails if that changes): CHOC keeps them private, in the object it leaves with
// its window. An explicit instantiation may name private members.
template <class Class, class Type>
Class *ownerOf(Type Class::*);
ICoreWebView2Controller *controllerIn(LONG_PTR chocPage);
template <auto controller>
struct ChocPage {
	friend ICoreWebView2Controller *controllerIn(LONG_PTR page) { return reinterpret_cast<decltype(ownerOf(controller))>(page)->*controller; }
};
template struct ChocPage<&choc::ui::WebView::Pimpl::coreWebViewController>;

bool isPage(HWND h) {
	wchar_t name[64] = {};
	GetClassNameW(h, name, 64);
	return std::wcsncmp(name, L"CHOCWebView", 11) == 0;
}
// nullptr until WebView2 has started
ICoreWebView2Controller *controllerOf(HWND page) {
	const auto object = GetWindowLongPtrW(page, GWLP_USERDATA);
	return object ? controllerIn(object) : nullptr;
}

constexpr UINT_PTR kZoomTimer = 1; // the container's
constexpr UINT kAskForSize = WM_APP + 1; // to the container, with width and height

// One window class for the container and the holder; the container reports its size changes.
struct WindowClass {
	static constexpr const wchar_t *name = L"PluginCircuitEditorWindow";
	WindowClass() {
		WNDCLASSEXW wc{};
		wc.cbSize = sizeof(wc);
		wc.lpfnWndProc = proc;
		wc.hInstance = thisModule();
		wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)) /* IDC_ARROW */;
		wc.hbrBackground = CreateSolidBrush(RGB(0x15, 0x1b, 0x24)); // the header's colour, behind everything
		wc.lpszClassName = name;
		RegisterClassExW(&wc); // fails harmlessly if another instance in this module registered it
	}
	static LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM wp, LPARAM lp);
};

class WinEditor final : public EditorCore {
public:
	using EditorCore::EditorCore;

	bool setParent(const clap_window *window) override {
		if (!window || std::strcmp(window->api, CLAP_WINDOW_API_WIN32) != 0 || !window->win32 || !container) return false;
		const double told = scale();
		adopt(container, (HWND)window->win32);
		isParented = true;
		// not the monitor the host said: ask once it is done, it may repeat the old size first
		if (scale() != told) PostMessageW(container, kAskForSize, width, height);
		sizeContainer(sizeForHost());
		ShowWindow(container, SW_SHOWNA);
		layout();
		return true;
	}
	// Only until we have a window there: then its DPI counts, as for the pages
	bool setScale(double scale) override {
		if (scale > 0) hostScale = scale;
		return true;
	}
	void setVisible(bool visible) override {
		if (container) ShowWindow(container, visible ? SW_SHOWNA : SW_HIDE);
	}

	void containerResized() { hostResized(); }
	// another monitor, or another setting there: the same size in our units, unless the host has seen to it
	void scaleChanged() {
		if (!parented()) return;
		if (containerSize() == layout::Size{width, height}) layout();
		else requestSize(width, height);
	}
	void askForSize(uint32_t w, uint32_t h) { requestSize(w, h); }
	void zoomAgain() {
		KillTimer(container, kZoomTimer);
		layout();
	}

protected:
	HWND container = nullptr, holder = nullptr;
	bool isParented = false, placing = false;
	double hostScale = 0;

	bool createViews() override {
		static WindowClass windowClass;
		// a hidden popup until the host parents it (setParent turns it into a child)
		container = CreateWindowExW(0, WindowClass::name, L"Plugin Circuit", WS_POPUP | WS_CLIPCHILDREN, 0, 0, int(width),
		                            int(height), nullptr, nullptr, thisModule(), nullptr);
		if (!container) return false;
		SetWindowLongPtrW(container, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
		HWND webWindow = (HWND)web->getViewHandle();
		adopt(webWindow, container);
		ShowWindow(webWindow, SW_SHOWNA);
		holder = CreateWindowExW(0, WindowClass::name, L"", WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, int(Editor::headerHeight),
		                         int(width), int(height - Editor::headerHeight), container, nullptr, thisModule(), nullptr);
		if (!holder) return false;
		SetWindowPos(holder, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); // above the webview
		return true;
	}

	void destroyViews() override {
		if (container) SetWindowLongPtrW(container, GWLP_USERDATA, 0);
		if (holder) DestroyWindow(holder);
		if (container) DestroyWindow(container);
		holder = container = nullptr;
		isParented = false;
	}

	void *innerParent() override { return holder; }
	bool parented() const override { return container && isParented; }
	double scale() const override {
		if (!parented() && hostScale > 0) return hostScale;
		const UINT dpi = container ? GetDpiForWindow(container) : 0;
		return dpi ? dpi / double(USER_DEFAULT_SCREEN_DPI) : 1;
	}
	int pixels(double units) const { return int(std::lround(units * scale())); }
	SIZE clientSize() const {
		RECT r{};
		GetClientRect(container, &r);
		return {r.right, r.bottom};
	}
	layout::Size containerSize() const override {
		const SIZE s = clientSize();
		return layout::fromHost({uint32_t(s.cx), uint32_t(s.cy)}, scale());
	}
	void sizeContainer(layout::Size s) override {
		if (container) SetWindowPos(container, nullptr, 0, 0, int(s.w), int(s.h), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
	}
	void placeWeb(uint32_t, uint32_t) override {
		// CHOC's window procedure fits the WebView2 controller to its window on WM_SIZE
		const SIZE s = clientSize(); // all of it, whatever rounding made of our size
		SetWindowPos((HWND)web->getViewHandle(), nullptr, 0, 0, s.cx, s.cy, SWP_NOZORDER | SWP_NOACTIVATE);
	}
	void placeHolder(const layout::Frame &area, bool visible) override {
		const SIZE s = clientSize();
		const int top = pixels(area.y), bottom = keyboardOpen() ? pixels(area.y + area.h) : int(s.cy);
		SetWindowPos(holder, HWND_TOP, 0, top, s.cx, std::max(0, bottom - top), SWP_NOACTIVATE);
		ShowWindow(holder, visible ? SW_SHOWNA : SW_HIDE);
	}

	std::vector<HWND> innerViews() const {
		std::vector<HWND> views;
		for (HWND c = GetWindow(holder, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) views.push_back(c);
		return views;
	}

	// The bridge sizes its page's window in CSS pixels, taken for real ones: only our layout may size it.
	void innerGuiShown() override {
		for (HWND v : innerViews()) SetWindowSubclass(v, innerProc, 0, DWORD_PTR(this));
	}
	static LRESULT CALLBACK innerProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR self) {
		if (msg == WM_WINDOWPOSCHANGING && !reinterpret_cast<WinEditor *>(self)->placing)
			reinterpret_cast<WINDOWPOS *>(lp)->flags |= SWP_NOSIZE | SWP_NOMOVE;
		if (msg == WM_NCDESTROY) RemoveWindowSubclass(h, innerProc, id);
		return DefSubclassProc(h, msg, wp, lp);
	}

	// As on macOS: a fixed-size webview GUI is scaled to the area with page zoom, anything else centred at its own size
	void placeInnerViews(const layout::Frame &area, bool resizable, layout::Size own) override {
		placing = true;
		for (HWND v : innerViews()) {
			const bool scalable = !resizable && isPage(v);
			const auto f = layout::placeInner(area, own, {innerW, innerH}, scalable);
			SetWindowPos(v, nullptr, pixels(f.x), pixels(f.y), pixels(f.w), pixels(f.h), SWP_NOZORDER | SWP_NOACTIVATE);
			if (!scalable) continue;
			if (auto *controller = controllerOf(v)) controller->put_ZoomFactor(f.zoom);
			else SetTimer(container, kZoomTimer, 50, nullptr); // again once it has started
		}
		placing = false;
	}

	bool innerIsZoomableWebview() override {
		const auto views = innerViews();
		return !views.empty() && isPage(views.front());
	}

	void openUrl(const std::string &url) override {
		ShellExecuteW(nullptr, L"open", widen(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
	}
	void showFile(const std::filesystem::path &file) override {
		ShellExecuteW(nullptr, L"open", L"explorer.exe", (L"/select,\"" + file.wstring() + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
	}
};

LRESULT CALLBACK WindowClass::proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
	if (auto *editor = reinterpret_cast<WinEditor *>(GetWindowLongPtrW(h, GWLP_USERDATA))) {
		if (msg == WM_SIZE) editor->containerResized();
		if (msg == WM_DPICHANGED_AFTERPARENT) editor->scaleChanged();
		if (msg == WM_TIMER && wp == kZoomTimer) editor->zoomAgain();
		if (msg == kAskForSize) editor->askForSize(uint32_t(wp), uint32_t(lp));
	}
	if (msg == WM_ERASEBKGND) { // the class brush, without flicker from the default handling
		RECT r{};
		GetClientRect(h, &r);
		FillRect((HDC)wp, &r, (HBRUSH)GetClassLongPtrW(h, GCLP_HBRBACKGROUND));
		return 1;
	}
	return DefWindowProcW(h, msg, wp, lp);
}

} // namespace

std::unique_ptr<EditorCore> EditorCore::make(PluginCircuitPlugin &plugin) { return std::make_unique<WinEditor>(plugin); }

} // namespace plugincircuit
