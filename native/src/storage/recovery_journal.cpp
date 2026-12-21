// SPDX-License-Identifier: GPL-3.0-or-later
#include "storage/recovery_journal.h"

#include <nuski/core/crypto.h>
#include <nuski/core/fs.h>
#include <nuski/core/json.h>

#include <fstream>
#include <stdexcept>

namespace todobench {
namespace {
using nuski::core::JsonValue;

bool write_record(const std::filesystem::path& path, const JsonValue& record, std::string& error) {
    try {
        return nuski::core::AtomicFile::write(path, record.serialize(4) + '\n', &error, true);
    } catch (const std::invalid_argument& failure) {
        error = failure.what();
        return false;
    }
}

std::string string_field(const JsonValue::Object& object, const char* key) {
    const auto it = object.find(key);
    if (it == object.end()) return {};
    const auto* text = it->second.getIf<std::string>();
    return text ? *text : "";
}

std::optional<JsonValue::Object> read_record(const std::filesystem::path& path, std::string& error) {
    std::ifstream input(path, std::ios::binary);
    if (!input) { error = "unable to read journal: " + path.string(); return std::nullopt; }
    const std::string bytes((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    auto document = JsonValue::parse(bytes);
    auto* object = document ? document->getIf<JsonValue::Object>() : nullptr;
    if (!object || string_field(*object, "id").empty() || string_field(*object, "operation").empty()) {
        error = "invalid recovery journal: " + path.string();
        return std::nullopt;
    }
    return std::move(*object);
}

JournalRecord started_record(const JsonValue::Object& object) {
    JournalRecord record{string_field(object, "id"), string_field(object, "operation"), JournalPhase::Started, {}};
    const auto it = object.find("paths");
    if (it == object.end()) return record;
    if (const auto* paths = it->second.getIf<JsonValue::Array>()) {
        for (const auto& value : *paths) {
            if (const auto* path = value.getIf<std::string>()) record.paths.push_back(*path);
        }
    }
    return record;
}

}  // namespace

RecoveryJournal::RecoveryJournal(std::filesystem::path workspace_root)
    : root_(std::move(workspace_root) / ".todobench" / "recovery") {}

bool RecoveryJournal::begin(const std::string& operation, const std::vector<std::string>& paths,
                            std::string& id, std::string& error) const {
    std::error_code filesystem_error;
    std::filesystem::create_directories(root_, filesystem_error);
    if (filesystem_error) { error = filesystem_error.message(); return false; }
    id = nuski::core::uuidV4();
    JsonValue::Object object{{"id", id}, {"operation", operation}, {"phase", "started"}};
    object["paths"] = JsonValue::Array(paths.begin(), paths.end());
    return write_record(journal_path(id), std::move(object), error);
}

bool RecoveryJournal::complete(const std::string& id, std::string& error) const {
    auto object = read_record(journal_path(id), error);
    if (!object) return false;
    (*object)["phase"] = "completed";
    return write_record(journal_path(id), std::move(*object), error);
}

std::vector<JournalRecord> RecoveryJournal::incomplete(std::string& error) const {
    std::vector<JournalRecord> records;
    if (!std::filesystem::exists(root_)) return records;
    for (const auto& entry : std::filesystem::directory_iterator(root_)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".json") continue;
        const auto object = read_record(entry.path(), error);
        if (!object) return {};
        if (string_field(*object, "phase") != "completed") records.push_back(started_record(*object));
    }
    return records;
}

std::filesystem::path RecoveryJournal::journal_path(const std::string& id) const {
    return root_ / (id + ".json");
}

}  // namespace todobench
