// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <filesystem>
#include <string>

namespace todobench {

bool initialize_diagnostics(const std::filesystem::path& state_directory = {});
void log_startup_stage(const std::string& stage);
void set_diagnostics_platform_name(const std::string& platform);
std::string application_diagnostics();
std::string application_log_directory();

}  // namespace todobench
