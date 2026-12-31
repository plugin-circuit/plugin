// The package in-use lock (core/PackageCache): a loaded package can't be deleted, a listing shows it in use, and a
// lock taken after a delete isn't held. flock on POSIX, LockFileEx on Windows; this runs on both in CI.
#include "ScratchHome.h"
#include "core/Catalog.h"
#include "core/PackageCache.h"
#include "core/Util.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <utility>

using namespace plugincircuit;

static int failures = 0;
#define CHECK(cond)                                                                                                    \
	do {                                                                                                               \
		if (!(cond)) {                                                                                                 \
			std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);                                                \
			++failures;                                                                                                \
		}                                                                                                              \
	} while (0)

static bool listedInUse(const std::string &sha) {
	for (auto &p : PackageCache::list())
		if (p.sha256 == sha) return p.inUse;
	return false;
}

static std::string entry(const std::string &name, const std::string &text, char type = '0') {
	std::string tar(1024, '\0');
	tar.replace(0, name.size(), name);
	std::snprintf(tar.data() + 124, 12, "%011o", unsigned(text.size()));
	tar[156] = type;
	if (type == '1' || type == '2') tar.replace(157, 7, "../../x");
	tar.replace(257, 5, "ustar");
	tar.replace(512, text.size(), text);
	tar.resize((tar.size() + 511) / 512 * 512, '\0');
	return tar;
}

// a .tar.gz, stored without compression
static std::vector<uint8_t> packed(std::string tar) {
	tar.append(1024, '\0');
	const auto n = uint16_t(tar.size());
	std::vector<uint8_t> gz{0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 0, 1, uint8_t(n), uint8_t(n >> 8), uint8_t(~n), uint8_t(uint16_t(~n) >> 8)};
	gz.insert(gz.end(), tar.begin(), tar.end());
	gz.insert(gz.end(), 8, 0); // checksum and size, which nobody reads
	return gz;
}
static std::vector<uint8_t> archive(const std::string &name, const std::string &text, char type = '0') { return packed(entry(name, text, type)); }

// The same names pass, and the same ones are refused, on every system
static void names(const fs::path &home) {
	const auto unpacked = home / "archives" / "names";
	const auto files = [&] {
		std::error_code ec;
		size_t n = 0;
		for (auto &f : fs::recursive_directory_iterator(home, ec)) n += f.is_regular_file();
		return n;
	};
	size_t count = files();
	for (const char *name : {"module.wasm", "./ui/index.html", "ui/a b.js", "ui/console.js", "ui/com.js", "ui/com10", "ui/.hidden", "ui/a..b", "ui/nullable.txt"}) {
		if (const auto e = extractTarGz(archive(name, "x"), unpacked); !e.empty() || files() != ++count) {
			std::printf("FAIL %s: %s\n", name, e.c_str());
			++failures;
		}
	}
	for (const char *name : {"/x", "//server/x", "../x", "ui/../../x", "ui/..", "C:/x", "C:x", "ui/C:/x", "\\x", "\\\\server\\x", "..\\x", "ui\\..\\..\\x",
	                         "ui/.. /x", "ui/.../x", "ui/x.", "ui/x ", "ui/x:stream", "CON", "ui/nul", "ui/Nul.txt", "ui/aux .js", "COM1", "lpt9.wasm", "com\xc2\xb9", "conin$",
	                         "ui/nul/x", "a\nb", "ui/a<b", "ui/a>b", "ui/a\"b", "ui/a|b", "ui/a?b", "ui/*"}) {
		if (extractTarGz(archive(name, "x"), unpacked).empty() || files() != count) {
			std::printf("FAIL %s wasn't refused\n", name);
			++failures;
			count = files();
		}
	}
	for (const char *invalid : {"ui/\xff.wav", "ui/\xc3", "ui/\xc3/x", "ui/\x80", "ui/\xc0\xaf", "ui/\xe0\x80\xaf", "ui/\xed\xa0\x80", "ui/\xf4\x90\x80\x80", "ui/\xe6\x97"})
		CHECK(!extractTarGz(archive(invalid, "x"), unpacked).empty() && files() == count);
	CHECK(extractTarGz(archive("ui/\xf0\x9f\x8e\xb9.png", "x"), unpacked).empty() && files() == ++count);
	for (const auto &[first, second] : {std::pair("ui/both.js", "ui/Both.js"), {"ui/two/a", "ui/Two/b"}, {"ui/two/a", "./UI/b"}})
		CHECK(!extractTarGz(packed(entry(first, "x") + entry(second, "x")), home / "archives" / "case").empty());
	CHECK(extractTarGz(packed(entry("ui/a", "x") + entry("./ui/b", "x") + entry("ui//a", "x")), home / "archives" / "twice").empty());
	count = files();
	std::string deep; // names from a GNU 'L' entry can have any length
	while (deep.size() < 30000) deep += "a/";
	for (const auto &name : {deep + "x", std::string(4097, 'a')})
		CHECK(extractTarGz(packed(entry("././@LongLink", name, 'L') + entry("x", "x")), home / "archives" / "long").starts_with("tar: unsafe path"));
	count = files();
	const std::string umlauts = "ui/gr\xc3\xb6\xc3\x9f" "e \xe6\x97\xa5\xe6\x9c\xac.wav"; // the name has to be the same for the plugin that opens it
	CHECK(extractTarGz(archive(umlauts, "sound"), unpacked).empty());
	std::string text;
	std::ifstream(unpacked / fromUtf8(umlauts), std::ios::binary) >> text;
	CHECK(text == "sound");
	for (const char link : {'1', '2'}) CHECK(!extractTarGz(archive("link", "", link), unpacked).empty());
	CHECK(!fs::exists(fs::symlink_status(unpacked / "link")));
}

int main() {
	const auto home = scratchHome("package-cache");
	names(home);
	// a package as the cache keeps it: <packages>/<sha256>/bundle/<name>.wclap/module.wasm
	const std::string sha(64, 'a');
	const auto bundle = Paths::packages() / sha / "bundle" / "test.wclap";
	fs::create_directories(bundle);
	std::ofstream(bundle / "module.wasm") << "not really wasm";

	{
		PackageCache::InUse held(sha);
		CHECK(held.held());
		CHECK(listedInUse(sha));
		std::string why;
		CHECK(!PackageCache::remove(sha, why));
		CHECK(why == "in use");
		CHECK(fs::exists(Paths::packages() / sha));
		PackageCache::InUse second(sha); // shared: a second instance of the same plugin
		CHECK(second.held());
	}
	CHECK(!listedInUse(sha));
	std::string why;
	CHECK(PackageCache::remove(sha, why));
	CHECK(!fs::exists(Paths::packages() / sha));
	PackageCache::InUse after(sha); // deleted: not held, and the folder isn't recreated
	CHECK(!after.held());
	CHECK(!fs::exists(Paths::packages() / sha));
	PackageCache::InUse bad("not-a-sha");
	CHECK(!bad.held());

	{ // a package that has lost its module, by a virus scanner or somebody's cleaning, is put in place again
		std::string sum, error;
		const auto whole = archive("test.wclap/module.wasm", "x");
		const auto root = Catalog::installArchive(whole, sum, error);
		CHECK(!root.empty());
		fs::remove(root / "module.wasm");
		{
			PackageCache::InUse held(sum);
			CHECK(Catalog::installArchive(whole, sum, error).empty() && error.find("in use") != std::string::npos);
		}
		CHECK(Catalog::installArchive(whole, sum, error) == root && fs::exists(root / "module.wasm"));
		fs::remove_all(Paths::packages() / sum); // nor does a file in its place keep it away
		std::ofstream(Paths::packages() / sum) << "x";
		CHECK(Catalog::installArchive(whole, sum, error) == root);
		for (auto &f : fs::directory_iterator(Paths::packages())) CHECK(f.path().filename() == sum); // nothing is left over
	}

	fs::remove_all(home);
	std::printf(failures ? "%d failure(s)\n" : "PASS: package cache lock\n", failures);
	return failures ? 1 : 0;
}
