// The editor's Linux part (X11, WebKitGTK): a GtkPlug in the host's window holding our CHOC WebView and, above it, a plain
// X11 window for the inner plugin's GUI. The host's event loop isn't GTK's, so its timer (clap.timer-support) runs ours:
// PluginCircuitPlugin calls pump(). Wayland desktops embed plugins through XWayland. The logic is in EditorCore.cpp.
#include "gui/EditorCore.h"

#include "plugin/PluginCircuitPlugin.h"

#include <gdk/gdkx.h>
#include <gtk/gtk.h>
#include <gtk/gtkx.h>
#include <webkit2/webkit2.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace plugincircuit {

const char *EditorCore::windowApi() { return CLAP_WINDOW_API_X11; }

namespace {

constexpr unsigned long kBackground = 0x151b24; // the header's colour, behind everything

// X errors in here are ignored: a host may destroy its window, and ours in it, before it tells us, and GTK ends the whole
// process at an error nobody expects. At the end the server has done everything, so nothing of ours arrives after the
// host's next step.
struct Trap {
	GdkDisplay *const display = gdk_display_get_default();
	Trap() { gdk_x11_display_error_trap_push(display); }
	~Trap() {
		XSync(GDK_DISPLAY_XDISPLAY(display), False);
		gdk_x11_display_error_trap_pop_ignored(display);
	}
};

// If the host has destroyed the window, GTK mustn't hear of it: it would free what is ours to close.
bool exists(GtkWidget *plug) {
	GdkDisplay *display = gdk_display_get_default();
	GdkWindow *window = gtk_widget_get_window(plug);
	if (!window) return false;
	XWindowAttributes attributes;
	gdk_x11_display_error_trap_push(display);
	const bool found = XGetWindowAttributes(GDK_DISPLAY_XDISPLAY(display), GDK_WINDOW_XID(window), &attributes);
	gdk_x11_display_error_trap_pop_ignored(display);
	return found;
}

class LinuxEditor final : public EditorCore {
public:
	using EditorCore::EditorCore;

	bool setParent(const clap_window *window) override {
		if (!window || std::strcmp(window->api, CLAP_WINDOW_API_X11) != 0 || !window->x11 || !container) return false;
		GtkWidget *plug = gtk_plug_new(::Window(window->x11));
		gtk_window_set_default_size(GTK_WINDOW(plug), int(width), int(height));
		gtk_container_remove(GTK_CONTAINER(container), webView()); // `web` holds it
		gtk_container_add(GTK_CONTAINER(plug), webView());
		gtk_widget_realize(plug);
		XReparentWindow(display(), holder, GDK_WINDOW_XID(gtk_widget_get_window(plug)), 0, int(Editor::headerHeight));
		gtk_widget_destroy(container);
		container = plug;
		isParented = true;
		// Hosts give us plain X11 windows that don't speak XEmbed: showing ours and bringing the keyboard to it, which that
		// protocol leaves to the host, is up to us
		g_signal_connect(webView(), "button-press-event", G_CALLBACK(+[](GtkWidget *, GdkEvent *, gpointer self) -> gboolean {
			                 static_cast<LinuxEditor *>(self)->takeKeyboard();
			                 return FALSE;
		                 }),
		                 this);
		// By GTK, if it hears that the host destroyed the window. It would destroy our page as well.
		g_signal_connect(plug, "destroy", G_CALLBACK(+[](GtkWidget *, gpointer self) { static_cast<LinuxEditor *>(self)->forgetWindow(); }), this);
		g_signal_connect(plug, "size-allocate", G_CALLBACK(+[](GtkWidget *, GdkRectangle *, gpointer self) { static_cast<LinuxEditor *>(self)->hostResized(); }), this);
		gtk_widget_show_all(plug);
		setVisible(true);
		sizeContainer({width, height});
		layout();
		return true;
	}
	void shutdown() override {
		const Trap trap;
		EditorCore::shutdown();
	}
	void setVisible(bool visible) override {
		if (!parented()) return;
		const Trap trap; // hidden as the first step of closing
		(visible ? XMapWindow : XUnmapWindow)(display(), id());
		XFlush(display());
	}
	bool windowGone() const override { return gone || (parented() && !exists(container)); }
	void pump() override {
		// inside a GLib loop (the standalone app's, or a GTK host's) everything runs without our help
		if (g_main_depth() > 0 || windowGone()) return;
		const Trap trap; // the events are those of all instances, and another one's window may be gone
		for (int i = 0; i < 200 && g_main_context_iteration(nullptr, FALSE); ++i) {}
	}

protected:
	GtkWidget *container = nullptr; // an offscreen window until the host names its parent, then a GtkPlug
	::Window holder = 0;
	bool isParented = false;
	bool gone = false; // the host destroyed the window and hasn't closed us yet

	void forgetWindow() {
		auto *plug = std::exchange(container, nullptr);
		g_signal_handlers_disconnect_by_data(plug, this);
		if (web) gtk_container_remove(GTK_CONTAINER(plug), webView());
		isParented = false;
		holder = 0; // it was in that window
		gone = true;
	}

	GtkWidget *webView() const { return static_cast<GtkWidget *>(web->getViewHandle()); }
	::Window id() const { return GDK_WINDOW_XID(gtk_widget_get_window(container)); }
	static Display *display() { return GDK_DISPLAY_XDISPLAY(gdk_display_get_default()); }

	bool createViews() override {
		if (!GDK_IS_X11_DISPLAY(gdk_display_get_default())) return false;
		const GdkRGBA background{0x15 / 255.0, 0x1b / 255.0, 0x24 / 255.0, 1};
		webkit_web_view_set_background_color(WEBKIT_WEB_VIEW(webView()), &background);
		container = gtk_offscreen_window_new();
		gtk_window_set_default_size(GTK_WINDOW(container), int(width), int(height));
		gtk_container_add(GTK_CONTAINER(container), webView());
		gtk_widget_show_all(container);
		holder = XCreateSimpleWindow(display(), DefaultRootWindow(display()), 0, 0, std::max(1u, width), std::max(1u, height - Editor::headerHeight), 0, 0, kBackground);
		return true;
	}
	void destroyViews() override {
		if (holder) XDestroyWindow(display(), holder);
		if (container) {
			g_signal_handlers_disconnect_by_data(container, this);
			gtk_widget_destroy(container);
		}
		container = nullptr;
		holder = 0;
		isParented = gone = false;
		pump(); // the windows go now, before the host closes its own
	}
	void webGoes() override {
		if (container && web) gtk_container_remove(GTK_CONTAINER(container), webView());
	}

	void *innerParent() override { return reinterpret_cast<void *>(uintptr_t(holder)); }
	bool parented() const override { return container && isParented; }
	layout::Size containerSize() const override { return sizeOf(id()); }
	void sizeContainer(layout::Size size) override {
		const auto [w, h] = size;
		if (!parented() || containerSize() == layout::Size{w, h}) return;
		gtk_window_resize(GTK_WINDOW(container), int(w), int(h));
		gdk_window_resize(gtk_widget_get_window(container), int(w), int(h));
	}
	void placeWeb(uint32_t, uint32_t) override {} // it fills the container
	void placeHolder(const layout::Frame &area, bool visible) override {
		if (!parented()) return;
		XMoveResizeWindow(display(), holder, int(area.x), int(area.y), std::max(1u, unsigned(area.w)), std::max(1u, unsigned(area.h)));
		(visible ? XMapRaised : XUnmapWindow)(display(), holder); // above the webview
		XFlush(display());
	}

	static layout::Size sizeOf(::Window window) {
		::Window root;
		int x, y;
		unsigned w = 0, h = 0, border, depth;
		XGetGeometry(display(), window, &root, &x, &y, &w, &h, &border, &depth);
		return {w, h};
	}
	std::vector<::Window> innerViews() const {
		::Window root, parent, *children = nullptr;
		unsigned n = 0;
		std::vector<::Window> views;
		if (!holder) return views;
		if (XQueryTree(display(), holder, &root, &parent, &children, &n)) views.assign(children, children + n);
		if (children) XFree(children);
		return views;
	}
	// A WCLAP's webview GUI, made by wclap-bridge in this process: a GtkPlug with a WebKitWebView
	static WebKitWebView *webViewIn(::Window window) {
		GdkWindow *known = gdk_x11_window_lookup_for_display(gdk_display_get_default(), window);
		gpointer widget = nullptr;
		if (known) gdk_window_get_user_data(known, &widget);
		if (!widget || !GTK_IS_PLUG(widget)) return nullptr;
		GtkWidget *child = gtk_bin_get_child(GTK_BIN(widget));
		return child && WEBKIT_IS_WEB_VIEW(child) ? WEBKIT_WEB_VIEW(child) : nullptr;
	}

	// As on macOS: a fixed-size webview GUI is scaled to the area with page zoom, anything else centred at its own size
	void placeInnerViews(const layout::Frame &area, bool resizable, layout::Size own) override {
		for (const auto view : innerViews()) {
			auto *page = resizable ? nullptr : webViewIn(view);
			const auto f = layout::placeInner(area, resizable ? own : sizeOf(view), {innerW, innerH}, page != nullptr);
			if (page) webkit_web_view_set_zoom_level(page, f.zoom);
			XMoveResizeWindow(display(), view, int(f.x), int(f.y), std::max(1u, unsigned(f.w)), std::max(1u, unsigned(f.h)));
		}
		XFlush(display());
	}
	bool innerIsZoomableWebview() override {
		const auto views = innerViews();
		return !views.empty() && webViewIn(views.front());
	}

	void openUrl(const std::string &url) override { g_app_info_launch_default_for_uri(url.c_str(), nullptr, nullptr); }
	void showFile(const std::filesystem::path &file) override { // its folder
		if (char *uri = g_filename_to_uri(file.parent_path().c_str(), nullptr, nullptr)) {
			openUrl(uri);
			g_free(uri);
		}
	}

	void takeKeyboard() {
		if (!parented()) return;
		XSetInputFocus(display(), id(), RevertToParent, CurrentTime);
		for (const long message : {1L /* XEMBED_WINDOW_ACTIVATE */, 4L /* XEMBED_FOCUS_IN */}) {
			XEvent e{};
			e.xclient.type = ClientMessage;
			e.xclient.window = id();
			e.xclient.message_type = XInternAtom(display(), "_XEMBED", False);
			e.xclient.format = 32;
			e.xclient.data.l[0] = CurrentTime;
			e.xclient.data.l[1] = message;
			XSendEvent(display(), id(), False, NoEventMask, &e);
		}
		XFlush(display());
		gtk_widget_grab_focus(webView());
	}

	// PLUGINCIRCUIT_SNAPSHOT=<file.png>: the editor as the screen shows it
	void debugSnapshot(const std::string &path) override {
		if (!parented()) return;
		const auto size = containerSize();
		int x = 0, y = 0;
		::Window child;
		XTranslateCoordinates(display(), id(), DefaultRootWindow(display()), 0, 0, &x, &y, &child);
		if (GdkPixbuf *shot = gdk_pixbuf_get_from_window(gdk_get_default_root_window(), x, y, int(size.w), int(size.h))) {
			gdk_pixbuf_save(shot, path.c_str(), "png", nullptr, nullptr);
			g_object_unref(shot);
		}
	}
};

} // namespace

std::unique_ptr<EditorCore> EditorCore::make(PluginCircuitPlugin &plugin) {
	gdk_set_allowed_backends("x11");
	if (!gtk_init_check(nullptr, nullptr)) return nullptr;
	return std::make_unique<LinuxEditor>(plugin);
}

} // namespace plugincircuit
