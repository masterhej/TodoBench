// SPDX-License-Identifier: GPL-3.0-or-later
#include "tb_test.h"
#include "app/markdown_editor.h"
#include "app/markdown_visual_view.h"
#include "app/markdown_history_view.h"
#include "domain/markdown_validation.h"
#include "storage/attachment_store.h"
#include <fstream>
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

namespace {
struct Notes {
    AgentHarness host{std::make_unique<MarkdownEditor>(), load_test_font()};
    MarkdownEditor& editor = dynamic_cast<MarkdownEditor&>(host.root());
    ui::TextEdit& source = control<ui::TextEdit>(editor, "markdownSource");
    MarkdownVisualView& visual = control<MarkdownVisualView>(editor, "markdownVisual");
    explicit Notes(std::string text = "notes", int mode = 0) {
        editor.set_markdown(text);
        editor.set_active_tab(mode);
        TB_VERIFY(host.settle());
        TB_COMPARE(editor.active_tab(), mode);
    }
    void type(std::string text) {
        auto end = editor.markdown().size();
        if (editor.active_tab() == 1) {
            source.select(end, end);
            host.context().focus(&source);
        } else
            visual.focus_block_for_offset(end, end, end);
        TB_VERIFY(editor.has_note_focus());
        for (char ch : text)
            TB_VERIFY(host.context().dispatch(
                editor, nuski::window::InputEvent{nuski::window::TextInputEvent{std::string(1, ch)}}));
    }
    void round_trip(std::string_view needle) {
        auto result = editor.markdown();
        TB_VERIFY2(result.find(needle) != std::string::npos, needle);
        editor.set_active_tab(1);
        TB_COMPARE(source.text(), result);
        editor.set_active_tab(0);
        TB_COMPARE(editor.markdown(), result);
    }
};
void format_all(MarkdownEditor& editor) {
    editor.insert_heading(2);
    editor.insert_bold();
    editor.insert_italic();
    editor.insert_strikethrough();
    editor.insert_bullets();
    editor.insert_numbered();
    editor.insert_checklist();
    editor.insert_quote();
    editor.insert_code();
    editor.insert_link();
    editor.insert_image();
    editor.insert_table();
}
} // namespace
TB_TEST(historyPreservesPendingEdits) {
    for (int mode : {0, 1}) {
        Notes n("original", mode);
        n.type(" pending edits");
        for (int tab : {2, 0, 1}) {
            n.editor.set_active_tab(tab);
            TB_COMPARE(n.editor.markdown(), "original pending edits");
        }
        TB_VERIFY(n.editor.is_dirty());
    }
}
TB_TEST(formattingCannotMutateProtectedNotes) {
    for (int mode : {0, 1, 2}) {
        Notes n("original", mode);
        n.editor.set_editable(mode == 2);
        format_all(n.editor);
        TB_COMPARE(n.editor.markdown(), "original");
        TB_VERIFY(!n.editor.is_dirty());
        TB_VERIFY(!control(n.editor, "markdownFormatting").states.enabled);
    }
}
TB_TEST(sourceModePreservesUntouchedMarkdown) {
    const std::string text = "# Heading\n\nUnknown   spacing\n- [ ] item\n";
    Notes n(text);
    TB_COMPARE(n.editor.markdown(), text);
    n.editor.set_active_tab(1);
    TB_COMPARE(n.editor.markdown(), text);
    TB_VERIFY(!n.editor.is_dirty());
}
TB_TEST(sourceEditsAreRetainedWhenSwitchingModes) {
    Notes n("plain text", 1);
    n.source.setText("**edited**");
    TB_COMPARE(n.editor.markdown(), "**edited**");
    n.editor.set_active_tab(0);
    n.editor.set_active_tab(1);
    TB_COMPARE(n.editor.markdown(), "**edited**");
    TB_VERIFY(n.editor.is_dirty());
}
TB_TEST(sourceFormattingActionsInsertMarkdown) {
    Notes n("", 1);
    format_all(n.editor);
    for (auto token :
         {"## ", "**", "~~", "1. ", "- [ ] ", "> ", "```", "](url)", "![](assets/image.png)", "| Column |"})
        TB_VERIFY2(n.source.text().find(token) != std::string::npos, token);
    TB_VERIFY(n.editor.is_dirty());
}
TB_TEST(sourceFormattingWrapsSelection) {
    Notes n("important", 1);
    n.source.select(0, n.source.text().size());
    n.editor.insert_bold();
    TB_COMPARE(n.source.text(), "**important**");
}
TB_TEST(attachmentImportUsesSafeRelativeAssetLink) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto root = temporary.path();
    const auto source = root / "source image.png";
    {
        std::ofstream output(source, std::ios::binary);
        output << "attachment bytes";
    }

    const auto result = AttachmentStore::import_file(root / "task", source);
    TB_VERIFY(result.success);
    TB_VERIFY(result.relative_link.starts_with("assets/"));
    TB_VERIFY(result.relative_link.find('/') == result.relative_link.rfind('/'));
    TB_VERIFY(std::filesystem::is_regular_file(result.stored_path));
    TB_COMPARE(std::filesystem::file_size(result.stored_path), static_cast<std::uintmax_t>(16));
}

TB_TEST(attachmentRejectsUnsafeExtension) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto root = temporary.path();
    const auto source = root / "payload.bad extension";
    std::ofstream(source) << "data";

    const auto result = AttachmentStore::import_file(root / "task", source);
    TB_VERIFY(!result.success);
    TB_VERIFY(result.error.find("unsafe") != std::string::npos);
}

TB_TEST(visualValidationFailsClosedWhenUnsupported) {
    const std::string html = "<script>alert(1)</script>\n";
    auto validation = validate_markdown_for_visual(html);
    TB_VERIFY(!validation.supported);
    TB_VERIFY(!validation.message.empty());
    MarkdownEditor editor;
    editor.set_markdown(html);
    TB_VERIFY(!editor.visual_supported());
}
TB_TEST(sourceTypingPreservesInsertedText) {
    Notes n("start", 1);
    n.type(" typed text");
    TB_COMPARE(n.source.text(), "start typed text");
    TB_COMPARE(n.editor.markdown(), n.source.text());
}
TB_TEST(visualTypingPreservesInsertedText) {
    Notes n("start");
    n.type(" typed text");
    TB_COMPARE(n.visual.effective_markdown(), "start typed text");
    TB_COMPARE(n.editor.markdown(), "start typed text");
}
TB_TEST(ordinaryMarkdownEnablesVisualEditing) {
    TB_VERIFY(validate_markdown_for_visual("ordinary notes").supported);
    Notes n("ordinary notes");
    TB_VERIFY(n.editor.visual_supported());
    TB_VERIFY(n.visual.editable());
}
TB_TEST(markCleanClearsDirtyAfterEdit) {
    Notes n("start", 1);
    n.source.setText("start typed");
    TB_VERIFY(n.editor.is_dirty());
    n.editor.mark_clean();
    TB_VERIFY(!n.editor.is_dirty());
    TB_COMPARE(n.editor.markdown(), "start typed");
}
TB_TEST(historyTabShowsSnapshotMarkdown) {
    Notes n;
    n.editor.set_history(
        {{"completion-1", "unused.md", "completion-1", "---\ntitle: Old\n---\n\nPrior notes\n"}});
    n.editor.set_active_tab(2);
    auto& history = control<MarkdownHistoryView>(n.editor, "markdownHistory");
    TB_COMPARE(history.entry_count(), 1u);
    history.set_show_diff(false);
    history.set_find_query("Prior notes");
    TB_COMPARE(history.find_match_count(), 1u);
}
TB_TEST(importBytesWritesSafePngAttachment) {
    tb::test::TempDir temp;
    auto result = AttachmentStore::import_bytes(temp.path() / "task", std::string(16, 'P'), ".png");
    TB_VERIFY(result.success);
    TB_VERIFY(result.relative_link.starts_with("assets/") && result.relative_link.ends_with(".png"));
    TB_VERIFY(std::filesystem::is_regular_file(result.stored_path));
}
TB_TEST(visualChecklistRoundTripsThroughSource) {
    Notes n;
    n.editor.insert_checklist();
    n.round_trip("- [ ]");
}
TB_TEST(visualCodeInsertsWithoutSelection) {
    Notes n;
    n.editor.insert_code();
    n.round_trip("```");
}
TB_TEST(visualCodeWrapsSelection) {
    Notes n("fn");
    n.visual.focus_block_for_offset(0, 0, 2);
    n.editor.insert_code();
    n.round_trip("`fn`");
}
TB_TEST(sourceChecklistSurvivesVisualTab) {
    Notes n("notes", 1);
    n.editor.insert_checklist();
    n.round_trip("- [ ]");
}
TB_TEST(visualQuoteAndHeadingRoundTrip) {
    Notes n;
    n.editor.insert_quote();
    n.round_trip("> ");
    n.editor.set_markdown("Section");
    n.editor.insert_heading(2);
    n.round_trip("## ");
}
TB_TEST(visualBoldInsertsWithoutSelection) {
    Notes n("");
    n.editor.insert_bold();
    n.round_trip("**");
}
TB_TEST(pasteImageImportsPng) {
    tb::test::TempDir temp;
    Notes n("", 1);
    std::string link;
    n.editor.set_image_importer([&](const nuski::gfx::Image& image) {
        auto png = nuski::gfx::encodePng(image);
        TB_VERIFY(!png.empty());
        auto result = AttachmentStore::import_bytes(temp.path(), std::string(png.begin(), png.end()), ".png");
        TB_VERIFY(result.success);
        link = result.relative_link;
        return link;
    });
    nuski::gfx::Image pixel{1, 1, {255, 0, 255, 255}};
    TB_VERIFY(n.editor.paste_image(pixel));
    TB_COMPARE(n.editor.markdown(), "![](" + link + ")");
    TB_COMPARE(std::filesystem::file_size(temp.path() / link), nuski::gfx::encodePng(pixel).size());
    n.editor.set_editable(false);
    TB_VERIFY(!n.editor.paste_image(pixel));
}
TB_TEST(findBarNavigatesAndClearsMatches) {
    Notes n("one\n\nONE", 1);
    n.editor.find_in_notes();
    auto& input = control<ui::LineEdit>(n.editor, "markdownFindInput");
    TB_COMPARE(n.host.context().focused(), &input);
    input.setText("one");
    TB_COMPARE(n.source.selectedText(), "one");
    control<ui::Button>(n.editor, "markdownFindNext").clicked.emit();
    TB_COMPARE(n.source.selectedText(), "ONE");
    control<ui::Button>(n.editor, "markdownFindPrev").clicked.emit();
    TB_COMPARE(n.source.selectedText(), "one");
    n.editor.set_active_tab(0);
    TB_COMPARE(n.visual.find_match_count(), 2u);
    control<ui::Button>(n.editor, "markdownFindClose").clicked.emit();
    TB_VERIFY(!control(n.editor, "markdownFindBar").visible);
    TB_COMPARE(n.visual.find_match_count(), 0u);
}
TB_TEST_MAIN()
