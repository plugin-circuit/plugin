// Thin adapter over tanh-lib's HttpClient (platform-native HTTPS, vendored in third_party/tanh-net).
#include "core/Invite.h"
#include "core/Util.h"

#include <tanh/net/HttpClient.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace plugincircuit {

static HttpResult convert(const thl::net::HttpResult &r) {
	HttpResult out;
	out.status = r.m_status == thl::net::HttpStatus::Ok ? 200 : r.m_http_code;
	if (r.m_status != thl::net::HttpStatus::Ok && r.m_status != thl::net::HttpStatus::HttpError)
		out.error = r.m_message.empty() ? "network error" : r.m_message;
	return out;
}

// One request to the store or elsewhere: the store's get the invite, and what it says about it is remembered
template <typename Request>
static HttpResult withInvite(const std::string &url, long timeoutSeconds, bool resume, Request request) {
	const auto token = Invite::tokenFor(url);
	if (Invite::refused(token)) return {.status = 401, .body = {}, .error = {}};
	thl::net::HttpClient client(
	    thl::net::HttpClient::Options{.m_timeout_seconds = (int)timeoutSeconds, .m_allow_resume = resume, .m_bearer_token = token});
	std::string body;
	auto out = convert(request(client, body));
	out.body.assign(body.begin(), body.end());
	Invite::answered(url, token, out.status);
	return out;
}

static constexpr size_t kMaxText = size_t(16) * 1024 * 1024;

HttpResult httpGetString(const std::string &url, long timeoutSeconds) {
	return withInvite(url, timeoutSeconds, false,
	                  [&](thl::net::HttpClient &client, std::string &body) { return client.get_to_string(url, body, kMaxText); });
}

HttpResult httpPostString(const std::string &url, const std::string &json, long timeoutSeconds) {
	return withInvite(url, timeoutSeconds, false, [&](thl::net::HttpClient &client, std::string &body) {
		return client.post_to_string(url, json, "application/json", body, kMaxText);
	});
}

// HttpClient only asks its progress callback when data arrives. This asks meanwhile, so a silent server can't hold us.
class Watch {
public:
	Watch(thl::net::HttpClient &client, const HttpProgress &progress) {
		if (progress) thread_ = std::thread([this, &client, &progress] {
			std::unique_lock<std::mutex> lock(mutex_);
			while (!changed_.wait_for(lock, std::chrono::milliseconds(50), [this] { return over_; }))
				if (!progress(got, total)) client.cancel();
		});
	}
	~Watch() {
		{
			std::lock_guard<std::mutex> lock(mutex_);
			over_ = true;
		}
		changed_.notify_all();
		if (thread_.joinable()) thread_.join();
	}
	std::atomic<uint64_t> got{0}, total{0};

private:
	std::mutex mutex_;
	std::condition_variable changed_;
	bool over_ = false;
	std::thread thread_;
};

HttpResult httpDownload(const std::string &url, const fs::path &destination, const HttpProgress &progress, long timeoutSeconds) {
	return withInvite(url, timeoutSeconds, true, [&](thl::net::HttpClient &client, std::string &) {
		Watch watch(client, progress);
		return client.get_to_file(url, destination, [&](const thl::net::HttpProgress &p) {
			watch.got = p.m_downloaded;
			watch.total = p.m_total;
			return progress ? progress(p.m_downloaded, p.m_total) : true;
		});
	});
}

std::string urlEncode(const std::string &s) {
	static const char *hex = "0123456789ABCDEF";
	std::string out;
	for (unsigned char c : s) {
		if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
			out += char(c);
		} else {
			out += '%';
			out += hex[c >> 4];
			out += hex[c & 15];
		}
	}
	return out;
}

} // namespace plugincircuit
