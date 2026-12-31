#include "core/Util.h"

#include <cstdlib>

#if defined(_WIN32)
#	ifndef NOMINMAX
#		define NOMINMAX
#	endif
#	include <windows.h>
#endif

#if defined(PLUGINCIRCUIT_NO_STORE)
#	error "A release needs the store's address: configure with -DPLUGINCIRCUIT_STORE_URL=https://..."
#endif

namespace plugincircuit {

std::string environment(const char *name) {
#if defined(_WIN32)
	std::string value(256, '\0');
	for (;;) {
		const DWORD size = GetEnvironmentVariableA(name, value.data(), DWORD(value.size()));
		const bool fits = size < value.size();
		value.resize(size);
		if (fits) return value;
	}
#else
	const char *value = std::getenv(name);
	return value ? value : "";
#endif
}

std::string errorText(const std::error_code &error) {
#if defined(_WIN32)
	const auto text = error.message(); // FormatMessageA's
	std::wstring wide(text.size(), L'\0'); // never more characters than bytes
	wide.resize(size_t(MultiByteToWideChar(CP_ACP, 0, text.data(), int(text.size()), wide.data(), int(wide.size()))));
	std::string out(wide.size() * 3, '\0');
	out.resize(size_t(WideCharToMultiByte(CP_UTF8, 0, wide.data(), int(wide.size()), out.data(), int(out.size()), nullptr, nullptr)));
	return out;
#else
	return error.message();
#endif
}

// The per-user data folder: macOS ~/Library/Application Support/Plugin Circuit, Windows %APPDATA%\Plugin Circuit,
// Linux $XDG_DATA_HOME/plugin-circuit (default ~/.local/share). PLUGINCIRCUIT_HOME overrides it (tests, the SDK).
fs::path Paths::root() {
#if defined(_WIN32)
	// wide: a user name with non-ASCII characters survives (the narrow environment is the ANSI code page)
	if (const wchar_t *override = _wgetenv(L"PLUGINCIRCUIT_HOME")) return fs::path(override);
	if (const wchar_t *appData = _wgetenv(L"APPDATA")) return fs::path(appData) / L"Plugin Circuit";
	if (const wchar_t *profile = _wgetenv(L"USERPROFILE")) return fs::path(profile) / L"AppData" / L"Roaming" / L"Plugin Circuit";
	return fs::temp_directory_path() / "Plugin Circuit";
#else
	if (const char *override = std::getenv("PLUGINCIRCUIT_HOME")) return fs::path(override);
	const char *home = std::getenv("HOME");
#	if defined(__APPLE__)
	return fs::path(home ? home : "/tmp") / "Library" / "Application Support" / "Plugin Circuit";
#	else
	if (const char *xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg) return fs::path(xdg) / "plugin-circuit";
	return fs::path(home ? home : "/tmp") / ".local" / "share" / "plugin-circuit";
#	endif
#endif
}

fs::path Paths::pluginData(const std::string &packageId) {
	std::string safe;
	for (char c : packageId) safe += (isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.') ? c : '_';
	return root() / "data" / (safe.empty() ? "unknown" : safe);
}

std::string Paths::apiBase() {
	if (const char *env = std::getenv("PLUGINCIRCUIT_API")) {
		std::string s = env;
		while (!s.empty() && s.back() == '/') s.pop_back();
		if (!s.empty()) return s;
	}
	return PLUGINCIRCUIT_STORE;
}

} // namespace plugincircuit
