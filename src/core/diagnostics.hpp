// PROJECT DOOMSDAY - runtime and system diagnostics.
#pragma once

#include "config.hpp"
#include "json.hpp"

#include <string>

namespace dd {

constexpr const char* kAppVersion = "1.0.0";

Json diagnostics_json(const Config& cfg);
std::string diagnostics_text(const Config& cfg);
std::string app_version_string();

// Returns the executable's directory (used to find bundled docs).
std::string executable_dir();

} // namespace dd
