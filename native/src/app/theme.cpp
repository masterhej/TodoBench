// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/theme.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <nuski/ui/ui_context.h>
#include <nuski/window/window.h>
#include <span>

namespace todobench {
namespace {

constexpr std::array<nuski::Color AppPalette::*, 11> kRoleMembers{{
    &AppPalette::window,
    &AppPalette::surface,
    &AppPalette::alternate,
    &AppPalette::text,
    &AppPalette::muted,
    &AppPalette::button,
    &AppPalette::button_text,
    &AppPalette::accent,
    &AppPalette::selected_text,
    &AppPalette::border,
    &AppPalette::link,
}};

struct PaletteSeed {
    const char* window;
    const char* surface;
    const char* alternate;
    const char* text;
    const char* muted;
    const char* button;
    const char* accent;
    const char* selected_text;
    const char* border;
};

const std::unordered_map<std::string, PaletteSeed>& seeds() {
    static const std::unordered_map<std::string, PaletteSeed> values{
        {"light", {"#f3f5f7", "#ffffff", "#eaf0f6", "#182230", "#5c6776", "#e6ebf1", "#2563b8", "#ffffff", "#a6b3c2"}},
        {"dark", {"#202124", "#292a2d", "#35363a", "#f1f3f4", "#b3b9c4", "#35363a", "#8ab4f8", "#202124", "#667080"}},
        {"midnight", {"#080b10", "#0d1117", "#161d27", "#e7edf5", "#a0afc2", "#1b2430", "#88baff", "#0b1525", "#46576d"}},
        {"blue", {"#142539", "#192f49", "#213d5a", "#edf5ff", "#b0c9e0", "#2a4765", "#80c7ff", "#102538", "#5b7c9d"}},
        {"green", {"#192a23", "#1e352a", "#294438", "#edf8ef", "#b4cbb9", "#304e3c", "#8dd7a4", "#112c1a", "#658773"}},
        {"brown", {"#30271f", "#3b3026", "#493b2e", "#fff3e4", "#d4bda5", "#534233", "#e7ba85", "#302113", "#9a7c5b"}},
        {"amber", {"#292516", "#342e1b", "#433b22", "#fff1c2", "#d0bc82", "#4b4023", "#f2c45c", "#2b210b", "#9c854a"}},
        {"purple", {"#292138", "#342b46", "#443758", "#f5edff", "#c8b9df", "#4d3e64", "#ccb0ff", "#2c1748", "#8c75a8"}},
        {"rose", {"#faeff1", "#fffafb", "#f5e4e9", "#402632", "#795763", "#efdce3", "#9e365a", "#ffffff", "#b78b9c"}},
        {"paper", {"#f4eedf", "#fffcf2", "#eee7d5", "#39362c", "#6d6555", "#e8dfca", "#706044", "#ffffff", "#a99d83"}}
    };
    return values;
}

constexpr bool is_hex_digit(char ch) noexcept {
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
}

constexpr std::uint8_t hex_nibble(char ch) noexcept {
    if (ch >= '0' && ch <= '9') return static_cast<std::uint8_t>(ch - '0');
    if (ch >= 'a' && ch <= 'f') return static_cast<std::uint8_t>(10 + (ch - 'a'));
    return static_cast<std::uint8_t>(10 + (ch - 'A'));
}

constexpr std::uint8_t hex_byte(char high, char low) noexcept {
    return static_cast<std::uint8_t>((hex_nibble(high) << 4) | hex_nibble(low));
}

constexpr nuski::Color with_alpha(nuski::Color color, std::uint8_t alpha) noexcept {
    color.a = alpha;
    return color;
}

nuski::Color must_parse_hex(std::string_view hex) noexcept {
    return parse_hex_color(hex).value_or(nuski::Color{});
}

AppPalette seed_palette(const PaletteSeed& seed) noexcept {
    AppPalette palette{};
    palette.window = must_parse_hex(seed.window);
    palette.surface = must_parse_hex(seed.surface);
    palette.alternate = must_parse_hex(seed.alternate);
    palette.text = must_parse_hex(seed.text);
    palette.muted = must_parse_hex(seed.muted);
    palette.button = must_parse_hex(seed.button);
    palette.button_text = palette.text;
    palette.accent = must_parse_hex(seed.accent);
    palette.selected_text = must_parse_hex(seed.selected_text);
    palette.border = must_parse_hex(seed.border);
    palette.link = palette.accent;
    palette.dark = nuski::relativeLuminance(palette.window) < 0.5;
    return palette;
}

void populate_status_and_chrome(nuski::ThemeTokens& tokens,
                                const AppPalette& palette,
                                std::span<const nuski::Color> surfaces) noexcept {
    tokens.success = nuski::ensureContrastOnAll({0x34, 0x84, 0x55, 255}, surfaces);
    tokens.onSuccess = nuski::readableText(tokens.success);
    tokens.warning = nuski::ensureContrastOnAll({0xa3, 0x67, 0x13, 255}, surfaces);
    tokens.onWarning = nuski::readableText(tokens.warning);
    tokens.danger = nuski::ensureContrastOnAll({0xc7, 0x47, 0x50, 255}, surfaces);
    tokens.onDanger = nuski::readableText(tokens.danger);
    tokens.info = nuski::ensureContrastOnAll({0x38, 0x7d, 0xb3, 255}, surfaces);
    tokens.onInfo = nuski::readableText(tokens.info);
    tokens.tooltip = palette.surface;
    tokens.onTooltip = palette.text;
    tokens.scrim = {0, 0, 0, static_cast<std::uint8_t>(palette.dark ? 160 : 104)};
    tokens.shadow = {0, 0, 0, static_cast<std::uint8_t>(palette.dark ? 112 : 52)};
    tokens.scrollbar = tokens.borderStrong;
}

}  // namespace

nuski::Color AppPalette::color(PaletteRole role) const noexcept {
    const auto index = static_cast<std::size_t>(role);
    return index < kRoleMembers.size() ? this->*kRoleMembers[index] : nuski::Color{};
}

void AppPalette::set_color(PaletteRole role, nuski::Color value) noexcept {
    const auto index = static_cast<std::size_t>(role);
    if (index < kRoleMembers.size()) this->*kRoleMembers[index] = value;
}

const std::vector<ThemePreset>& theme_presets() {
    static const std::vector<ThemePreset> values{
        {"system", "System", "Your desktop appearance"},
        {"light", "Light", "White editor, cool gray controls, blue selection"},
        {"dark", "Dark", "Soft charcoal and gray"},
        {"midnight", "Midnight", "Near-black surfaces and icy blue accents"},
        {"blue", "Blue", "Deep navy with sky-blue accents"},
        {"green", "Green", "Forest green with mint accents"},
        {"brown", "Brown", "Warm walnut with tan accents"},
        {"amber", "Amber", "Dark bronze with golden accents"},
        {"purple", "Purple", "Plum with lavender accents"},
        {"rose", "Rose", "Pale rose with berry accents"},
        {"paper", "Paper", "Warm cream with sepia accents"}
    };
    return values;
}

const std::vector<ThemeColorRole>& theme_color_roles() {
    static const std::vector<ThemeColorRole> values{
        {"window", "Window background", PaletteRole::Window},
        {"surface", "List and editor background", PaletteRole::Surface},
        {"alternate", "Alternate task rows", PaletteRole::Alternate},
        {"text", "Main text", PaletteRole::Text},
        {"muted", "Secondary / disabled text", PaletteRole::Muted},
        {"button", "Button background", PaletteRole::Button},
        {"button_text", "Button text", PaletteRole::ButtonText},
        {"accent", "Selection and accent", PaletteRole::Accent},
        {"selected_text", "Selected text", PaletteRole::SelectedText},
        {"border", "Borders", PaletteRole::Border},
        {"link", "Links", PaletteRole::Link}
    };
    return values;
}

bool valid_theme_color(std::string_view color) {
    if (color.size() != 7 || color[0] != '#') return false;
    for (std::size_t i = 1; i < color.size(); ++i) {
        if (!is_hex_digit(color[i])) return false;
    }
    return true;
}

std::optional<nuski::Color> parse_hex_color(std::string_view hex) {
    if (!valid_theme_color(hex)) return std::nullopt;
    return nuski::Color{
        hex_byte(hex[1], hex[2]),
        hex_byte(hex[3], hex[4]),
        hex_byte(hex[5], hex[6]),
        255
    };
}

std::string format_hex_color(nuski::Color color) {
    constexpr char kHex[] = "0123456789abcdef";
    std::string out(7, '#');
    out[1] = kHex[(color.r >> 4) & 0x0f];
    out[2] = kHex[color.r & 0x0f];
    out[3] = kHex[(color.g >> 4) & 0x0f];
    out[4] = kHex[color.g & 0x0f];
    out[5] = kHex[(color.b >> 4) & 0x0f];
    out[6] = kHex[color.b & 0x0f];
    return out;
}

AppPalette system_theme_palette() {
    const auto info = nuski::window::querySystemTheme();
    const nuski::Color backdrop = info.dark ? nuski::Color{0, 0, 0, 255} : nuski::Color{255, 255, 255, 255};
    AppPalette palette{};
    palette.dark = info.dark;
    palette.window = nuski::blend(info.windowBg, backdrop);
    palette.surface = nuski::blend(info.surfaceBg, palette.window);
    palette.text = nuski::blend(info.text, palette.surface);
    palette.muted = nuski::blend(info.muted, palette.surface);
    palette.accent = nuski::blend(info.accent, palette.surface);
    palette.alternate = nuski::blend(with_alpha(palette.text, info.dark ? 18 : 12), palette.surface);
    palette.button = nuski::blend(with_alpha(palette.text, info.dark ? 28 : 20), palette.window);
    palette.button_text = palette.text;
    palette.selected_text = nuski::readableText(palette.accent);
    palette.border = nuski::blend(with_alpha(palette.text, info.dark ? 78 : 68), palette.surface);
    palette.link = palette.accent;
    return palette;
}

const ColorOverrides& theme_overrides(const Settings& settings) {
    static const ColorOverrides empty;
    const auto found = settings.theme_overrides.find(settings.theme);
    return found == settings.theme_overrides.end() ? empty : found->second;
}

AppPalette theme_palette(const std::string& id, const ColorOverrides& overrides, const AppPalette& system) {
    const auto found = seeds().find(id);
    AppPalette palette = found == seeds().end() ? system : seed_palette(found->second);
    bool window_overridden = false;
    for (const auto& role : theme_color_roles()) {
        const auto custom = overrides.find(role.key);
        if (custom == overrides.end()) continue;
        const auto parsed = parse_hex_color(custom->second);
        if (!parsed) continue;
        palette.set_color(role.role, *parsed);
        if (role.role == PaletteRole::Window) window_overridden = true;
    }
    if (window_overridden) palette.dark = nuski::relativeLuminance(palette.window) < 0.5;
    return palette;
}

nuski::ThemeTokens theme_tokens_for(const AppPalette& palette) {
    nuski::ThemeTokens tokens{};
    tokens.window = palette.window;
    tokens.surface = palette.surface;
    tokens.surfaceRaised = palette.button;
    tokens.surfaceSunken = palette.alternate;
    tokens.surfaceHover = nuski::blend(with_alpha(palette.button_text, palette.dark ? 20 : 14), palette.button);
    tokens.surfacePressed = nuski::blend(with_alpha(palette.button_text, palette.dark ? 34 : 26), palette.button);
    tokens.text = palette.text;
    tokens.textSecondary = palette.muted;
    tokens.textMuted = palette.muted;
    tokens.textDisabled = nuski::blend(with_alpha(palette.muted, 175), palette.surface);
    tokens.border = palette.border;
    tokens.borderStrong = nuski::blend(with_alpha(palette.text, palette.dark ? 110 : 96), palette.border);
    tokens.divider = nuski::blend(with_alpha(palette.border, 140), palette.surface);
    tokens.accent = palette.accent;
    tokens.onAccent = palette.selected_text;
    tokens.accentHover = nuski::blend(with_alpha(palette.selected_text, 22), palette.accent);
    tokens.accentPressed = nuski::blend(with_alpha(palette.selected_text, 40), palette.accent);
    tokens.focusRing = nuski::ensureContrast(palette.accent, palette.surface, 3.0);
    tokens.selection = palette.accent;
    tokens.onSelection = palette.selected_text;
    tokens.link = palette.link;
    tokens.linkHover = nuski::blend(with_alpha(palette.text, 48), palette.link);
    const std::array surfaces{tokens.window, tokens.surface, tokens.surfaceRaised, tokens.surfaceSunken};
    populate_status_and_chrome(tokens, palette, surfaces);
    return tokens;
}

void apply_theme(const Settings& settings, nuski::ui::UiContext& ctx) {
    const auto& overrides = theme_overrides(settings);
    const auto palette = theme_palette(settings.theme, overrides, system_theme_palette());
    ctx.theme = theme_tokens_for(palette);
    ctx.followSystemTheme = (settings.theme == "system" && overrides.empty());
}

double color_contrast(nuski::Color foreground, nuski::Color background) {
    return nuski::contrast(foreground, background);
}

}  // namespace todobench
