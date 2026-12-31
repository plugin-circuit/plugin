#pragma once
// Waiting for a plugin to load, on a thread the DAW needs back.
#include "core/Util.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <vector>

namespace plugincircuit {

// How long a DAW may be held up. One for all instances in the process: once somebody waited in vain, nobody else waits
// until what they waited for has ended. Else a compiler that hangs would hold up the DAW once for each track.
class LoadWait {
public:
	using Clock = std::chrono::steady_clock;
	constexpr LoadWait(const char *variable, std::chrono::milliseconds usual) : variable_(variable), usual_(usual) {}

private:
	friend class Awaited;
	Clock::time_point until() const {
		if (inVain_.load() > 0) return Clock::now();
		const auto ms = environment(variable_); // tests set it
		return Clock::now() + (ms.empty() ? usual_ : std::chrono::milliseconds(std::atoi(ms.c_str())));
	}
	const char *const variable_;
	const std::chrono::milliseconds usual_;
	std::atomic<int> inVain_{0}; // what was waited for in vain and still runs
};

// What is waited for. Any thread.
class Awaited {
public:
	~Awaited() { end(); }
	bool wait(LoadWait &limit) { // false: it still runs
		std::unique_lock<std::mutex> lock(mutex_);
		const bool patient = limit.inVain_.load() == 0;
		if (changed_.wait_until(lock, limit.until(), [this] { return ended_; })) return true;
		if (patient) {
			inVain_.push_back(&limit);
			++limit.inVain_;
		}
		return false;
	}
	bool wait(std::chrono::milliseconds time) {
		std::unique_lock<std::mutex> lock(mutex_);
		return changed_.wait_for(lock, time, [this] { return ended_; });
	}
	void end() { // whoever does the work, as soon as it's done: nobody else has to come by for it
		{
			std::lock_guard<std::mutex> lock(mutex_);
			ended_ = true;
			forgive();
		}
		changed_.notify_all();
	}
	void abandon() { // nobody needs it any more: others may wait again, though it still runs
		std::lock_guard<std::mutex> lock(mutex_);
		forgive();
	}
	bool ended() const {
		std::lock_guard<std::mutex> lock(mutex_);
		return ended_;
	}

private:
	void forgive() {
		for (auto *limit : inVain_) --limit->inVain_;
		inVain_.clear();
	}
	mutable std::mutex mutex_;
	std::condition_variable changed_;
	bool ended_ = false;
	std::vector<LoadWait *> inVain_;
};

// A call to the DAW that must wait while we are busy. ask() on any thread, the rest on the main thread; whoever gets
// true makes the call.
class HeldCall {
public:
	void hold() { held_ = true; }
	bool ask() {
		asked_ = true; // first, so that release() sees it if we still see held_
		return !held_ && asked_.exchange(false);
	}
	bool release() {
		held_ = false;
		return asked_.exchange(false);
	}

private:
	std::atomic<bool> held_{false}, asked_{false};
};

} // namespace plugincircuit
