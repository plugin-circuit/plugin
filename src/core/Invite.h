#pragma once
// The closed beta's invite (the website's docs/API.md, "Access"): one per machine and store, sent with every request to
// the store and to nobody else. Never in a session, a log or the page.
//
// Kept in Paths::root()/invite.json, readable by the user only. Not in the macOS keychain: an item there belongs to the
// app that made it, here a DAW, and the next DAW, or the same one after an update, would ask for the user's password.
//
// Any thread but the audio thread.
#include <cstdint>
#include <string>

namespace plugincircuit {

class Invite {
public:
	enum class Access {
		Unknown,  // the store hasn't been asked yet
		Open,     // it needs no invite
		Valid,    //
		Needed,   // it wants one, and there is none
		Rejected, // mistyped, revoked or expired: not sent again, as the store locks out who sends many
		Limited,  // locked out for some minutes, with a valid one, too
	};
	static Access access();
	static bool denied() { return access() == Access::Needed || access() == Access::Rejected || access() == Access::Limited; }
	static bool allowed() { return access() == Access::Valid || access() == Access::Open; }
	static bool worthRetrying(); // allowed(), or a lockout should be over: what was refused may be asked for again
	static std::string user(); // whose invite it is, while it's valid
	// Whether the Build view can publish: not to a store that wants an invite, as its upload (the breadboard repo's)
	// sends none, nor where uploads are closed. True until the store has been asked.
	static bool uploads();
	static bool entered();
	static uint64_t version(); // changes when any of these does

	// "" removes it. "" when done, else the error. The store hasn't seen it yet: check().
	static std::string set(const std::string &code);
	static void check(); // asks the store (blocking)
	static bool worthChecking();
	static void poll(); // another process changed it

	// for the HTTP client
	static std::string tokenFor(const std::string &url); // empty unless the URL is the store's
	static bool refused(const std::string &token) { return !token.empty() && access() == Access::Rejected; }
	static void answered(const std::string &url, const std::string &token, long status);
	static std::string whyDenied(); // for people
	static std::string whyLimited();
};

} // namespace plugincircuit
