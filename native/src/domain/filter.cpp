// SPDX-License-Identifier: GPL-3.0-or-later
#include "domain/filter.h"

#include <nuski/core/unicode_norm.h>

#include <algorithm>
#include <cctype>
#include <sstream>
#include <string_view>

namespace todobench {
namespace {

std::vector<std::string> tokenize(const std::string& expression) {
    std::vector<std::string> tokens;
    std::string current;
    bool quoted = false;
    for (size_t index = 0; index < expression.size(); ++index) {
        const char character = expression[index];
        if (character == '\\' && index + 1 < expression.size()
            && (expression[index + 1] == '"' || expression[index + 1] == '\\')) {
            current.push_back(expression[++index]);
            continue;
        }
        if (character == '"') {
            quoted = !quoted;
            continue;
        }
        if (std::isspace(static_cast<unsigned char>(character)) && !quoted) {
            if (!current.empty()) tokens.push_back(std::move(current));
            current.clear();
            continue;
        }
        current.push_back(character);
    }
    if (!current.empty()) tokens.push_back(std::move(current));
    return tokens;
}

std::string_view trim_ascii(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) {
        text.remove_prefix(1);
    }
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) {
        text.remove_suffix(1);
    }
    return text;
}

bool is_ascii(std::string_view text) noexcept {
    for (const char ch : text) {
        if (static_cast<unsigned char>(ch) >= 128) return false;
    }
    return true;
}

char ascii_tolower_char(char ch) noexcept {
    return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch + ('a' - 'A')) : ch;
}

bool ascii_contains_ci(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty()) return true;
    if (needle.size() > haystack.size()) return false;
    const char first = ascii_tolower_char(needle.front());
    const std::size_t limit = haystack.size() - needle.size();
    for (std::size_t i = 0; i <= limit; ++i) {
        if (ascii_tolower_char(haystack[i]) != first) continue;
        std::size_t j = 1;
        while (j < needle.size() &&
               ascii_tolower_char(haystack[i + j]) == ascii_tolower_char(needle[j])) {
            ++j;
        }
        if (j == needle.size()) return true;
    }
    return false;
}

std::string ascii_lower(std::string value) {
    for (char& ch : value) ch = ascii_tolower_char(ch);
    return value;
}

std::string normalized(const std::string& value) {
    if (is_ascii(value) || !nuski::core::isValidUtf8(value)) return ascii_lower(value);
    return nuski::core::caseFold(nuski::core::normalizeNfkc(value));
}

bool contains(const std::vector<std::string>& values, const std::string& value) {
    return std::find(values.begin(), values.end(), value) != values.end();
}

bool parse_date(const std::string& value, std::optional<CivilDate>& target) {
    const auto date = CivilDate::parse_iso_date(value);
    if (!date.valid()) return false;
    target = date;
    return true;
}

bool parse_status_list(const std::string& value, std::vector<TaskStatus>& output) {
    std::stringstream stream(value);
    std::string item;
    while (std::getline(stream, item, ',')) {
        TaskStatus status;
        if (!parse_task_status(item, status)) return false;
        output.push_back(status);
    }
    return !output.empty();
}

bool parse_priority_list(const std::string& value, std::vector<Priority>& output) {
    std::stringstream stream(value);
    std::string item;
    while (std::getline(stream, item, ',')) {
        Priority priority;
        if (!parse_priority(item, priority)) return false;
        output.push_back(priority);
    }
    return !output.empty();
}

bool period_matches(const CivilDate& date, const std::string& period, const CivilDate& reference_date) {
    if (period.empty()) return true;
    const auto today = reference_date.valid() ? reference_date : CivilDate::current_local_date();
    if (!today.valid()) return false;
    if (period == "today") return date == today;
    if (period == "overdue") return date < today;
    if (period == "upcoming") {
        const auto horizon = today.add_days(7);
        return date > today && horizon.valid() && date <= horizon;
    }
    return true;
}

bool due_matches(const TaskRecord& task, const FilterSpec& spec, const CivilDate& today) {
    if (!spec.due_from && !spec.due_to && spec.due_period.empty()) return true;
    if (task.due_yaml.empty() || task.due_yaml == "null") return false;
    const auto date = CivilDate::parse_iso_date(trim_ascii(task.due_yaml));
    if (!date.valid()) return false;
    if (!period_matches(date, spec.due_period, today)) return false;
    if (spec.due_from && date < *spec.due_from) return false;
    return !spec.due_to || date <= *spec.due_to;
}

bool apply_daily_filter(const std::string& key, const std::string& value, FilterCompileResult& result) {
    if (key == "due") {
        if (value != "today" && value != "overdue" && value != "upcoming") { result.error = "invalid due period"; return false; }
        result.spec.due_period = value;
        return true;
    }
    if (key == "include_archived") {
        if (value != "true" && value != "false") { result.error = "include_archived must be true or false"; return false; }
        result.spec.include_archived = value == "true";
        return true;
    }
    result.error = "unknown filter field: " + key;
    return false;
}

bool apply_named_filter(const std::string& key, const std::string& value, FilterCompileResult& result) {
    if (key == "tag") {
        result.spec.tags.push_back(value);
        return true;
    }
    if (key == "tag_any") {
        result.spec.tag_match = TagMatch::Any;
        return true;
    }
    if (key == "tag_all") {
        result.spec.tag_match = TagMatch::All;
        return true;
    }
    if (key == "project") {
        result.spec.project_ids.push_back(value);
        return true;
    }
    if (key == "status") {
        if (!parse_status_list(value, result.spec.statuses)) result.error = "invalid status filter";
        return result.error.empty();
    }
    if (key == "priority") {
        if (!parse_priority_list(value, result.spec.priorities)) result.error = "invalid priority filter";
        return result.error.empty();
    }
    if (key == "due_from") {
        if (!parse_date(value, result.spec.due_from)) result.error = "invalid due_from date";
        return result.error.empty();
    }
    if (key == "due_to") {
        if (!parse_date(value, result.spec.due_to)) result.error = "invalid due_to date";
        return result.error.empty();
    }
    return apply_daily_filter(key, value, result);
}

bool field_contains_term(const std::string& field, bool field_ascii,
                         std::optional<std::string>& normalized_field,
                         const std::string& term, bool term_ascii) {
    if (field_ascii && term_ascii) return ascii_contains_ci(field, term);
    if (!normalized_field) normalized_field = normalized(field);
    return normalized_field->find(normalized(term)) != std::string::npos;
}

bool title_matches(const TaskRecord& task, const FilterSpec& spec) {
    if (spec.title_terms.empty() && spec.title_query.empty()) return true;
    const bool title_ascii = is_ascii(task.title);
    const bool body_ascii = is_ascii(task.body);
    std::optional<std::string> title_norm;
    std::optional<std::string> notes_norm;
    const auto matches = [&](const std::string& term) {
        const bool term_ascii = is_ascii(term);
        if (field_contains_term(task.title, title_ascii, title_norm, term, term_ascii)) return true;
        if (task.body.empty()) return false;
        return field_contains_term(task.body, body_ascii, notes_norm, term, term_ascii);
    };
    for (const auto& term : spec.title_terms) {
        if (!matches(term)) return false;
    }
    return !spec.title_terms.empty() || spec.title_query.empty() || matches(spec.title_query);
}

bool tags_match(const TaskRecord& task, const FilterSpec& spec) {
    if (spec.tags.empty()) return true;
    const auto matches = [&task](const std::string& tag) {
        return std::any_of(task.tags.begin(), task.tags.end(), [&tag](const std::string& candidate) {
            return normalized(candidate) == normalized(tag);
        });
    };
    if (spec.tag_match == TagMatch::All) return std::all_of(spec.tags.begin(), spec.tags.end(), matches);
    return std::any_of(spec.tags.begin(), spec.tags.end(), matches);
}

void add_descendant_projects(const std::string& selected,
                             const std::unordered_map<std::string, ProjectRecord>& projects,
                             std::vector<std::string>& ids) {
    for (const auto& [project_id, project] : projects) {
        auto parent = project.parent_id;
        std::vector<std::string> visited;
        while (!parent.empty() && std::find(visited.begin(), visited.end(), parent) == visited.end()) {
            visited.push_back(parent);
            if (parent == selected) {
                ids.push_back(project_id);
                break;
            }
            const auto ancestor = projects.find(parent);
            if (ancestor == projects.end()) break;
            parent = ancestor->second.parent_id;
        }
    }
}

std::vector<std::string> resolve_project_filter(
    const std::string& selected, const std::unordered_map<std::string, ProjectRecord>& projects) {
    std::vector<std::string> ids;
    if (projects.contains(selected)) ids.push_back(selected);
    const auto query = normalized(selected);
    for (const auto& [id, project] : projects) {
        if (normalized(project.display_name) == query && !contains(ids, id)) ids.push_back(id);
    }
    if (ids.empty()) ids.push_back(selected);
    return ids;
}

}  // namespace

std::vector<std::string> filter_tokens(const std::string& expression) {
    std::vector<std::string> result;
    for (const auto& token : tokenize(expression)) {
        result.push_back(quote_filter_token(token));
    }
    return result;
}

std::vector<std::string> filter_token_values(const std::string& expression) {
    return tokenize(expression);
}

std::string quote_filter_token(const std::string& token) {
    std::string escaped;
    for (const char character : token) {
        if (character == '"' || character == '\\') escaped += '\\';
        escaped += character;
    }
    if (token.find_first_of(" \t\r\n\"") != std::string::npos) return "\"" + escaped + "\"";
    return escaped;
}

FilterCompileResult compile_filter(const std::string& expression) {
    FilterCompileResult result;
    for (const auto& token : tokenize(expression)) {
        const auto separator = token.find(':');
        if (separator == std::string::npos) {
            result.spec.title_terms.push_back(token);
            if (!result.spec.title_query.empty()) result.spec.title_query += ' ';
            result.spec.title_query += token;
            continue;
        }
        const auto key = token.substr(0, separator);
        const auto value = token.substr(separator + 1);
        if (value.empty()) {
            result.error = "filter value cannot be empty for " + key;
            return result;
        }
        if (!apply_named_filter(key, value, result)) return result;
    }
    return result;
}

bool matches_filter(const TaskRecord& task, const FilterSpec& spec, const CivilDate& today) {
    if (!title_matches(task, spec)) return false;
    if (!spec.project_ids.empty() && !contains(spec.project_ids, task.project_id)) return false;
    if (!spec.statuses.empty() && std::find(spec.statuses.begin(), spec.statuses.end(), task.status) == spec.statuses.end()) return false;
    if (!spec.priorities.empty() && std::find(spec.priorities.begin(), spec.priorities.end(), task.priority) == spec.priorities.end()) return false;
    if (!tags_match(task, spec)) return false;
    return due_matches(task, spec, today);
}

FilterSpec expand_project_filter(const FilterSpec& spec, const std::unordered_map<std::string, ProjectRecord>& projects) {
    if (spec.project_ids.empty() || !spec.include_subprojects) return spec;
    auto expanded = spec;
    expanded.include_subprojects = false;
    expanded.project_ids.clear();
    for (const auto& selected : spec.project_ids) {
        for (const auto& resolved : resolve_project_filter(selected, projects)) {
            expanded.project_ids.push_back(resolved);
            add_descendant_projects(resolved, projects, expanded.project_ids);
        }
    }
    return expanded;
}

bool matches_filter(const TaskRecord& task, const FilterSpec& spec,
                    const std::unordered_map<std::string, ProjectRecord>& projects,
                    const CivilDate& today) {
    if (!spec.include_archived && project_is_archived(task.project_id, projects)) return false;
    if (spec.project_ids.empty() || !spec.include_subprojects) return matches_filter(task, spec, today);
    return matches_filter(task, expand_project_filter(spec, projects), today);
}

}  // namespace todobench
