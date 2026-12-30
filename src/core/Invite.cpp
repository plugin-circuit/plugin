#include "core/Invite.h"

#include "core/Util.h"

#include <choc/text/choc_JSON.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <iterator>
#include <mutex>

namespace plugincircuit {

namespace {
fs::path file() { return Paths::root() / "invite.json"; } // {"<the store's address>": "<invite>"}

std::mutex mutex;
std::string base, code, name; // the store they belong to, the invite, its user
fs::file_time_type seen{};
std::chrono::steady_clock::time_point lastPoll{};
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

bool plausible(const std::string &s) { // it goes into a header
	return !s.empty() && s.size() <= 64 && std::all_of(s.begin(), s.end(), [](unsigned char c) { return c < 128 && (isalnum(c) || c == '-'); });
}

void refresh() { // under the mutex
	const auto store = Paths::apiBase();
	const auto now = stamp();
	if (store == base && now == seen) return;
	const auto all = read();
	auto found = all.hasObjectMember(store) ? all[store].getWithDefault<std::string>("") : std::string();
	if (!plausible(found)) found.clear();
	const bool same = store == base && found == code;
	base = store;
	seen = now;
	code = std::move(found);
	if (!same) {
		++versionCounter;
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
	std::string next;
	for (const char c : typed)
		if (!isspace((unsigned char)c)) next += char(toupper((unsigned char)c));
	if (!next.empty() && !plausible(next)) return "This doesn't look like an invite";
	std::lock_guard lock(mutex);
	refresh();
	auto all = choc::value::createObject("Invites"); // the other stores'
	const auto before = read();
	for (uint32_t i = 0; i < before.size(); ++i)
		if (const auto m = before.getObjectMemberAt(i); base != m.name) all.addMember(m.name, m.value);
	if (!next.empty()) all.addMember(base, next);

	std::error_code ec;
	fs::create_directories(Paths::root(), ec);
	auto tmp = file();
	tmp += ".tmp";
	fs::remove(tmp, ec);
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
	return code;
}

void Invite::answered(const std::string &url, const std::string &token, long status) {
	std::lock_guard lock(mutex);
	if (!url.starts_with(base + "/") || token != code) return; // it has changed meanwhile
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

std::string Invite::whyDenied() {
	return access() == Access::Needed ? "The Plugin Circuit store needs an invite" : "Your Plugin Circuit invite isn't valid";
}

} // namespace plugincircuit
