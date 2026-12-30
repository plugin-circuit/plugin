#include "core/Support.h"

#include "core/Catalog.h"
#include "core/CatalogHealth.h"
#include "core/Invite.h"
#include "core/PackageCache.h"
#include "core/Settings.h"

#include <choc/text/choc_JSON.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iterator>
#include <mutex>

#if defined(__APPLE__)
#	include <sys/sysctl.h>
#	include <unistd.h>
#elif defined(_WIN32)
#	include <process.h>
#else
#	include <sys/utsname.h>
#	include <unistd.h>
#endif

namespace plugincircuit::support {

namespace {
constexpr uintmax_t kMostBytes = 512 * 1024; // then a new file; the one before stays
constexpr size_t kLongestLine = 2000;

std::mutex mutex;
std::string lastLine;

fs::path logFile() { return Paths::root() / "logs" / "plugin-circuit.log"; }
fs::path olderLog() { return Paths::root() / "logs" / "plugin-circuit.1.log"; }

std::string now(const char *format) {
	const auto t = std::time(nullptr);
	std::tm parts{};
#if defined(_WIN32)
	localtime_s(&parts, &t);
#else
	localtime_r(&t, &parts);
#endif
	char out[40];
	return {out, std::strftime(out, sizeof(out), format, &parts)};
}

int process() {
#if defined(_WIN32)
	return _getpid();
#else
	return int(getpid());
#endif
}

std::string systemName() {
#if defined(__APPLE__)
	auto value = [](const char *name) {
		char text[128] = "";
		size_t size = sizeof(text) - 1;
		return sysctlbyname(name, text, &size, nullptr, 0) == 0 ? std::string(text) : std::string("?");
	};
	return "macOS " + value("kern.osproductversion") + " (" + value("kern.osversion") + "), " + value("machdep.cpu.brand_string") + ", " + value("hw.model");
#elif defined(_WIN32)
	return "Windows";
#else
	utsname u{};
	return uname(&u) == 0 ? std::string(u.sysname) + " " + u.release + ", " + u.machine : std::string("Linux");
#endif
}

bool wordChar(char c) { return isalnum((unsigned char)c) || c == '_' || c == '-'; }

void replaceAll(std::string &text, const std::string &what, const std::string &with) {
	if (what.empty()) return;
	for (size_t at = 0; (at = text.find(what, at)) != std::string::npos; at += with.size()) text.replace(at, what.size(), with);
}

// what follows `mark`, up to the first character `ends` says no to
template <typename F> void hideAfter(std::string &text, const std::string &mark, const std::string &with, F &&belongs) {
	for (size_t at = 0; (at = text.find(mark, at)) != std::string::npos;) {
		size_t end = at + mark.size();
		while (end < text.size() && belongs(text[end])) ++end;
		text.replace(at, end - at, with);
		at += with.size();
	}
}

// an invite, however it was typed: PC and 25 characters, with dashes and spaces anywhere
void hideInvites(std::string &text) {
	for (size_t at = 0; at + 1 < text.size(); ++at) {
		if (toupper((unsigned char)text[at]) != 'P' || toupper((unsigned char)text[at + 1]) != 'C' || (at && isalnum((unsigned char)text[at - 1]))) continue;
		size_t end = at + 2;
		int found = 0;
		for (; end < text.size() && found < 25; ++end) {
			if (isalnum((unsigned char)text[end])) ++found;
			else if (text[end] != '-' && text[end] != ' ') break;
		}
		// 25 characters in a row, or in groups: not a sentence that starts with "PC"
		if (found == 25 && std::count(text.begin() + long(at), text.begin() + long(end), ' ') <= 5 && (end == text.size() || !isalnum((unsigned char)text[end])))
			text.replace(at, end - at, "<invite>");
	}
}
} // namespace

std::string version() { return PLUGINCIRCUIT_CORE_VERSION " (" PLUGINCIRCUIT_COMMIT ")"; }

std::string clean(std::string text) {
	const auto root = utf8(Paths::root());
	replaceAll(text, root, "<data>");
	replaceAll(text, urlEncode(root), "<data>");
	hideInvites(text);
	hideAfter(text, "pcp_", "<token>", wordChar);
	hideAfter(text, "access=", "access=<token>", [](char c) { return c != '&' && c != ' ' && c != '"' && c != '\n'; });
	hideAfter(text, "Bearer ", "Bearer <token>", [](char c) { return !isspace((unsigned char)c) && c != '"'; });
	// a path may have spaces: everything up to a quote, a bracket or the end of the line goes
	const auto inPath = [](char c) { return c != '"' && c != '\'' && c != '\n' && c != '<' && c != '>' && c != ')' && c != ']' && c != ',' && c != ';'; };
	for (const char *start : {"file://", "/Users/", "/Volumes/", "/home/", "/private/", "/var/folders/", "/tmp/", "~/", "%2FUsers%2F", "%2FVolumes%2F"}) hideAfter(text, start, "<path>", inPath);
	for (size_t at = 0; (at = text.find(":\\", at)) != std::string::npos;) { // C:\...
		if (at == 0 || !isalpha((unsigned char)text[at - 1])) {
			++at;
			continue;
		}
		size_t end = at;
		while (end < text.size() && inPath(text[end])) ++end;
		text.replace(at - 1, end - at + 1, "<path>");
	}
	return text;
}

void log(const std::string &source, const std::string &message) {
	auto line = clean(source + ": " + message);
	std::replace_if(line.begin(), line.end(), [](unsigned char c) { return c < 32; }, ' ');
	if (line.size() > kLongestLine) line.resize(kLongestLine);
	std::lock_guard lock(mutex);
	if (line == lastLine) return; // a page that repeats itself
	lastLine = line;
	std::error_code ec;
	fs::create_directories(logFile().parent_path(), ec);
	if (const auto size = fs::file_size(logFile(), ec); !ec && size > kMostBytes) fs::rename(logFile(), olderLog(), ec);
	std::ofstream f(logFile(), std::ios::binary | std::ios::app);
	f << now("%Y-%m-%d %H:%M:%S") + " [" + std::to_string(process()) + "] " + line + "\n";
}

std::string saveReport(const std::string &about, fs::path &made) {
	static const char *const access[] = {"unknown", "open", "valid", "needed", "rejected", "limited"};
	const auto store = CatalogHealth::status();
	std::string out = "Plugin Circuit " + version() + "\n" + now("%Y-%m-%d %H:%M:%S %z") + "\n" + systemName() + "\n" + about;
	out += "store: " + Paths::apiBase() + (store.online == 1 ? ", online" : store.online == 0 ? ", offline: " + store.error : ", not asked") + "\n";
	out += std::string("invite: ") + (Invite::entered() ? "entered, " : "none, ") + access[size_t(Invite::access())] + "\n";
	out += "settings: " + choc::json::toString(Settings::values()) + "\n";
	out += "\nDownloaded plugins\n";
	for (const auto &p : PackageCache::list()) out += p.name + ", " + p.vendor + ", " + p.sha256.substr(0, 12) + "\n";
	out += "\nLog\n";
	{
		std::lock_guard lock(mutex);
		for (const auto &file : {olderLog(), logFile()}) {
			std::ifstream f(file, std::ios::binary);
			out.append(std::istreambuf_iterator<char>(f), {});
		}
	}
	const auto folder = Paths::root() / "reports";
	std::error_code ec;
	fs::create_directories(folder, ec);
	made = folder / ("Plugin Circuit report " + now("%Y-%m-%d %H.%M.%S") + ".txt");
	std::ofstream f(made, std::ios::binary);
	f << clean(std::move(out));
	f.close();
	return f ? "" : "The report couldn't be saved";
}

} // namespace plugincircuit::support
