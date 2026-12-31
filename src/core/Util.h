#pragma once
// Small shared helpers for the Plugin Circuit core: SHA-256, gzip+tar extraction, HTTP, paths.
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace plugincircuit {

namespace fs = std::filesystem;

// Paths as UTF-8 text, for wclap-bridge, Wasmtime and people. fs::path::string() would be in the user's code page on
// Windows, and throws for names that page doesn't have.
inline std::string utf8(const fs::path &path) {
	const auto s = path.u8string();
	return {reinterpret_cast<const char *>(s.data()), s.size()};
}
// Throws on Windows if it isn't UTF-8.
inline fs::path fromUtf8(std::string_view text) { return fs::path(std::u8string(reinterpret_cast<const char8_t *>(text.data()), text.size())); }
// A variable of the process, "" without one. On Windows std::getenv() would be this module's copy from when it was loaded.
std::string environment(const char *name);
// The system's text for an error, as UTF-8 too: on Windows it comes in the user's code page.
std::string errorText(const std::error_code &error);

// --- SHA-256 ---------------------------------------------------------------------------
std::string sha256Hex(const void *data, size_t size);
std::string sha256HexOfFile(const fs::path &file); // "" on read error

// --- gzip + ustar ----------------------------------------------------------------------
// Extracts a .tar.gz held in memory into `destDir` (created). Rejects links and names that could lead
// out of it, or that one of our systems can't have as they are.
// Returns "" on success, else an error message.
std::string extractTarGz(const std::vector<uint8_t> &gz, const fs::path &destDir);
// Finds the directory holding module.wasm (destDir itself or a nested folder). Empty path if none.
fs::path findWclapRoot(const fs::path &dir);

// --- HTTP ------------------------------------------------------------------------------
// Requests to the store carry the invite, if there is one (core/Invite.h).
struct HttpResult {
	long status = 0;
	std::vector<uint8_t> body;
	std::string error; // transport error (empty when a response arrived)
	bool ok() const { return error.empty() && status >= 200 && status < 300; }
	std::string text() const { return {body.begin(), body.end()}; }
};
// progress(received, total) is called on worker threads, also while nothing arrives; return false to cancel. total may
// be 0 (unknown).
using HttpProgress = std::function<bool(uint64_t received, uint64_t total)>;
// Small resources (JSON) into memory.
HttpResult httpGetString(const std::string &url, long timeoutSeconds = 15);
HttpResult httpPostString(const std::string &url, const std::string &json, long timeoutSeconds = 15);
// Large payloads into a file, resuming a partial file when present. `body` stays empty.
HttpResult httpDownload(const std::string &url, const fs::path &destination, const HttpProgress &progress = {},
                        long timeoutSeconds = 120);
std::string urlEncode(const std::string &s);

// --- paths -----------------------------------------------------------------------------
struct Paths {
	static fs::path root();                                // ~/Library/Application Support/PluginCircuit
	static fs::path packages() { return root() / "packages"; } // <sha256>/ extracted bundles
	static fs::path compiled() { return root() / "compiled"; } // Wasmtime's compile cache (PackageCache)
	static fs::path pluginData(const std::string &packageId); // presets/cache/var for one package
	static std::string apiBase();                          // PLUGINCIRCUIT_API env or the build's PLUGINCIRCUIT_STORE_URL
};

} // namespace plugincircuit
