// SPDX-License-Identifier: GPL-3.0-or-later
#include "storage/front_matter_codec.h"
#include "tb_test.h"

#include <string>
#include <variant>

using namespace todobench;

TB_TEST(taskRoundTripPreservesBodyAndUnknownField) {
    const std::string source =
        "---\nschema_version: 1\nkind: task\nid: 123e4567-e89b-12d3-a456-426614174000\ntitle: Review\n"
        "parent_id: null\nstatus: todo\nprevious_open_status: todo\npriority: high\ntags: [release, work]\n"
        "due: null\nrecurrence: null\nreminders: []\norder: 1024\ncreated_at: now\nupdated_at: now\n"
        "completed_at: null\nrevision: rev\ncustom_field: preserved\n---\n\n# Notes\n\n- [ ] Verify\n";
    const auto parsed = parse_task_markdown("task.md", source);
    TB_VERIFY(std::holds_alternative<TaskRecord>(parsed));
    const auto task = std::get<TaskRecord>(parsed);
    TB_COMPARE(task.body, "\n# Notes\n\n- [ ] Verify\n");
    TB_COMPARE(task.unknown_fields.at("custom_field"), "preserved");
    const auto encoded = serialize_task_markdown(task);
    TB_VERIFY(encoded.find("# Notes") != std::string::npos);
    TB_VERIFY(encoded.find("custom_field") != std::string::npos);
}

TB_TEST(futureSchemaIsRejected) {
    const auto result = parse_task_markdown("future.md", "---\nschema_version: 2\nkind: task\n---\n");
    TB_VERIFY(std::holds_alternative<CodecError>(result));
}

TB_TEST(projectRoundTrip) {
    const std::string source =
        "---\nkind: project\nid: 123e4567-e89b-12d3-a456-426614174001\ndisplay_name: Work\n"
        "order: 1024\narchived: false\n---\n";
    const auto parsed = parse_project_markdown("project.md", source);
    TB_VERIFY(std::holds_alternative<ProjectRecord>(parsed));
    const auto project = std::get<ProjectRecord>(parsed);
    TB_COMPARE(project.display_name, "Work");
    TB_VERIFY(serialize_project_markdown(project).find("display_name: Work") != std::string::npos);
}

TB_TEST_MAIN()
