// The desktop launcher's headless settings protocol.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <nlohmann/json.hpp>
#include <string>

namespace gx { struct RenderOptions; }

namespace gx::settings_interface {
enum class Platform { Windows, Linux, MacOS };
#ifdef _WIN32
inline constexpr auto kPlatform = Platform::Windows;
#elif defined(__APPLE__)
inline constexpr auto kPlatform = Platform::MacOS;
#else
inline constexpr auto kPlatform = Platform::Linux;
#endif
bool requested(int argc, char** argv);
int run(int argc, char** argv, std::string& output, std::string& error, Platform platform = kPlatform);

// The standalone window edits the live settings snapshot. Its existing save
// loop commits the same changes as the controller and other custom controls.
nlohmann::ordered_json window_description(const RenderOptions& options);
bool edit_window(RenderOptions& options, const std::string& id,
                 const nlohmann::ordered_json& value, std::string& error);
}
