// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <filesystem>
#include <nuski/core/json.h>
#include <string>
#include <vector>

struct MdbaseCollection;

namespace todobench::mdbase {

// Read optional bridge fields without inserting missing keys or copying subtrees.
namespace json {
using nuski::core::JsonValue;

inline const JsonValue& member(const JsonValue::Object& object, const char* key) {
    static const JsonValue null;
    const auto it = object.find(key);
    return it == object.end() ? null : it->second;
}

template<class T>
const T& as(const JsonValue& value) {
    static const T empty{};
    const auto* data = value.getIf<T>();
    return data ? *data : empty;
}

template<class T>
const T& get(const JsonValue::Object& object, const char* key) {
    return as<T>(member(object, key));
}
}  // namespace json

struct Diagnostic {
    std::string severity;
    std::string code;
    std::string message;
    std::string path;
    std::string field;
    std::string type_name;
    std::string schema_location;
    nuski::core::JsonValue::Object details;
};

struct Response {
    bool valid{false};
    nuski::core::JsonValue::Object result;
    std::vector<Diagnostic> diagnostics;
    std::string raw_json;
    int return_code{1};
};

std::string bridge_version();

class CollectionHandle final {
public:
    CollectionHandle() = default;
    ~CollectionHandle();
    CollectionHandle(const CollectionHandle&) = delete;
    CollectionHandle& operator=(const CollectionHandle&) = delete;
    CollectionHandle(CollectionHandle&& other) noexcept;
    CollectionHandle& operator=(CollectionHandle&& other) noexcept;

    bool is_open() const { return handle_ != nullptr; }
    std::filesystem::path root() const { return root_; }

    Response inspect() const;
    Response validate(const nuski::core::JsonValue::Object& input) const;
    Response read(const nuski::core::JsonValue::Object& input) const;
    Response query(const nuski::core::JsonValue::Object& input) const;
    Response get_types(const nuski::core::JsonValue::Object& input) const;
    Response list_types() const;
    Response resolve_link(const nuski::core::JsonValue::Object& input) const;

private:
    friend Response open_collection(const std::filesystem::path& root, CollectionHandle& out,
                                    std::string* error);
    MdbaseCollection* handle_{nullptr};
    std::filesystem::path root_;
};

Response open_collection(const std::filesystem::path& root, CollectionHandle& out,
                         std::string* error = nullptr);

}  // namespace todobench::mdbase
