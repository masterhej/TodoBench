// SPDX-License-Identifier: GPL-3.0-or-later
#include "domain/filter_session.h"
#include "domain/project_filter_labels.h"
#include "tb_test.h"

#include <string>
#include <utility>
#include <vector>

using namespace todobench;

namespace {
ProjectRecord project(std::string id, std::string name, std::string parent = {}) {
    ProjectRecord result;
    result.id = std::move(id);
    result.display_name = std::move(name);
    result.parent_id = std::move(parent);
    return result;
}
}  // namespace

TB_TEST(displaysNamesAndRetainsIds) {
    ProjectFilterLabels labels({{"id", project("id", "Client Work")}});
    const auto display = labels.display_expression("project:id tag:qa");
    TB_COMPARE(display, "project:\"Client Work\" tag:qa");
    TB_COMPARE(labels.canonical_expression(display + " status:todo"), "project:id tag:qa status:todo");
    TB_COMPARE(labels.canonical_expression("project:\"client work\""), "project:id");
}

TB_TEST(distinguishesNestedAndDuplicateNames) {
    ProjectFilterLabels labels({{"a", project("a", "Work")}, {"b", project("b", "Work")},
                               {"c", project("c", "Launch", "a")}, {"d", project("d", "Launch")}});
    TB_COMPARE(labels.display_expression("project:c"), "project:\"Work / Launch\"");
    TB_COMPARE(labels.display_expression("project:b"), "project:\"Work (2)\"");
    TB_COMPARE(labels.canonical_expression(labels.display_expression("project:a project:b project:c project:d")),
               "project:a project:b project:c project:d");
}

TB_TEST(handlesQuotesAndTokenRemoval) {
    ProjectFilterLabels labels({{"id", project("id", "My \"quoted\" \\ project")}});
    const auto display = labels.display_expression("project:id \"release notes\" tag:qa");
    TB_COMPARE(labels.canonical_expression(display), "project:id \"release notes\" tag:qa");
    FilterSession session;
    TB_VERIFY(session.update(display));
    TB_VERIFY(session.remove_token(2));
    TB_COMPARE(labels.canonical_expression(session.expression()), "project:id \"release notes\"");
}

TB_TEST(retainsMissingProjectScope) {
    ProjectFilterLabels labels;
    const std::string expression = "project:13483b91-8b05-4eda-a68e-251a1b322b29";
    const auto display = labels.display_expression(expression);
    TB_COMPARE(display, "project:\"Missing project\"");
    TB_COMPARE(labels.canonical_expression(display), expression);
    TaskRecord unrelated;
    unrelated.project_id = "another-project";
    TB_VERIFY(!matches_filter(unrelated, compile_filter(labels.canonical_expression(display)).spec));
}

TB_TEST(followsRename) {
    ProjectFilterLabels old_labels({{"id", project("id", "Old name")}});
    const auto saved = old_labels.canonical_expression("project:\"Old name\" tag:qa");
    ProjectFilterLabels renamed({{"id", project("id", "New name")}});
    TB_COMPARE(renamed.display_expression(saved), "project:\"New name\" tag:qa");
    TB_COMPARE(renamed.canonical_expression(renamed.display_expression(saved)), saved);
}

TB_TEST(preservesOtherFiltersAndErrors) {
    ProjectFilterLabels labels({{"id", project("id", "Work")}});
    const auto canonical = labels.canonical_expression("project:Work \"release notes\" tag:qa status:todo");
    const auto compiled = compile_filter(canonical);
    const std::vector<std::string> expected_terms{"release notes"};
    const std::vector<std::string> expected_tags{"qa"};
    TB_COMPARE(compiled.spec.title_terms, expected_terms);
    TB_COMPARE(compiled.spec.tags, expected_tags);
    TB_VERIFY(!compile_filter(labels.canonical_expression("project:Work status:invalid")).error.empty());
    TB_COMPARE(labels.canonical_expression("project:Unknown"), "project:Unknown");
}

TB_TEST_MAIN()
