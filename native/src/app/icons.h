// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <nuski/gfx/image.h>
#include <nuski/ui/controls.h>
#include <string>
#include <string_view>

namespace todobench {

std::string_view lucide_svg(std::string_view name);
nuski::gfx::MaskImage lucide_mask(std::string_view name, unsigned px = 20);
nuski::ui::IconMask::Provider lucide_mask_provider(std::string name);
nuski::gfx::Image launcher_icon_image(unsigned px = 64);
void apply_tool_button_icon(nuski::ui::ToolButton& button, std::string name);

}  // namespace todobench
