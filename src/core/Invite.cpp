#include "core/Invite.h"

#include "core/PackageCache.h"
#include "core/Util.h"

#include <choc/text/choc_JSON.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <mutex>
#include <random>
#include <string_view>

namespace plugincircuit {

namespace {
fs::path file() { return Paths::root() / "invite.json"; } // {"<the store's address>": "<invite>"}

std::mutex mutex;
std::string base, code, name; // the store they belong to, the invite, its user
fs::file_time_type seen{};
std::chrono::steady_clock::time_point lastPoll{}, limitedAt{};
std::atomic<Invite::Access> current{Invite::Access::Unknown};
std::atomic<bool> uploadsClosed{false}; // the store says so
std::atomic<uint64_t> versionCounter{1};

void become(Invite::Access a, std::string user = {}) {
	if (current.load() == a && name == user) return;
	current = a;
	name = std::move(user);
	++versionCounter;
}

fs::file_time_type stamp() {
	std::error_code ec;
	const auto t = fs::last_write_time(file(), ec);
	return ec ? fs::file_time_type{} : t;
}

choc::value::Value read() {
	std::ifstream f(file(), std::ios::binary);
	try {
		auto v = choc::json::parse(std::string(std::istreambuf_iterator<char>(f), {}));
		if (v.isObject()) return v;
	} catch (...) {
	}
	return choc::value::createObject("Invites");
}

// The store's form of an invite, PC- and five groups of five, however it was typed; "" if it can't be one: a part of one
// would count as one of the 20 wrong tries. As normalizeCode() in the website's access.ts.
std::string canonical(const std::string &typed) {
	std::string s;
	for (size_t i = 0; i < typed.size(); ++i) {
		const auto c = (unsigned char)typed[i];
		if (c == 0xe2 && i + 2 < typed.size() && (unsigned char)typed[i + 1] == 0x80 && (unsigned char)typed[i + 2] >= 0x90 && (unsigned char)typed[i + 2] <= 0x95) i += 2; // a dash made longer by a mail app
		else if (c == 0xc2 && i + 1 < typed.size() && (unsigned char)typed[i + 1] == 0xa0) ++i; // a space that doesn't break
		else if (c != '-' && !isspace(c)) s += char(toupper(c));
	}
	if (s.size() == 27 && s.starts_with("PC")) s.erase(0, 2);
	if (s.size() != 25) return {};
	std::string out = "PC";
	for (size_t i = 0; i < s.size(); ++i) {
		const char c = s[i] == 'O' ? '0' : s[i] == 'I' || s[i] == 'L' ? '1' : s[i];
		if (std::string_view("0123456789ABCDEFGHJKMNPQRSTVWXYZ").find(c) == std::string_view::npos) return {};
		if (i % 5 == 0) out += '-';
		out += c;
	}
	return out;
}

// An invite only goes over https, except to a store on this machine (development)
bool safe(const std::string &store) {
	static constexpr std::string_view plain = "http://";
	if (store.starts_with("https://")) return true;
	if (!store.starts_with(plain)) return false;
	const auto host = store.substr(plain.size(), store.find('/', plain.size()) - plain.size());
	for (const std::string_view here : {"localhost", "127.0.0.1", "[::1]"}) { // alone or with a port
		if (!host.starts_with(here)) continue;
		const auto port = host.substr(here.size());
		if (port.empty() || (port[0] == ':' && std::all_of(port.begin() + 1, port.end(), [](unsigned char c) { return isdigit(c); }))) return true;
	}
	return false;
}

void refresh() { // under the mutex
	const auto store = Paths::apiBase();
	const auto now = stamp();
	if (store == base && now == seen) return;
	const auto all = read();
	auto found = canonical(all.hasObjectMember(store) ? all[store].getWithDefault<std::string>("") : std::string());
	const bool same = store == base && found == code;
	base = store;
	seen = now;
	code = std::move(found);
	if (!same) {
		++versionCounter;
		limitedAt = {};
		become(Invite::Access::Unknown);
	}
}
} // namespace

Invite::Access Invite::access() { return current.load(); }
uint64_t Invite::version() { return versionCounter.load(); }

std::string Invite::user() {
	std::lock_guard lock(mutex);
	return name;
}

bool Invite::uploads() {
	const auto a = access();
	return a == Access::Unknown || (a == Access::Open && !uploadsClosed);
}

bool Invite::entered() {
	std::lock_guard lock(mutex);
	refresh();
	return !code.empty();
}

std::string Invite::set(const std::string &typed) {
	const auto next = canonical(typed);
	if (next.empty() && !std::all_of(typed.begin(), typed.end(), [](unsigned char c) { return isspace(c); }))
		return "This isn't a whole invite: PC- and five groups of five letters and digits";
	if (!next.empty() && !safe(Paths::apiBase())) return "The store's address isn't https: it doesn't get an invite";
	std::lock_guard lock(mutex);
	std::error_code ec;
	fs::create_directories(Paths::root(), ec);
	const FileLock others(Paths::root() / "invite.lock"); // from reading the file to replacing it
	refresh();
	auto all = choc::value::createObject("Invites"); // the other stores'
	const auto before = read();
	for (uint32_t i = 0; i < before.size(); ++i)
		if (const auto m = before.getObjectMemberAt(i); base != m.name) all.addMember(m.name, m.value);
	if (!next.empty()) all.addMember(base, next);

	auto tmp = file();
	tmp += "." + std::to_string(std::random_device{}()) + ".tmp";
	bool written = false;
	{
		std::ofstream f(tmp, std::ios::binary);
		// nobody else may read it, before there is anything in it (Windows: the folder is the user's own)
		fs::permissions(tmp, fs::perms::owner_read | fs::perms::owner_write, ec);
		if (f && !ec) {
			f << choc::json::toString(all, true);
			f.close();
			written = bool(f);
		}
	}
	if (written) fs::rename(tmp, file(), ec);
	if (!written || ec) {
		std::error_code ignored;
		fs::remove(tmp, ignored);
		return "The invite couldn't be saved";
	}
	seen = stamp();
	code = next;
	++versionCounter;
	limitedAt = {};
	become(Access::Unknown);
	return {};
}

void Invite::poll() {
	std::lock_guard lock(mutex);
	const auto now = std::chrono::steady_clock::now();
	if (now - lastPoll < std::chrono::seconds(1)) return;
	lastPoll = now;
	refresh();
}

std::string Invite::tokenFor(const std::string &url) {
	std::lock_guard lock(mutex);
	refresh();
	if (!url.starts_with(base + "/") || url == base + "/v1/health") return {}; // whether it's there is for everyone to know
	return safe(base) ? code : std::string();
}

void Invite::answered(const std::string &url, const std::string &token, long status) {
	std::lock_guard lock(mutex);
	if (!url.starts_with(base + "/") || url == base + "/v1/health" || token != code) return; // it has changed meanwhile
	if (status == 429) limitedAt = std::chrono::steady_clock::now();
	else if (status > 0 && status != 401 && current.load() == Access::Limited) become(Access::Unknown); // it's over
	if (status == 401) become(code.empty() ? Access::Needed : Access::Rejected);
	else if (status == 429) become(Access::Limited);
}

bool Invite::worthChecking() {
	const auto a = access();
	return a == Access::Unknown || a == Access::Needed || a == Access::Limited;
}

void Invite::check() {
	const auto url = Paths::apiBase() + "/v1/session";
	const auto token = tokenFor(url);
	const auto answer = httpGetString(url, 10);
	auto now = Access::Unknown;
	std::string who;
	bool closed = false;
	if (answer.status == 404) now = Access::Open; // a store from before invites
	if (answer.ok()) try {
			const auto v = choc::json::parse(answer.text());
			now = v.hasObjectMember("access") && v["access"].getWithDefault<std::string>("") == "invite" ? Access::Valid : Access::Open;
			closed = v.hasObjectMember("uploads") && !v["uploads"].getWithDefault<bool>(true);
			if (now == Access::Valid && v.hasObjectMember("user") && v["user"].isObject()) who = v["user"]["username"].getWithDefault<std::string>("");
		} catch (...) {
			return; // not the store's answer
		}
	if (now == Access::Unknown) return; // answered() knows, or it can't be reached
	std::lock_guard lock(mutex);
	if (!url.starts_with(base + "/") || token != code) return; // it has changed meanwhile
	if (uploadsClosed.exchange(closed) != closed) ++versionCounter;
	become(now, who);
}

bool Invite::worthRetrying() {
	if (allowed()) return true;
	if (access() != Access::Limited && access() != Access::Unknown) return false;
	const auto ms = environment("PLUGINCIRCUIT_LOCKOUT_MS"); // tests set it
	std::lock_guard lock(mutex);
	if (limitedAt == std::chrono::steady_clock::time_point{}) return false; // the invite just isn't checked yet
	if (current.load() == Access::Unknown) return true; // the store has answered since
	return std::chrono::steady_clock::now() - limitedAt >= (ms.empty() ? std::chrono::minutes(15) : std::chrono::milliseconds(std::atoi(ms.c_str()))); // the store's
}

std::string Invite::whyLimited() { return "Too many tries: the store takes no more from here for up to 15 minutes"; }

std::string Invite::whyDenied() {
	if (access() == Access::Limited) return whyLimited();
	return access() == Access::Needed ? "The Plugin Circuit store needs an invite" : "Your Plugin Circuit invite isn't valid";
}

} // namespace plugincircuit
