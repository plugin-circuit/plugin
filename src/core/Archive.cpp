#include "core/Util.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <map>
#include <choc/containers/choc_zlib.h>
#include <sstream>
#include <string_view>
#include <utility>

namespace plugincircuit {

// Upper bound for an inflated bundle archive (the largest in the catalog today is 89 MB): stops a gzip bomb.
constexpr size_t kMaxInflatedBytes = size_t(1) << 30;

static bool gunzip(const std::vector<uint8_t> &in, std::vector<uint8_t> &out, std::string &error) {
	// Parse the gzip header (RFC 1952) ourselves and inflate the raw deflate payload.
	if (in.size() < 18 || in[0] != 0x1f || in[1] != 0x8b || in[2] != 8) {
		error = "not a gzip file";
		return false;
	}
	uint8_t flags = in[3];
	size_t pos = 10;
	if (flags & 4) { // FEXTRA
		if (pos + 2 > in.size()) { error = "gzip: bad header"; return false; }
		pos += 2 + size_t(in[pos] | (in[pos + 1] << 8));
	}
	if (flags & 8) while (pos < in.size() && in[pos++]) {}  // FNAME
	if (flags & 16) while (pos < in.size() && in[pos++]) {} // FCOMMENT
	if (flags & 2) pos += 2;                                  // FHCRC
	if (pos >= in.size()) { error = "gzip: bad header"; return false; }
	try {
		auto src = std::make_shared<std::istringstream>(std::string(in.begin() + (long)pos, in.end()), std::ios::binary);
		choc::zlib::InflaterStream inflater(src, choc::zlib::InflaterStream::FormatType::deflate);
		out.clear();
		std::vector<char> chunk(1 << 18);
		while (inflater) {
			inflater.read(chunk.data(), (std::streamsize)chunk.size());
			auto n = inflater.gcount();
			if (n <= 0) break;
			if (out.size() + size_t(n) > kMaxInflatedBytes) {
				error = "gzip: archive inflates to more than 1 GiB";
				return false;
			}
			out.insert(out.end(), chunk.data(), chunk.data() + n);
		}
	} catch (const std::exception &e) {
		error = std::string("gzip: ") + e.what();
		return false;
	}
	if (out.empty()) {
		error = "gzip: no data";
		return false;
	}
	return true;
}

static uint64_t parseOctal(const char *p, size_t n) {
	uint64_t v = 0;
	for (size_t i = 0; i < n && p[i]; ++i) {
		if (p[i] == ' ') continue;
		if (p[i] < '0' || p[i] > '7') break;
		v = v * 8 + uint64_t(p[i] - '0');
	}
	return v;
}

// Not CHOC's check: its debug builds stop at some invalid bytes
static bool isUtf8(std::string_view s) {
	while (!s.empty()) {
		const auto first = (unsigned char)s[0];
		const size_t length = first < 0x80 ? 1 : first >= 0xc2 && first < 0xe0 ? 2 : first >= 0xe0 && first < 0xf0 ? 3 : first >= 0xf0 && first < 0xf5 ? 4 : 0;
		if (length == 0 || length > s.size()) return false;
		for (size_t i = 1; i < length; ++i)
			if (((unsigned char)s[i] & 0xc0) != 0x80) return false;
		const auto second = length > 1 ? (unsigned char)s[1] : 0;
		if ((first == 0xe0 && second < 0xa0) || (first == 0xf0 && second < 0x90)) return false;  // longer than needed
		if ((first == 0xed && second >= 0xa0) || (first == 0xf4 && second >= 0x90)) return false; // surrogates, above U+10FFFF
		s.remove_prefix(length);
	}
	return true;
}

static std::string lowerCase(std::string_view s) { // ASCII only
	std::string out(s);
	for (char &c : out)
		if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
	return out;
}

// Names Windows gives to devices, whatever follows a dot
static bool isDevice(std::string_view part) {
	std::string name = lowerCase(part.substr(0, part.find('.')));
	while (!name.empty() && name.back() == ' ') name.pop_back();
	for (const char *device : {"con", "prn", "aux", "nul", "conin$", "conout$"})
		if (name == device) return true;
	if (name.rfind("com", 0) != 0 && name.rfind("lpt", 0) != 0) return false;
	const auto number = std::string_view(name).substr(3);
	return (number.size() == 1 && number[0] >= '0' && number[0] <= '9') || number == "\xc2\xb9" || number == "\xc2\xb2" || number == "\xc2\xb3";
}

constexpr size_t kLongestName = 4096; // macOS and Linux open no longer ones

// A name in an archive: a file or folder below the one it is unpacked into, on every system. The rules are the same
// everywhere, so that a package either works on all of them or on none.
static bool safeName(std::string_view name) {
	if (name.empty() || name.size() > kLongestName || name[0] == '/') return false;
	for (const char c : name)
		if (std::strchr("\\:<>\"|?*", c) || (unsigned char)c < 0x20) return false; // strchr finds 0, too
	while (!name.empty()) {
		const auto part = name.substr(0, name.find('/'));
		name.remove_prefix(std::min(part.size() + 1, name.size()));
		if (part.empty() || part == ".") continue;
		if (part.back() == '.' || part.back() == ' ' || isDevice(part)) return false; // also "..": Windows drops dots and spaces at the end
	}
	return true;
}

// Whether the file or a folder it is in differs from an earlier one only in case: they are one on macOS and Windows and
// two on Linux. `seen` has the names so far, by the number of their folder and their lower case, each with its number.
using Seen = std::map<std::pair<size_t, std::string>, std::pair<std::string, size_t>>;
static bool differsInCase(std::string_view name, Seen &seen) {
	size_t folder = 0;
	while (!name.empty()) {
		const auto part = name.substr(0, name.find('/'));
		name.remove_prefix(std::min(part.size() + 1, name.size()));
		if (part.empty() || part == ".") continue;
		const auto number = seen.size() + 1;
		const auto &[known, itsNumber] = seen.try_emplace({folder, lowerCase(part)}, part, number).first->second;
		if (known != part) return true;
		folder = itsNumber;
	}
	return false;
}

std::string extractTarGz(const std::vector<uint8_t> &gz, const fs::path &destDir) {
	std::vector<uint8_t> tar;
	std::string error;
	if (!gunzip(gz, tar, error)) return error;

	std::error_code ec;
	fs::create_directories(destDir, ec);
	if (ec) return "can't create " + utf8(destDir) + ": " + errorText(ec);

	size_t pos = 0;
	Seen seen;
	std::string longName; // GNU 'L' long names and pax 'path'
	while (pos + 512 <= tar.size()) {
		const char *h = reinterpret_cast<const char *>(tar.data() + pos);
		bool allZero = true;
		for (int i = 0; i < 512; ++i)
			if (h[i]) { allZero = false; break; }
		if (allZero) break;

		std::string name(h, strnlen(h, 100));
		std::string prefix(h + 345, strnlen(h + 345, 155));
		if (std::memcmp(h + 257, "ustar", 5) == 0 && !prefix.empty()) name = prefix + "/" + name;
		uint64_t size = parseOctal(h + 124, 12);
		char type = h[156];
		size_t dataPos = pos + 512;
		size_t next = dataPos + size_t((size + 511) / 512 * 512);
		if (dataPos + size > tar.size()) return "tar: truncated entry " + name;

		if (type == 'L') { // GNU long name for the next entry
			longName.assign(reinterpret_cast<const char *>(tar.data() + dataPos), size);
			while (!longName.empty() && longName.back() == '\0') longName.pop_back();
			pos = next;
			continue;
		}
		if (type == 'x') { // pax header: look for "path="
			std::string pax(reinterpret_cast<const char *>(tar.data() + dataPos), size);
			auto at = pax.find(" path=");
			if (at != std::string::npos) {
				auto end = pax.find('\n', at);
				longName = pax.substr(at + 6, end - (at + 6));
			}
			pos = next;
			continue;
		}
		if (type == 'g') { pos = next; continue; }
		if (!longName.empty()) {
			name = longName;
			longName.clear();
		}
		while (name.rfind("./", 0) == 0) name = name.substr(2);

		if (!name.empty() && name != ".") {
			if (!isUtf8(name)) return "tar: a name isn't UTF-8";
			if (!safeName(name)) return "tar: unsafe path " + name;
			if (differsInCase(name, seen)) return "tar: two names that differ only in case: " + name;
			if (type == '1' || type == '2') return "tar: a link " + name;
			fs::path out;
			try {
				out = destDir / fromUtf8(name);
			} catch (const std::exception &) { // Windows is stricter about UTF-8
				return "tar: a name isn't UTF-8";
			}
			if (type == '5') {
				fs::create_directories(out, ec);
			} else if (type == '0' || type == '\0' || type == '7') {
				fs::create_directories(out.parent_path(), ec);
				std::ofstream f(out, std::ios::binary);
				if (!f) return "can't write " + utf8(out);
				f.write(reinterpret_cast<const char *>(tar.data() + dataPos), (std::streamsize)size);
			} // devices etc. are skipped on purpose
		}
		pos = next;
	}
	return {};
}

fs::path findWclapRoot(const fs::path &dir) {
	std::error_code ec;
	if (fs::exists(dir / "module.wasm", ec)) return dir;
	for (auto it = fs::recursive_directory_iterator(dir, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
		if (ec) break;
		if (it->is_regular_file() && it->path().filename() == "module.wasm") return it->path().parent_path();
	}
	return {};
}

} // namespace plugincircuit
