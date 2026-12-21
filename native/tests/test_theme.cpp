// SPDX-License-Identifier: GPL-3.0-or-later
#include "tb_test.h"
#include "app/theme_editor.h"
#include "app/color_picker.h"
#include <nuski/agent/test_harness.h>
#include <nuski/ui/controls.h>
#include <nuski/ui/text_controls.h>
using namespace todobench;
namespace ui = nuski::ui;
using nuski::agent::AgentHarness;

static nuski::gfx::FontFace load_test_font() {
    auto font = nuski::gfx::defaultSystemFont();
    TB_VERIFY(font);
    return nuski::gfx::FontFace::loadFile(font->path, font->face_index).value();
}

template <typename T = ui::Widget> T& control(ui::Widget& root, std::string_view id) {
    auto* result = dynamic_cast<T*>(root.find(id));
    TB_VERIFY2(result, id);
    return *result;
}

TB_TEST(presetContrast) {
    int count = 0;
    for (const auto& preset : theme_presets()) {
        if (preset.id == "system")
            continue;
        ++count;
        auto p = theme_palette(preset.id, {}, system_theme_palette());
        TB_VERIFY2(color_contrast(p.text, p.surface) >= 4.5, preset.id);
        TB_VERIFY2(color_contrast(p.text, p.window) >= 4.5, preset.id);
        TB_VERIFY2(color_contrast(p.button_text, p.button) >= 4.5, preset.id);
        TB_VERIFY2(color_contrast(p.selected_text, p.accent) >= 4.5, preset.id);
        auto tokens = theme_tokens_for(p);
        TB_COMPARE(tokens.text, p.button_text);
        TB_COMPARE(tokens.surfaceRaised, p.button);
        p.button_text = {10, 20, 30};
        TB_VERIFY(theme_tokens_for(p).surfaceHover != tokens.surfaceHover);
    }
    TB_COMPARE(count, 10);
}
TB_TEST(lightIsIndependentOfDesktop) {
    auto light = theme_palette("light", {}, theme_palette("midnight", {}, system_theme_palette()));
    TB_COMPARE(light.surface, parse_hex_color("#ffffff").value());
    TB_VERIFY(light.window.r > 230 && light.window.g > 230 && light.window.b > 230);
    ui::UiContext ctx(load_test_font());
    Settings settings;
    settings.theme = "midnight";
    apply_theme(settings, ctx);
    TB_VERIFY(ctx.theme.surface != light.surface);
    settings.theme = "light";
    apply_theme(settings, ctx);
    TB_COMPARE(ctx.theme.surface, light.surface);
}
TB_TEST(systemRestoresOriginalAppearance) {
    ui::UiContext ctx(load_test_font());
    auto original = system_theme_palette();
    Settings settings;
    settings.theme = "blue";
    apply_theme(settings, ctx);
    TB_VERIFY(!ctx.followSystemTheme);
    settings.theme = "system";
    apply_theme(settings, ctx);
    TB_VERIFY(ctx.followSystemTheme);
    TB_COMPARE(ctx.theme.window, original.window);
    TB_COMPARE(ctx.theme.surface, original.surface);
}
TB_TEST(overridesPersistPerPreset) {
    tb::test::TempDir temp;
    auto path = temp.path() / "settings.json";
    Settings settings;
    settings.theme = "green";
    settings.theme_overrides = {{"green", {{"surface", "#102030"}, {"text", "#abcdef"}}},
                                {"light", {{"accent", "#aabbcc"}}}};
    std::string error;
    TB_VERIFY(save_settings(path, settings, error));
    auto loaded = std::get<Settings>(load_settings(path));
    TB_COMPARE(loaded.theme, settings.theme);
    TB_COMPARE(loaded.theme_overrides, settings.theme_overrides);
    TB_COMPARE(theme_palette(loaded.theme, theme_overrides(loaded), system_theme_palette()).text,
               parse_hex_color("#abcdef").value());
}
TB_TEST(invalidOverridesAreIgnored) {
    auto system = system_theme_palette();
    TB_COMPARE(theme_palette("light", {{"surface", "garbage"}, {"text", "#00000000"}}, system),
               theme_palette("light", {}, system));
}
static nuski::Color preview_surface(const nuski::gfx::SoftwareBackend& frame, nuski::gfx::RectF preview) {
    // Sample the opaque background at the right edge of the preview's search box.
    const auto x = static_cast<unsigned>(preview.right() - 24);
    const auto y = static_cast<unsigned>(preview.y + 48);
    TB_VERIFY(x < frame.width() && y < frame.height());
    auto pixel = frame.pixels().subspan(4 * (y * frame.width() + x), 4);
    TB_COMPARE(pixel[3], 255);
    const bool bgra = frame.format() == nuski::gfx::FramebufferFormat::BGRA8;
    return {pixel[bgra ? 2 : 0], pixel[1], pixel[bgra ? 0 : 2], pixel[3]};
}
TB_TEST(customizerPreviewsAndResets) {
    Settings working;
    working.theme = "light";
    AgentHarness host(std::make_unique<ThemeEditor>(working), load_test_font(), 1100, 850);
    auto& editor = dynamic_cast<ThemeEditor&>(host.root());
    TB_VERIFY(host.settle());
    auto original = host.context().theme.surface;
    auto& field = control<ui::LineEdit>(editor, "themeColor_surface");
    field.setText("#112233");
    TB_VERIFY(host.settle());
    TB_COMPARE(theme_overrides(working).at("surface"), "#112233");
    auto& preview = control(editor, "themePreview");
    TB_VERIFY(preview.visible);
    TB_COMPARE(preview_surface(host.bridge().pixels(), preview.bounds), parse_hex_color("#112233").value());
    TB_COMPARE(host.context().theme.surface, original);
    field.setText("invalid");
    TB_VERIFY(!editor.valid());
    control<ui::Button>(editor, "resetThemeColors").clicked.emit();
    TB_VERIFY(editor.valid());
    TB_VERIFY(theme_overrides(working).empty());
    ColorPickerDialog picker("Surface", original);
    tb::test::SignalRecorder<nuski::Color> chosen;
    auto connection = chosen.connect(picker.colorChosen);
    auto color = parse_hex_color("#112233").value();
    control<ui::LineEdit>(picker, "colorPickerHex").setText("#112233");
    TB_COMPARE(picker.selected_color(), color);
    picker.accept();
    TB_COMPARE(std::get<0>(chosen.at(0)), color);
}
static size_t preset_index(std::string_view id) {
    const auto& presets = theme_presets();
    for (size_t i = 0; i < presets.size(); ++i)
        if (presets[i].id == id)
            return i;
    TB_FAIL("Preset missing");
}
TB_TEST(customizerKeepsPresetsSeparate) {
    Settings working;
    working.theme = "light";
    ThemeEditor editor(working);
    auto& presets = control<ui::ComboBox>(editor, "themePreset");
    auto& field = control<ui::LineEdit>(editor, "themeColor_accent");
    field.setText("#123456");
    presets.select(preset_index("green"));
    TB_VERIFY(field.text().empty());
    field.setText("#abcdef");
    presets.select(preset_index("light"));
    TB_COMPARE(field.text(), "#123456");
    TB_COMPARE(working.theme_overrides.at("green").at("accent"), "#abcdef");
}
TB_TEST_MAIN()
