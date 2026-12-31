// The closed beta's invite (core/Invite.h): it goes to the store and nowhere else, is kept where only the user can read
// it, and what is already on the machine works without it.
// Usage: plugincircuit-invite-test <PluginCircuit.clap> <folder with the test WCLAPs' archives>
#include "OpenSession.h"
#include "Track.h"

#include "core/CatalogHealth.h"
#include "core/Invite.h"

#include <mutex>

#include "../tools/ClapLoad.h"

namespace {
using namespace plugincircuit;
namespace fs = plugincircuit::fs;
using Access = Invite::Access;

const std::string kInvite = "PC-ABCDE-12345-FGHJK-67890-MNPQR", kOther = "PC-ZZZZZ-ZZZZZ-ZZZZZ-ZZZZZ-ZZZZZ";

std::string text(const fs::path &file) {
	std::ifstream f(file, std::ios::binary);
	return {std::istreambuf_iterator<char>(f), {}};
}

struct Log { // what a server was asked
	std::mutex mutex;
	std::vector<std::string> requests;
	void add(const std::string &r) {
		std::lock_guard lock(mutex);
		requests.push_back(r);
	}
	size_t count(const std::string &what) {
		std::lock_guard lock(mutex);
		return size_t(std::count_if(requests.begin(), requests.end(), [&](auto &r) { return r.find(what) != std::string::npos; }));
	}
};

std::string reply(const std::string &status, const std::string &body, const std::string &headers = {}) {
	return "HTTP/1.1 " + status + "\r\nContent-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n" + headers + "\r\n" + body;
}

template <typename F> bool waitFor(F f, double seconds = 5) {
	for (const auto t = TestClock::now(); secondsSince(t) < seconds; std::this_thread::sleep_for(std::chrono::milliseconds(10)))
		if (f()) return true;
	return f();
}

void storage() {
	CHECK(!Invite::entered() && Invite::tokenFor(Paths::apiBase() + "/v1/session").empty());
	CHECK(!Invite::set("not an invite\r\nHost: x").empty() || Invite::tokenFor(Paths::apiBase() + "/").find('\n') == std::string::npos);
	CHECK(!Invite::set("PC-\xc3\x84").empty(), "no letters outside ASCII in a header");
	CHECK(Invite::set("  pc-abcde-12345-fghjk-67890-mnpqr\n").empty());
	CHECK(Invite::entered());
	const auto file = Paths::root() / "invite.json";
	CHECK(text(file).find(kInvite) != std::string::npos);
#if !defined(_WIN32)
	CHECK(fs::status(file).permissions() == (fs::perms::owner_read | fs::perms::owner_write), "only the user may read it");
#endif
	// only for the store's own address
	const auto base = Paths::apiBase();
	CHECK(Invite::tokenFor(base + "/v1/plugins/x") == kInvite);
	for (const auto &url : {base + "0/v1", base + ".example.com/", base + "@example.com/", std::string("http://example.com/v1/session")})
		CHECK(Invite::tokenFor(url).empty(), "%s", url.c_str());
	// another store's address: another invite
	setEnv("PLUGINCIRCUIT_API", "https://other.example");
	CHECK(!Invite::entered());
	CHECK(Invite::set(kOther).empty() && Invite::tokenFor("https://other.example/v1/session") == kOther);
	setEnv("PLUGINCIRCUIT_API", base.c_str());
	CHECK(Invite::tokenFor(base + "/") == kInvite);
	// another process writes the file
	std::this_thread::sleep_for(std::chrono::milliseconds(20));
	std::ofstream(file) << R"({")" << base << R"(": ")" << kOther << R"("})";
	const auto version = Invite::version();
	CHECK(waitFor([&] { Invite::poll(); return Invite::version() != version; }) && Invite::tokenFor(base + "/") == kOther);
	CHECK(Invite::set("").empty() && !Invite::entered() && text(file).find(kOther) == std::string::npos);

	// however it was typed; but not a part of one, which would only cost a try
	for (const std::string typed : {"pc abcde 12345 fghjk 67890 mnpqr", "ABCDE12345FGHJK67890MNPQR", "PC\xe2\x80\x93" "ABCDE\xe2\x80\x93" "I2345\xe2\x80\x94" "FGHJK-6789O-MNPQR"})
		CHECK(Invite::set(typed).empty() && Invite::tokenFor(base + "/") == kInvite, "%s -> %s", typed.c_str(), Invite::tokenFor(base + "/").c_str());
	for (const std::string typed : {"PC-ABCDE-12345-FGHJK-67890-MNPQ", "PC-ABCDE-12345", "PC-ABCDE-12345-FGHJK-67890-MNPQR-A", "PC-ABCDE-12345-FGHJK-67890-MNPQU"})
		CHECK(!Invite::set(typed).empty() && Invite::tokenFor(base + "/") == kInvite, "%s", typed.c_str());
	CHECK(Invite::set("").empty());

	// never without https, but for a store on this machine
	std::ofstream(file) << R"({"http://store.example": ")" << kInvite << R"(", "http://localhost.example": ")" << kInvite << R"(", "http://[::1].evil.example": ")" << kInvite << R"(", "http://localhost:1": ")" << kInvite << R"("})";
	for (const std::string store : {"http://store.example", "http://localhost.example", "http://[::1].evil.example"}) {
		setEnv("PLUGINCIRCUIT_API", store.c_str());
		CHECK(Invite::entered() && Invite::tokenFor(store + "/v1/session").empty(), "%s", store.c_str());
		CHECK(!Invite::set(kInvite).empty());
	}
	setEnv("PLUGINCIRCUIT_API", "http://localhost:1");
	CHECK(Invite::tokenFor("http://localhost:1/v1/session") == kInvite);
	setEnv("PLUGINCIRCUIT_API", base.c_str());
	CHECK(Invite::set("").empty());
}

#if !defined(_WIN32)
// several DAWs save invites for different stores at once: none is lost
void manyProcesses(const char *self) {
	std::vector<std::thread> threads;
	for (int i = 0; i < 8; ++i)
		threads.emplace_back([=] { CHECK(std::system(("'" + std::string(self) + "' set https://store" + std::to_string(i) + ".example").c_str()) == 0); });
	for (auto &t : threads) t.join();
	const auto all = text(Paths::root() / "invite.json");
	for (int i = 0; i < 8; ++i) CHECK(all.find("store" + std::to_string(i) + ".example") != std::string::npos, "store %d is lost", i);
	int left = 0;
	for (const auto &f : fs::directory_iterator(Paths::root())) left += f.path().extension() == ".tmp";
	CHECK(left == 0);
}
#endif
} // namespace

int main(int argc, char **argv) {
	if (argc == 3 && std::string(argv[1]) == "set") { // one of manyProcesses()
		for (int i = 0; i < 20; ++i) {
			setEnv("PLUGINCIRCUIT_API", argv[2]);
			if (!Invite::set(i % 2 ? kInvite : kOther).empty()) return 1;
		}
		return 0;
	}
	if (argc != 3) return 2;
	{
		Log store, elsewhere;
		std::atomic<bool> closed{true}, revoked{false};
		std::atomic<double> refuseAfter{0};
		std::atomic<bool> locked{false};
		SlowStore cdn; // another origin: the same host, another port
		cdn.special = [&](const std::string &r) {
			elsewhere.add(r);
			if (r.starts_with("GET /silent")) std::this_thread::sleep_for(std::chrono::seconds(6));
			return r.starts_with("GET /file") ? reply("200 OK", "elsewhere") : std::string();
		};
		const std::string other = std::getenv("PLUGINCIRCUIT_API");
		Sessions sessions(argv[2]); // sets PLUGINCIRCUIT_API to its store
		const std::string base = Paths::apiBase();
		sessions.store.special = [&](const std::string &r) -> std::string {
			store.add(r);
			if (r.starts_with("GET /v1/health")) return reply("200 OK", R"({"ok":true})");
			if (locked) return reply("429 Too Many Requests", R"({"error":"later"})", "Retry-After: 1\r\n");
			if (closed && (revoked || r.find("\r\nAuthorization: Bearer " + kInvite + "\r\n") == std::string::npos)) {
				std::this_thread::sleep_for(std::chrono::duration<double>(refuseAfter.load()));
				return reply("401 Unauthorized", R"({"error":"no"})", "WWW-Authenticate: Bearer\r\n");
			}
			if (r.starts_with("GET /v1/session"))
				return reply("200 OK", closed ? R"({"access":"invite","uploads":false,"user":{"username":"lena"}})" : R"({"access":"open","uploads":true,"user":null})");
			if (r.starts_with("POST /v1/picker-token"))
				return closed ? reply("201 Created", R"({"token":"pcp_1","expiresAt":"2027-01-01"})") : reply("200 OK", R"({"token":null,"expiresAt":null})");
			if (r.starts_with("GET /away")) return reply("302 Found", "", "Location: " + other + "/file\r\n");
			if (r.starts_with("GET /here")) return reply("302 Found", "", "Location: /v1/session\r\n");
			return {};
		};
		storage();
#if !defined(_WIN32)
		manyProcesses(argv[0]);
#endif

		// an editor opens: the store wants an invite
		CatalogHealth::setIntervals(0.3, 0.1, 0.3);
		CatalogHealth::want(true);
		CHECK(waitFor([] { return Invite::access() == Access::Needed; }));
		CHECK(CatalogHealth::status().online == 1, "closed isn't offline");
		// a wrong one is sent once: the store locks out who tries 20
		CHECK(Invite::set(kOther).empty());
		CatalogHealth::checkNow();
		CHECK(waitFor([] { return Invite::access() == Access::Rejected; }));
		const auto wrong = store.count(kOther);
		for (int i = 0; i < 30; ++i) CHECK(httpGetString(base + "/v1/plugins/x").status == 401);
		std::this_thread::sleep_for(std::chrono::milliseconds(700));
		CHECK(wrong == 1 && store.count(kOther) == 1, "sent %zu times", store.count(kOther));
		CHECK(CatalogHealth::status().online == 1, "nor is a wrong invite");

		auto *entry = loadClapEntry(argv[1]);
		if (!entry || !entry->init(argv[1])) return 1;
		factory = static_cast<const clap_plugin_factory *>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
		{ // a bounce waits for the plugin, and meanwhile the store refuses the invite: it goes on without the plugin at once
			const auto state = Sessions::state(sessions.gain, kGainDb);
			refuseAfter = 0.7;
			Track track("fx"), other("fx");
			for (auto *t : {&track, &other}) t->offline(true), t->start();
			auto t = TestClock::now();
			track.load(state);
			CHECK(track.without(track.bounceOne()));
			CHECK(secondsSince(t) > 0.6 && secondsSince(t) < 4, "refused after %.2f s", secondsSince(t));
			CHECK(track.savedPlugin() == sessions.gain.id, "the session keeps it");
			refuseAfter = 0;
			t = TestClock::now(); // the DAW's main thread waits for the one that sets the state, saves and renders
			std::thread([&] {
				other.load(state);
				CHECK(other.savedPlugin() == sessions.gain.id && other.without(other.block()));
			}).join();
			CHECK(secondsSince(t) < 4, "refused after %.2f s", secondsSince(t));
			CHECK(other.savedPlugin() == sessions.gain.id);
			// with a valid invite the next bounce has it
			CHECK(Invite::set(kInvite).empty());
			track.load(track.save());
			CHECK(track.plays(track.bounceOne()), "loaded with a valid invite");
			CHECK(Invite::set(kOther).empty());
			sessions.slow(sessions.gain, 0); // not here any more
		}
		{ // its own copy of the core, as in a DAW: it has the file, not our state
			const auto state = Sessions::state(sessions.gain, kGainDb);
			Track track("fx");
			track.load(state);
			track.start();
			track.pump(1.5, [] { return false; });
			CHECK(track.without(track.bounceOne()) && track.savedPlugin() == sessions.gain.id, "a refused download keeps the session");
			for (const auto &secret : {kInvite, kOther}) {
				const auto saved = track.save();
				CHECK(std::search(saved.begin(), saved.end(), secret.begin(), secret.end()) == saved.end());
			}
		}
		CHECK(Invite::set(kInvite).empty());
		CatalogHealth::checkNow();
		CHECK(waitFor([] { return Invite::access() == Access::Valid; }) && Invite::user() == "lena");
		CHECK(!Invite::uploads(), "the Build view's upload sends no invite");
		{ // the metadata and the bundle come with it
			Track track("fx");
			track.load(Sessions::state(sessions.gain, kGainDb));
			track.start();
			CHECK(track.pump(10, [&] { return near(track.bounceOne().first, kGained); }), "downloaded with the invite");
			CHECK(store.count("GET /v1/bundles/") > 0);
		}
		{ // locked out after too many tries: the plugin loads by itself once that is over
			sessions.slow(sessions.gain, 0);
			setEnv("PLUGINCIRCUIT_LOCKOUT_MS", "1500");
			locked = true;
			const auto state = Sessions::state(sessions.gain, kGainDb);
			Track track("fx");
			track.load(state);
			track.start();
			track.pump(1, [] { return false; });
			CHECK(track.without(track.bounceOne()) && track.savedPlugin() == sessions.gain.id);
			CHECK(text(Paths::root() / "logs" / "plugin-circuit.log").find("Too many tries") != std::string::npos, "a sentence, not a number");
			locked = false;
			CHECK(waitFor([&] { track.plugin->on_main_thread(track.plugin); return track.plays(track.bounceOne()); }, 10), "no retry");
			setEnv("PLUGINCIRCUIT_LOCKOUT_MS", "");
		}
		// the picker's token, by POST
		const auto id = CatalogHealth::askPickerToken();
		std::optional<CatalogHealth::PickerToken> token;
		CHECK(waitFor([&] { return (token = CatalogHealth::takePickerToken(id)).has_value(); }) && token->token == "pcp_1" && token->error.empty());
		CHECK(!CatalogHealth::takePickerToken(id), "once");

		// redirects: along to the same store, not to anybody else
		CHECK(httpGetString(base + "/here").text().find("lena") != std::string::npos);
		CHECK(httpGetString(base + "/away").text() == "elsewhere");
		CHECK(elsewhere.count("GET /file") == 1 && elsewhere.count("uthorization") == 0 && elsewhere.count(kInvite) == 0);

		{ // a server that takes a request and stays silent: given up after the time limit
			const auto t = TestClock::now();
			const auto silent = httpGetString(other + "/silent", 1);
			CHECK(!silent.ok() && !silent.error.empty(), "status %ld", silent.status);
			CHECK(secondsSince(t) > 0.8 && secondsSince(t) < 4, "given up after %.2f s", secondsSince(t));
		}

		// revoked: what is here still works
		revoked = true;
		CHECK(httpGetString(base + "/v1/plugins/x").status == 401 && Invite::access() == Access::Rejected);
		const auto refused = CatalogHealth::askPickerToken();
		CHECK(waitFor([&] { return (token = CatalogHealth::takePickerToken(refused)).has_value(); }) && token->token.empty() && !token->error.empty());
		CHECK(token->error.find("PC-") == std::string::npos);
		{
			Track track("fx");
			track.load(Sessions::state(sessions.gain, kGainDb));
			track.start();
			CHECK(track.plays(track.bounceOne()), "a session with a plugin that is here");
		}
		closed = false;
		CHECK(Invite::set("").empty());
		CatalogHealth::checkNow();
		CHECK(waitFor([] { return Invite::access() == Access::Open; }), "a store without invites");
		CHECK(Invite::uploads());
		const auto open = CatalogHealth::askPickerToken();
		CHECK(waitFor([&] { return (token = CatalogHealth::takePickerToken(open)).has_value(); }) && token->token.empty() && token->error.empty());
		CatalogHealth::want(false);
		CatalogHealth::shutdown();
		entry->deinit();
	}
	std::printf(failures ? "%d failure(s)\n" : "PASS\n", failures);
	std::fflush(stdout);
	std::_Exit(failures ? 1 : 0);
}
