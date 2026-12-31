#pragma once
// For the offline render tests: DAW sessions that hold a test WCLAP, which is in the package cache already or comes
// from a stand-in for the store that takes its time. In a scratch data folder; no sound, no window.
#include "ScratchHome.h"
#include "core/Catalog.h"
#include "core/Util.h"
#include "plugin/StateCodec.h"

#if defined(_WIN32)
#	define WIN32_LEAN_AND_MEAN
#	ifndef NOMINMAX
#		define NOMINMAX
#	endif
#	include <winsock2.h>
#	include <ws2tcpip.h>
#	undef near // windows.h defines it to nothing
#	pragma comment(lib, "ws2_32.lib")
#else
#	include <arpa/inet.h>
#	include <netinet/in.h>
#	include <sys/select.h>
#	include <sys/socket.h>
#	include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>

inline int failures = 0;
#define CHECK(cond, ...)                                                                                               \
	do {                                                                                                               \
		if (!(cond)) {                                                                                                 \
			std::printf("FAIL %s:%d  %s  ", __FILE__, __LINE__, #cond);                                                \
			std::printf("" __VA_ARGS__);                                                                               \
			std::printf("\n");                                                                                         \
			++failures;                                                                                                \
		}                                                                                                              \
	} while (0)

inline void setEnv(const char *name, const char *value) { // "" removes it
#if defined(_WIN32)
	_putenv_s(name, value);
	SetEnvironmentVariableA(name, *value ? value : nullptr); // the plugin has another C runtime
#else
	if (*value) setenv(name, value, 1);
	else unsetenv(name);
#endif
}

using TestClock = std::chrono::steady_clock;
inline double secondsSince(TestClock::time_point t) { return std::chrono::duration<double>(TestClock::now() - t).count(); }

// Serves /v1/plugins/<id> and /v1/bundles/<sha256>, each after its delay
class SlowStore {
public:
#if defined(_WIN32)
	using Socket = SOCKET;
	static void close(Socket s) { closesocket(s); }
	static constexpr Socket kNone = INVALID_SOCKET;
#else
	using Socket = int;
	static void close(Socket s) { ::close(s); }
	static constexpr Socket kNone = -1;
#endif
	std::atomic<double> delay{0}, catalogDelay{0}; // of a bundle, of a plugin's metadata
	std::atomic<int> requests{0};
	std::map<std::string, std::string> routes; // filled before the first request
	// may answer a request instead: status line, headers, empty line, body; "" leaves it to the routes. Set before the first.
	std::function<std::string(const std::string &request)> special;

	SlowStore() {
#if defined(_WIN32)
		WSADATA wsa;
		WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
		listener_ = socket(AF_INET, SOCK_STREAM, 0);
		sockaddr_in a{};
		a.sin_family = AF_INET;
		a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		bind(listener_, reinterpret_cast<sockaddr *>(&a), sizeof(a));
		socklen_t size = sizeof(a);
		getsockname(listener_, reinterpret_cast<sockaddr *>(&a), &size);
		listen(listener_, 8);
		setEnv("PLUGINCIRCUIT_API", ("http://127.0.0.1:" + std::to_string(ntohs(a.sin_port))).c_str());
		thread_ = std::thread([this] {
			while (!stop_) {
				timeval wait{0, 50000};
				fd_set set;
				FD_ZERO(&set);
				FD_SET(listener_, &set);
				if (select(int(listener_) + 1, &set, nullptr, nullptr, &wait) <= 0) continue;
				if (const Socket client = accept(listener_, nullptr, nullptr); client != kNone) answer(client);
			}
		});
	}
	~SlowStore() {
		stop_ = true;
		thread_.join();
		close(listener_);
	}

private:
	void answer(Socket client) {
		++requests;
		std::string request;
		char buffer[2048];
		while (request.find("\r\n\r\n") == std::string::npos) {
			const auto n = recv(client, buffer, sizeof(buffer), 0);
			if (n <= 0) break;
			request.append(buffer, size_t(n));
		}
		if (const auto at = request.find("Content-Length: "); at != std::string::npos) {
			const auto whole = request.find("\r\n\r\n") + 4 + size_t(std::atoi(request.c_str() + at + 16));
			while (request.size() < whole) {
				const auto n = recv(client, buffer, sizeof(buffer), 0);
				if (n <= 0) break;
				request.append(buffer, size_t(n));
			}
		}
		std::string reply = special ? special(request) : std::string();
		if (reply.empty()) reply = fromRoutes(request);
		for (size_t sent = 0; sent < reply.size();) {
			const auto n = send(client, reply.data() + sent, int(reply.size() - sent), 0);
			if (n <= 0) break;
			sent += size_t(n);
		}
		close(client);
	}
	std::string fromRoutes(const std::string &request) {
		const auto from = request.find(' ') + 1;
		const auto route = routes.find(request.substr(from, request.find(' ', from) - from));
		if (route != routes.end())
			std::this_thread::sleep_for(std::chrono::duration<double>(route->first.find("/v1/bundles/") == 0 ? delay.load() : catalogDelay.load()));
		const std::string body = route != routes.end() ? route->second : "{}";
		return std::string("HTTP/1.1 ") + (route != routes.end() ? "200 OK" : "404 Not Found") +
		                          "\r\nContent-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
	}
	Socket listener_ = kNone;
	std::atomic<bool> stop_{false};
	std::thread thread_;
};

struct TestWclap {
	std::string id, sha256;
	std::vector<uint8_t> archive;
};

class Sessions {
public:
	SlowStore store;
	TestWclap sine, gain, latency;
	TestWclap restless, noState; // 1500 parameters, one moving by itself, and a state that never works; none at all
	TestWclap events, broken; // a synth that stops at key 62; an effect that takes no state

	explicit Sessions(const std::string &archives) {
		namespace fs = plugincircuit::fs;
		home_ = scratchHome("sessions");
		sine = add(archives, "sine");
		gain = add(archives, "gain");
		latency = add(archives, "latency");
		events = add(archives, "param-events");
		broken = add(archives, "broken-state");
		restless = add(archives, "restless");
		noState = add(archives, "no-state");
	}
	~Sessions() {
		if (failures) explain();
		std::error_code ec;
		plugincircuit::fs::remove_all(home_, ec);
	}

	// after a failure: what the plugin logged and what is in its folders
	static void explain() {
		namespace fs = plugincircuit::fs;
		std::ifstream log(plugincircuit::Paths::root() / "logs" / "plugin-circuit.log", std::ios::binary);
		const std::string text((std::istreambuf_iterator<char>(log)), {});
		std::printf("--- the log's end\n%s\n--- packages\n", text.substr(text.size() > 6000 ? text.size() - 6000 : 0).c_str());
		std::error_code ec;
		for (fs::recursive_directory_iterator it(plugincircuit::Paths::packages(), ec), end; !ec && it != end; it.increment(ec))
			std::printf("%s\n", plugincircuit::utf8(it->path().lexically_relative(plugincircuit::Paths::packages())).c_str());
	}

	void cache(const TestWclap &w) {
		std::string sha, error;
		CHECK(!plugincircuit::Catalog::installArchive(w.archive, sha, error).empty(), "%s", error.c_str());
	}
	// the package is gone, and the store needs `seconds` for it
	void slow(const TestWclap &w, double seconds) {
		std::error_code ec;
		plugincircuit::fs::remove_all(plugincircuit::Paths::packages() / w.sha256, ec);
		if (ec) std::printf("note: %s stays in part, as Windows keeps the folder of a loaded plugin: %s\n", w.id.c_str(), plugincircuit::errorText(ec).c_str());
		store.delay = seconds;
	}
	// what a DAW saved; `level` is the plugin's one parameter in dB
	static std::vector<uint8_t> state(const TestWclap &w, double level) {
		plugincircuit::HostState s;
		s.pluginId = w.id;
		s.pluginName = "Test";
		s.packageSha256 = w.sha256;
		s.innerParams[0] = level;
		return plugincircuit::encodeState(s);
	}

	TestWclap addFile(const std::string &file, const std::string &id) { // any archive
		std::ifstream f(file, std::ios::binary);
		TestWclap w;
		w.archive.assign(std::istreambuf_iterator<char>(f), {});
		CHECK(!w.archive.empty(), "no %s", file.c_str());
		w.id = id;
		w.sha256 = plugincircuit::sha256Hex(w.archive.data(), w.archive.size());
		store.routes["/v1/plugins/" + w.id] = R"({"id":")" + w.id + R"(","name":"Test","package":{"id":"test","sha256":")" + w.sha256 + R"("}})";
		store.routes["/v1/bundles/" + w.sha256] = std::string(w.archive.begin(), w.archive.end());
		return w;
	}

private:
	TestWclap add(const std::string &archives, const std::string &name) {
		return addFile(archives + "/test-" + name + ".wclap.tar.gz", "studio.plugincircuit.test." + name);
	}
	plugincircuit::fs::path home_;
};

// What the tests feed and expect: an effect gets kInput all the time, and test-gain at kGainDb turns it into kGained
constexpr float kInput = 0.5f;
constexpr double kGainDb = -20;
constexpr float kGained = 0.05f;
inline bool near(float a, float b) { return std::fabs(a - b) < 0.002f; }
