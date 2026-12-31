#include "core/Util.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <choc/containers/choc_zlib.h>
#include <choc/text/choc_UTF8.h>
#include <sstream>
#include <string_view>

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

// Names Windows gives to devices, whatever follows a dot
static bool isDevice(std::string_view part) {
	std::string name(part.substr(0, part.find('.')));
	while (!name.empty() && name.back() == ' ') name.pop_back();
	for (char &c : name)
		if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
	for (const char *device : {"con", "prn", "aux", "nul", "conin$", "conout$"})
		if (name == device) return true;
	if (name.rfind("com", 0) != 0 && name.rfind("lpt", 0) != 0) return false;
	const auto number = std::string_view(name).substr(3);
	return (number.size() == 1 && number[0] >= '0' && number[0] <= '9') || number == "\xc2\xb9" || number == "\xc2\xb2" || number == "\xc2\xb3";
}

// A name in an archive: a file or folder below the one it is unpacked into, on every system. The rules are the same
// everywhere, so that a package either works on all of them or on none.
static bool safeName(std::string_view name) {
	if (name.empty() || name[0] == '/') return false;
	for (const char c : name)
		if (c == '\\' || c == ':' || (unsigned char)c < 0x20) return false;
	while (!name.empty()) {
		const auto part = name.substr(0, name.find('/'));
		name.remove_prefix(std::min(part.size() + 1, name.size()));
		if (part.empty() || part == ".") continue;
		if (part.back() == '.' || part.back() == ' ' || isDevice(part)) return false; // also "..": Windows drops dots and spaces at the end
	}
	return true;
}

std::string extractTarGz(const std::vector<uint8_t> &gz, const fs::path &destDir) {
	std::vector<uint8_t> tar;
	std::string error;
	if (!gunzip(gz, tar, error)) return error;

	std::error_code ec;
	fs::create_directories(destDir, ec);
	if (ec) return "can't create " + utf8(destDir) + ": " + errorText(ec);

	size_t pos = 0;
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
			if (choc::text::findInvalidUTF8Data(name.data(), name.size())) return "tar: a name isn't UTF-8";
			if (!safeName(name)) return "tar: unsafe path " + name;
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
