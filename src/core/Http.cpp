// Thin adapter over tanh-lib's HttpClient (platform-native HTTPS, vendored in third_party/tanh-net).
#include "core/Invite.h"
#include "core/Util.h"

#include <tanh/net/HttpClient.h>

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

HttpResult httpDownload(const std::string &url, const fs::path &destination, const HttpProgress &progress, long timeoutSeconds) {
	return withInvite(url, timeoutSeconds, true, [&](thl::net::HttpClient &client, std::string &) {
		return client.get_to_file(url, destination, [&](const thl::net::HttpProgress &p) {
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
