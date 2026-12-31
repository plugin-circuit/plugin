#pragma once
// For tests: a Plugin Circuit folder of their own, in place of the user's. Its name has letters of two scripts, as a user's
// name may: no code page of Windows has them all, so it only works as long as nothing makes a path of a plain string.
#include "core/Util.h"

#include <cstdlib>
#include <random>
#include <string>

inline std::filesystem::path scratchHome(const std::string &test) {
	namespace fs = std::filesystem;
	const auto home = fs::canonical(fs::temp_directory_path()) /
	                  plugincircuit::fromUtf8("plugincircuit-" + test + "-" + std::to_string(std::random_device{}()) + " J\xc3\xb6rg \xe6\x97\xa5\xe6\x9c\xac");
	fs::create_directories(home);
#if defined(_WIN32)
	_wputenv_s(L"PLUGINCIRCUIT_HOME", home.c_str());
#else
	setenv("PLUGINCIRCUIT_HOME", home.c_str(), 1);
#endif
	return home;
}
