// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <filesystem>
#include <stdexcept>
#include <string_view>

namespace host::user_data {
// The Windows standalone launcher uses this base for its normal profile and migration.
#ifdef _WIN32
std::filesystem::path local_app_data();
#endif
// Writable locations for generated Sys files and download staging.
std::filesystem::path generated_fallback();
std::filesystem::path downloads_root();

// Agent copies use the supplied user folder, or a temporary folder owned by this process.
void set_agent_dir(const std::filesystem::path& path);
const std::filesystem::path& agent_dir();
const std::filesystem::path& agent_temp_dir();
void clean_stale_agent_dirs();
bool has_agent_temp_dir();
void remove_agent_temp_dir();

// Check resolved paths before opening them. A normal player launch skips the check.
struct AgentPathError : std::runtime_error { using std::runtime_error::runtime_error; };
void require_agent_path(const std::filesystem::path& path, std::string_view source);
void check_agent_environment_paths();
}
