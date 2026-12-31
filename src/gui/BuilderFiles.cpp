#include "gui/BuilderFiles.h"

#include "core/Util.h"

#include <Platform.h> // the breadboard repo's: where our binary is

#include <algorithm>
#include <fstream>
#include <iterator>
#include <random>

namespace plugincircuit::builder {

using Resource = choc::ui::WebView::Options::Resource;

std::string makeToken() {
	std::random_device random;
	std::string token;
	for (int i = 0; i < 8; ++i) {
		char part[9];
		std::snprintf(part, sizeof(part), "%08x", unsigned(random()));
		token += part;
	}
	return token;
}

void insertToken(std::vector<uint8_t> &html, std::string_view place, const std::string &token) {
	const auto at = std::search(html.begin(), html.end(), place.begin(), place.end());
	if (at != html.end()) html.insert(html.erase(at, at + std::ptrdiff_t(place.size())), token.begin(), token.end());
}

static const char *mimeType(const fs::path &file) {
	const auto ext = file.extension();
	if (ext == ".html") return "text/html";
	if (ext == ".js") return "text/javascript";
	if (ext == ".css") return "text/css";
	if (ext == ".wasm") return "application/wasm";
	return "application/octet-stream";
}

static std::optional<Resource> read(const fs::path &file) {
	std::ifstream in(file, std::ios::binary);
	if (!in) return {};
	Resource r;
	r.data.assign(std::istreambuf_iterator<char>(in), {});
	r.mimeType = mimeType(file);
	return r;
}

std::optional<Resource> file(const std::string &path, const std::string &token) {
	static constexpr std::string_view kFolder = "/build/";
	if (path.rfind(kFolder, 0) != 0) return {};
	fs::path relative;
	try {
		relative = fromUtf8(std::string_view(path).substr(kFolder.size())).lexically_normal();
	} catch (const std::exception &) { // Windows: not UTF-8
		return {};
	}
	if (relative.empty() || relative.has_root_path() || *relative.begin() == "..") return {};
	// the user's own build of Faust goes first: replaceable without touching our signed bundle
	if (*relative.begin() == "faust")
		if (auto own = read(Paths::root() / "breadboard" / relative)) return own;
	auto found = read(breadboard::platform::resources() / relative);
	if (found && relative == "index.html") insertToken(found->data, "BREADBOARD_TOKEN", token);
	return found;
}

} // namespace plugincircuit::builder
