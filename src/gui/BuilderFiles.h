#pragma once
// The Build view's page and the Faust compiler: files next to the plugin, not linked in. Faust (LGPL-2.1) stays separate
// and replaceable.
#include <choc/gui/choc_WebView.h>
#if defined(__linux__) // X11's macros, which came with it
#	undef Bool
#	undef None
#	undef Status
#endif

#include <optional>
#include <string>
#include <vector>

namespace plugincircuit::builder {

std::string makeToken();
void insertToken(std::vector<uint8_t> &html, std::string_view place, const std::string &token);
// `path` as the page asks for it, "/build/..."
std::optional<choc::ui::WebView::Options::Resource> file(const std::string &path, const std::string &token);

} // namespace plugincircuit::builder
