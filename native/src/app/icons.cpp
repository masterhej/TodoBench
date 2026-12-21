// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/icons.h"

#include "app/todobench_embedded_icons.h"

#include <utility>

namespace todobench {

std::string_view lucide_svg(std::string_view name) {
    return ::embedded_lucide_svg(name).value_or(std::string_view{});
}

nuski::gfx::MaskImage lucide_mask(std::string_view name, unsigned px) {
    if (px == 0) return {};
    const auto svg = lucide_svg(name);
    if (svg.empty()) return {};
    return nuski::gfx::rasterizeSvgMask(svg, px, px).value_or(nuski::gfx::MaskImage{});
}

nuski::ui::IconMask::Provider lucide_mask_provider(std::string name) {
    return [icon_name = std::move(name)](unsigned px) { return lucide_mask(icon_name, px); };
}

nuski::gfx::Image launcher_icon_image(unsigned px) {
    if (px == 0) return {};
    const auto svg = ::embedded_app_icon_svg();
    if (svg.empty()) return {};
    return nuski::gfx::rasterizeSvg(svg, px, px).value_or(nuski::gfx::Image{});
}

void apply_tool_button_icon(nuski::ui::ToolButton& button, std::string name) {
    if (lucide_svg(name).empty()) return;
    std::string key = "lucide:" + name;
    button.setMaskProvider(std::move(key), lucide_mask_provider(std::move(name)));
}

}  // namespace todobench
