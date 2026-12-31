// A tester's report and the log it is made of (core/Support.h): what is in them, and above all what isn't.
#include "core/Invite.h"
#include "core/Support.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <random>

#if !defined(_WIN32)
#	include <unistd.h>
#endif

using namespace plugincircuit;

static int failures = 0;
#define CHECK(ok, ...)                                                                                                 \
	do {                                                                                                               \
		if (!(ok)) {                                                                                                   \
			std::printf("FAIL %s:%d  %s  ", __FILE__, __LINE__, #ok);                                                   \
			std::printf("" __VA_ARGS__);                                                                               \
			std::printf("\n");                                                                                         \
			++failures;                                                                                                \
		}                                                                                                              \
	} while (0)

static void setEnv(const char *name, const std::string &value) {
#if defined(_WIN32)
	_putenv_s(name, value.c_str());
#else
	setenv(name, value.c_str(), 1);
#endif
}
static std::string read(const fs::path &file) {
	std::ifstream f(file, std::ios::binary);
	return {std::istreambuf_iterator<char>(f), {}};
}
static void cleaned(const std::string &text, const std::string &expected) {
	const auto got = support::clean(text);
	CHECK(got == expected, "%s -> %s", text.c_str(), got.c_str());
}

int main() {
	const auto home = fs::temp_directory_path() / ("plugincircuit support " + std::to_string(std::random_device{}()));
	fs::create_directories(home);
	setEnv("PLUGINCIRCUIT_HOME", home.string());
	setEnv("PLUGINCIRCUIT_API", "https://store.example");

	cleaned("invite PC-ABCDE-12345-FGHJK-67890-MNPQR!", "invite <invite>!");
	cleaned("pcabcde12345fghjk67890mnpqr", "<invite>");
	cleaned("PC ABCDE 12345 FGHJK 67890 MNPQR", "<invite>");
	cleaned("PC speakers are loud, and so are the others in this room", "PC speakers are loud, and so are the others in this room");
	cleaned("/select?type=x&access=pcp_ab-C_1&theme=dark", "/select?type=x&access=<token>&theme=dark");
	cleaned("token pcp_ab-C_1, twice pcp_x", "token <token>, twice <token>");
	cleaned("Authorization: Bearer abc.def", "Authorization: Bearer <token>");
	cleaned("can't open '/Users/lena/My Songs/secret.als' (gone)", "can't open '<path>' (gone)");
	cleaned("can't open /Volumes/Work/My Songs/secret.als", "can't open <path>");
	cleaned("file:///Users/lena/x.js:3", "<path>");
	cleaned("C:\\Users\\lena\\x y.txt", "<path>");
	// brackets, quotes and commas belong to a name as well
	cleaned("can't open /Users/lena/Songs (old)/Secret Band.als", "can't open <path>");
	cleaned("can't open '/Users/lena/Lena's Songs, new [2]/Secret; Band.als' (gone)", "can't open '<path>' (gone)");
	cleaned("{\"file\":\"/Users/lena/Songs (old), 'live'/x.als\",\"code\":2}", "{\"file\":\"<path>\",\"code\":2}");
	cleaned("/x?file=%2FUsers%2Flena%2FSongs%20(old)%2FBand's%2C%20x.als&theme=dark", "/x?file=<path>&theme=dark");
	cleaned(R"({"file":"\/Users\/lena\/Songs (old)\/x.als","code":2})", R"({"file":"<path>","code":2})");
	cleaned("in /Users/lena/a (b)/c\nnext line", "in <path>\nnext line");
	// invites with other dashes, stuck to something, in an address
	cleaned("PC\xe2\x80\x93" "ABCDE\xe2\x80\x93" "12345\xe2\x80\x93" "FGHJK\xe2\x80\x93" "67890\xe2\x80\x93" "MNPQR.", "<invite>.");
	cleaned("codePC-ABCDE-12345-FGHJK-67890-MNPQRand", "code<invite>and");
	cleaned("?q=%22PC-ABCDE-12345-FGHJK-67890-MNPQR%22", "?q=%22<invite>%22");
	cleaned("?q=PC%2DABCDE%2D12345%2DFGHJK%2D67890%2DMNPQR", "?q=<invite>");
	cleaned("ask lena.b+test@mail.example.com, or a@b", "ask <address>, or a@b");
	cleaned("no route to Lenas-MacBook-Pro.local (12)", "no route to <computer> (12)");
	cleaned("Audio Units on macOS, MacBook", "Audio Units on macOS, MacBook");
	cleaned("sha256 mismatch: 9f86d081884c7d659a2feaa0c55ad015a3bf4f1b", "sha256 mismatch: 9f86d081884c7d659a2feaa0c55ad015a3bf4f1b");
#if !defined(_WIN32)
	char computer[256] = "";
	if (gethostname(computer, sizeof(computer) - 1) == 0 && std::string(computer).find("localhost") == std::string::npos && std::string(computer).size() > 3)
		cleaned(std::string("on ") + computer + " now", "on <computer> now");
#endif
#if defined(__APPLE__)
	{ // plugins in the user's own folders beside the installed ones
		const std::string before = std::getenv("HOME"), user = (home / "user").string(), installed = (home / "installed").string();
		setEnv("HOME", user);
		fs::create_directories(user + "/Library/Audio/Plug-Ins/CLAP/PluginCircuit.clap");
		fs::create_directories(user + "/Library/Audio/Plug-Ins/VST3/PluginCircuit.vst3");
		CHECK(support::olderCopies(installed).empty(), "the only ones");
		fs::create_directories(installed + "/Library/Audio/Plug-Ins/CLAP/PluginCircuit.clap");
		CHECK(support::olderCopies(installed) == std::vector<std::string>{"~/Library/Audio/Plug-Ins/CLAP/PluginCircuit.clap"});
		setEnv("HOME", before);
	}
#endif
	cleaned("https://store.example/v1/plugins/com.vendor.x: HTTP 500", "https://store.example/v1/plugins/com.vendor.x: HTTP 500");
	cleaned(utf8(home) + "/packages/ab", "<data>/packages/ab");

	const std::string invite = "PC-ABCDE-12345-FGHJK-67890-MNPQR";
	CHECK(Invite::set(invite).empty());
	support::log("load", "HTTP 500 for " + invite + "\nin /Users/lena/song.als");
	for (int i = 0; i < 100; ++i) support::log("page", "again and again");
	const auto log = home / "logs" / "plugin-circuit.log";
	CHECK(read(log).find("load: HTTP 500 for <invite> in <path>\n") != std::string::npos, "%s", read(log).c_str());
	CHECK(read(log).size() < 300, "a page that repeats itself fills the log");

	std::ofstream(log, std::ios::app) << "an older version wrote " << invite << " and /Users/lena/x\n"; // cleaned again
	fs::path file;
	CHECK(support::saveReport("in: Test Host 1.0\n", file).empty());
	const auto report = read(file);
	CHECK(file.parent_path() == home / "reports");
	for (const char *part : {"Plugin Circuit ", "in: Test Host 1.0", "store: https://store.example", "invite: entered", "settings: {", "Log\n", "HTTP 500"})
		CHECK(report.find(part) != std::string::npos, "%s", part);
	for (const std::string part : {invite, std::string("ABCDE"), std::string("lena"), std::string("song.als"), utf8(home)})
		CHECK(report.find(part) == std::string::npos, "%s", part.c_str());

	for (int i = 0; i < 2000; ++i) support::log("page", std::to_string(i) + std::string(1000, 'x')); // 2 MB
	CHECK(fs::file_size(log) < 600 * 1024 && fs::file_size(home / "logs" / "plugin-circuit.1.log") < 600 * 1024);

	std::error_code ec;
	fs::remove_all(home, ec);
	std::printf(failures ? "%d failure(s)\n" : "PASS\n", failures);
	return failures ? 1 : 0;
}
