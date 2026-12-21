// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "storage/settings_codec.h"

#include <nuski/core/theme.h>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace nuski::ui {
class UiContext;
}  // namespace nuski::ui

namespace todobench {

struct ThemePreset {
    std::string id;
    std::string label;
    std::string description;
};

enum class PaletteRole {
    Window,
    Surface,
    Alternate,
    Text,
    Muted,
    Button,
    ButtonText,
    Accent,
    SelectedText,
    Border,
    Link
};

struct ThemeColorRole {
    std::string key;
    std::string label;
    PaletteRole role;
};

struct AppPalette {
    nuski::Color window{};
    nuski::Color surface{};
    nuski::Color alternate{};
    nuski::Color text{};
    nuski::Color muted{};
    nuski::Color button{};
    nuski::Color button_text{};
    nuski::Color accent{};
    nuski::Color selected_text{};
    nuski::Color border{};
    nuski::Color link{};
    bool dark{false};

    [[nodiscard]] nuski::Color color(PaletteRole role) const noexcept;
    void set_color(PaletteRole role, nuski::Color value) noexcept;
    constexpr bool operator==(const AppPalette&) const = default;
};

using ColorOverrides = std::unordered_map<std::string, std::string>;

const std::vector<ThemePreset>& theme_presets();
const std::vector<ThemeColorRole>& theme_color_roles();
AppPalette system_theme_palette();
AppPalette theme_palette(const std::string& id, const ColorOverrides& overrides, const AppPalette& system);
nuski::ThemeTokens theme_tokens_for(const AppPalette& palette);
const ColorOverrides& theme_overrides(const Settings& settings);
void apply_theme(const Settings& settings, nuski::ui::UiContext& ctx);
bool valid_theme_color(std::string_view color);
std::optional<nuski::Color> parse_hex_color(std::string_view hex);
std::string format_hex_color(nuski::Color color);
double color_contrast(nuski::Color foreground, nuski::Color background);

}  // namespace todobench
