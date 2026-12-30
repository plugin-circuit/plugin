#include "core/CatalogHealth.h"

#include "core/Invite.h"
#include "core/Util.h"

#include <choc/text/choc_JSON.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <thread>

namespace plugincircuit {

namespace {
std::mutex mutex;
std::condition_variable wake;
std::thread worker;
bool stopping = false, now = false, running = false;
bool exited = false; // the process ends and the mutex goes: clap-wrapper may call the entry's deinit even later
int wanted = 0;
std::deque<uint64_t> asked; // picker tokens still to get
std::map<uint64_t, CatalogHealth::PickerToken> answers;
uint64_t lastAsked = 0;
CatalogHealth::Status current;
std::atomic<uint64_t> versionCounter{1};
double onlineInterval = 30, offlineFirst = 2, offlineMax = 60;

CatalogHealth::PickerToken askForPickerToken(const std::string &base) {
	CatalogHealth::PickerToken out;
	const auto r = httpPostString(base + "/v1/picker-token", "{}", 10);
	if (r.status == 404) return out; // a store from before invites: its picker needs none
	if (!r.ok()) {
		out.error = !r.error.empty() ? r.error : r.status == 401 ? Invite::whyDenied() : r.status == 429 ? Invite::whyLimited() : "HTTP " + std::to_string(r.status);
		return out;
	}
	try {
		out.token = choc::json::parse(r.text())["token"].getWithDefault<std::string>("");
	} catch (...) {
		out.error = "the store's answer wasn't understood";
	}
	return out;
}

void run() { // exits when no editor wants it; want(true) starts it again
	using Clock = std::chrono::steady_clock;
	double backoff = offlineFirst;
	Clock::time_point due{};
	std::unique_lock<std::mutex> lock(mutex);
	while (!stopping && wanted > 0) {
		const std::string base = Paths::apiBase();
		if (!asked.empty()) {
			const auto id = asked.front();
			asked.pop_front();
			lock.unlock();
			auto token = askForPickerToken(base);
			lock.lock();
			answers[id] = std::move(token);
			continue;
		}
		if (!now && Clock::now() < due) {
			wake.wait_until(lock, due, [] { return stopping || now || wanted == 0 || !asked.empty(); });
			continue;
		}
		now = false;
		lock.unlock();
		auto r = httpGetString(base + "/v1/health", 4);
		if (r.ok() && Invite::worthChecking()) { // the health says nothing about it
			Invite::check();
			if (Invite::access() == Invite::Access::Unknown) r.error = "the store didn't say who may use it";
		}
		lock.lock();
		CatalogHealth::Status next;
		next.apiBase = base;
		next.online = r.ok() ? 1 : 0;
		if (!r.ok()) next.error = r.error.empty() ? "HTTP " + std::to_string(r.status) : r.error;
		if (next.online != current.online || next.error != current.error || next.apiBase != current.apiBase) {
			current = next;
			++versionCounter;
		}
		const double wait = current.online == 1 ? onlineInterval : backoff;
		backoff = current.online == 1 ? offlineFirst : std::min(backoff * 2, offlineMax);
		due = Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(wait));
	}
	asked.clear();
	if (wanted == 0) answers.clear();
	running = false;
}
} // namespace

CatalogHealth::Status CatalogHealth::status() {
	std::lock_guard<std::mutex> lock(mutex);
	auto s = current;
	if (s.apiBase.empty()) s.apiBase = Paths::apiBase();
	return s;
}

uint64_t CatalogHealth::version() { return versionCounter.load(); }

void CatalogHealth::want(bool on) {
	std::unique_lock<std::mutex> lock(mutex);
	wanted = std::max(0, wanted + (on ? 1 : -1));
	if (on && !running && !stopping) {
		if (worker.joinable()) { // finished (or finishing its last check)
			lock.unlock();
			worker.join();
			lock.lock();
		}
		if (!running && !worker.joinable()) {
			running = true;
			worker = std::thread(run);
		}
	}
	if (on) now = true; // a newly opened editor gets a fresh answer
	wake.notify_all();
}

void CatalogHealth::checkNow() {
	std::lock_guard<std::mutex> lock(mutex);
	now = true;
	wake.notify_all();
}

uint64_t CatalogHealth::askPickerToken() {
	std::lock_guard<std::mutex> lock(mutex);
	asked.push_back(++lastAsked);
	wake.notify_all();
	return lastAsked;
}

std::optional<CatalogHealth::PickerToken> CatalogHealth::takePickerToken(uint64_t id) {
	std::lock_guard<std::mutex> lock(mutex);
	auto answer = answers.extract(id);
	return answer ? std::optional(std::move(answer.mapped())) : std::nullopt;
}

void CatalogHealth::shutdown() {
	if (exited) return;
	{
		std::lock_guard<std::mutex> lock(mutex);
		stopping = true;
		wake.notify_all();
	}
	if (worker.joinable()) worker.join();
	std::lock_guard<std::mutex> lock(mutex);
	stopping = false; // a host may init the entry again
}

// the thread must not outlive the library: joined at exit should the host never call the entry's deinit
struct JoinAtExit {
	~JoinAtExit() {
		CatalogHealth::shutdown();
		exited = true;
	}
} joinAtExit;

void CatalogHealth::setIntervals(double online, double first, double max) {
	std::lock_guard<std::mutex> lock(mutex);
	onlineInterval = online, offlineFirst = first, offlineMax = max;
}

} // namespace plugincircuit
