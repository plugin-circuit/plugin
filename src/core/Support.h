#pragma once
// For a tester's report: a small log in Paths::root()/logs, and one file made of it, the versions and the settings
// (Settings > Support). Nothing is sent: the user passes the file on, or doesn't. Neither holds the invite, a picker's
// token or a path of the user's.
//
// Any thread but the audio thread.
#include "core/Util.h"

#include <string>

namespace plugincircuit::support {

std::string version(); // "0.1.0 (<commit>)"
void log(const std::string &source, const std::string &message);
// without invites, tokens and the user's paths (our own folder's become <data>/...)
std::string clean(std::string text);
// `about`: what the caller knows, one "name: value" per line. The file is in `made`. "" when done, else the error.
std::string saveReport(const std::string &about, fs::path &made);

} // namespace plugincircuit::support
