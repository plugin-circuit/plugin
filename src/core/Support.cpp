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
#include <cstring>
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

// what may stand between an invite's characters: its length at `at`, or 0
size_t separator(const std::string &text, size_t at) {
	if (text[at] == '-' || text[at] == ' ' || text[at] == '_') return 1;
	if (text.compare(at, 2, "\xe2\x80") == 0 && at + 2 < text.size()) return 3; // the longer dashes
	if (text.compare(at, 2, "\xc2\xa0") == 0) return 2;
	if (text[at] == '%' && at + 2 < text.size() && isxdigit((unsigned char)text[at + 1]) && isxdigit((unsigned char)text[at + 2])) return 3;
	return 0;
}

// an invite, however it was typed or encoded: PC and 25 characters, in a row or in groups of five
void hideInvites(std::string &text) {
	const auto word = [&](size_t i) { return i < text.size() && isalnum((unsigned char)text[i]); };
	for (size_t at = 0; at + 1 < text.size(); ++at) {
		if (toupper((unsigned char)text[at]) != 'P' || toupper((unsigned char)text[at + 1]) != 'C') continue;
		size_t end = at + 2;
		int found = 0, spaces = 0;
		bool groups = true; // a separator before each five, and nowhere else
		while (end < text.size() && found < 25) {
			size_t length = 0;
			for (size_t n; end + length < text.size() && (n = separator(text, end + length)); length += n) spaces += text[end + length] == ' ';
			if ((length > 0) != (found % 5 == 0)) groups = false;
			end += length;
			if (!word(end)) break;
			++end, ++found;
		}
		// else a sentence that starts with "PC", or letters in the middle of a hash
		if (found == 25 && spaces <= 5 && (groups || (!word(end) && !(at && word(at - 1))))) text.replace(at, end - at, "<invite>");
	}
}

void hideMailAddresses(std::string &text) {
	const auto name = [](unsigned char c) { return isalnum(c) || c >= 0x80 || c == '.' || c == '_' || c == '%' || c == '+' || c == '-'; };
	for (size_t at = 0; (at = text.find('@', at)) != std::string::npos; ++at) {
		size_t from = at, to = at + 1;
		while (from > 0 && name((unsigned char)text[from - 1])) --from;
		while (to < text.size() && name((unsigned char)text[to])) ++to;
		while (to > at + 1 && !isalnum((unsigned char)text[to - 1]) && (unsigned char)text[to - 1] < 0x80) --to; // a sentence's full stop
		if (from == at || text.find('.', at) >= to) continue;
		text.replace(from, to - from, "<address>");
		at = from;
	}
}

// The user's name is often in it: "Lenas-MacBook-Pro.local"
void hideComputer(std::string &text) {
#if defined(_WIN32)
	const wchar_t *name = _wgetenv(L"COMPUTERNAME"); // in capitals
	std::string host = name ? utf8(fs::path(name)) : "";
#else
	char name[256] = "";
	std::string host = gethostname(name, sizeof(name) - 1) == 0 ? name : "";
#endif
	const auto lower = [](std::string s) {
		std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(tolower(c)); });
		for (size_t i = 1; i < s.size(); ++i) // the capitals with accents of western Europe; each stays as long
			if (const auto c = (unsigned char)s[i]; s[i - 1] == '\xc3' && c >= 0x80 && c <= 0x9e && c != 0x97) s[i] = char(c + 0x20);
		return s;
	};
	const auto hide = [&](const std::string &whole) {
		for (size_t at = 0; (at = lower(text).find(lower(whole), at)) != std::string::npos;) {
			const size_t end = at + whole.size();
			const bool word = !(at && wordChar(text[at - 1])) && !(end < text.size() && wordChar(text[end]));
			if (word) text.replace(at, whole.size(), "<computer>");
			at += word ? 10 : 1;
		}
	};
	const auto first = host.substr(0, host.find('.'));
	if (first.size() < host.size()) hide(host);
	if (first.size() > 3 && lower(first) != "localhost") hide(first); // "Mac" and "PC" tell nothing, and are in half of the lines
	for (size_t at = 0; (at = text.find(".local", at)) != std::string::npos; ++at) { // any on the network
		size_t from = at;
		while (from > 0 && (wordChar(text[from - 1]) || (unsigned char)text[from - 1] >= 0x80)) --from;
		if (from == at || (at + 6 < text.size() && wordChar(text[at + 6]))) continue;
		text.replace(from, at + 6 - from, "<computer>");
		at = from;
	}
}

// A path may hold anything but a line's end. One in quotes ends with the last such quote of the line ("lena's song" has
// one, too), or with the next " (JSON); any other takes the rest of the line along.
size_t pathEnd(const std::string &text, size_t at, size_t from) {
	const size_t line = std::min(text.find('\n', from), text.size());
	const char quote = at ? text[at - 1] : 0;
	if (quote == '"') {
		for (size_t i = from; i < line; ++i)
			if (text[i] == '"' && text[i - 1] != '\\') return i;
	} else if (quote == '\'') {
		if (const auto last = text.rfind('\'', line); last != std::string::npos && last > from) return last;
	}
	return line;
}
void hidePaths(std::string &text) {
	for (const char *start : {"file://", "/Users/", "/Volumes/", "/home/", "/private/", "/var/folders/", "/tmp/", "~/",
	                          "file:\\/\\/", "\\/Users\\/", "\\/Volumes\\/", "\\/home\\/", "\\/private\\/", "\\/var\\/folders\\/", "\\/tmp\\/", "~\\/"}) // JSON may escape the slashes
		for (size_t at = 0; (at = text.find(start, at)) != std::string::npos; at += 6) text.replace(at, pathEnd(text, at, at + std::strlen(start)) - at, "<path>");
	for (const char *start : {"%2FUsers%2F", "%2FVolumes%2F", "%2Fhome%2F", "%2Fprivate%2F"}) // in an address
		hideAfter(text, start, "<path>", [](char c) { return !isspace((unsigned char)c) && c != '&' && c != '"' && c != '<' && c != '>'; });
	for (size_t at = 1; (at = text.find(":\\", at)) != std::string::npos;) { // C:\...
		if (!isalpha((unsigned char)text[at - 1])) {
			++at;
			continue;
		}
		text.replace(at - 1, pathEnd(text, at - 1, at + 2) - at + 1, "<path>");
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
	hidePaths(text);
	hideMailAddresses(text);
	hideComputer(text);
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
	for (const auto &copy : olderCopies()) out += "another copy: " + copy.substr(2) + "\n"; // without ~/, which clean() takes for private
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

std::vector<std::string> olderCopies(const std::string &installed) {
	std::vector<std::string> found;
#if defined(__APPLE__)
	const char *home = std::getenv("HOME");
	std::error_code ec;
	for (const char *plugin : {"CLAP/PluginCircuit.clap", "VST3/PluginCircuit.vst3", "Components/PluginCircuit.component"}) {
		const auto path = std::string("/Library/Audio/Plug-Ins/") + plugin;
		if (home && fs::exists(installed + path, ec) && fs::exists(home + path, ec)) found.push_back("~" + path);
	}
#endif
	return found;
}

} // namespace plugincircuit::support
