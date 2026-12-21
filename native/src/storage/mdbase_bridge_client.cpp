// SPDX-License-Identifier: GPL-3.0-or-later
#include "storage/mdbase_bridge_client.h"

#include "todobench_mdbase_bridge.h"

#include <utility>

namespace todobench::mdbase {
namespace {
using nuski::core::JsonValue;
using Object = JsonValue::Object;
using Array = JsonValue::Array;

struct OutputBuffer {
    OutputBuffer() = default;
    OutputBuffer(const OutputBuffer&) = delete;
    OutputBuffer& operator=(const OutputBuffer&) = delete;

    char* data{};
    size_t size{};
    ~OutputBuffer() { todobench_mdbase_free(data, size); }
};

Diagnostic parse_diagnostic(const Object& object) {
    Diagnostic d;
    d.severity = json::get<std::string>(object, "severity");
    d.code = json::get<std::string>(object, "code");
    d.message = json::get<std::string>(object, "message");
    d.path = json::get<std::string>(object, "path");
    d.field = json::get<std::string>(object, "field");
    d.type_name = json::get<std::string>(object, "type");
    d.schema_location = json::get<std::string>(object, "schema_location");
    const auto details = object.find("details");
    if (details != object.end()) {
        const auto& value = details->second;
        if (const auto* fields = value.getIf<Object>()) d.details = *fields;
        else if (value.getIf<Array>()) d.details.emplace("$array", value);
        // Preserve the bridge client's string fallback for scalar details.
        else d.details.emplace("$value", json::as<std::string>(value));
    }
    return d;
}

Response parse_response(int code, const OutputBuffer& buffer) {
    Response response;
    response.return_code = code;
    if (!buffer.data || !buffer.size) {
        response.valid = code == 0;
        return response;
    }
    response.raw_json.assign(buffer.data, buffer.size);
    auto doc = JsonValue::parse(response.raw_json, {.maxDepth = JsonValue::maxDepth}, nullptr);
    if (!doc) return response;
    auto* object = doc->getIf<Object>();
    if (!object) return response;
    response.valid = json::get<bool>(*object, "valid");
    for (const auto& entry : json::get<Array>(*object, "diagnostics")) {
        if (const auto* fields = entry.getIf<Object>())
            response.diagnostics.push_back(parse_diagnostic(*fields));
    }
    const auto result = object->find("result");
    if (result != object->end()) {
        if (auto* fields = result->second.getIf<Object>()) response.result = std::move(*fields);
    }
    return response;
}

Response run_op(MdbaseCollection* handle, int (*op)(MdbaseCollection*, char**, size_t*)) {
    if (!handle) return {};
    OutputBuffer out;
    const int rc = op(handle, &out.data, &out.size);
    return parse_response(rc, out);
}

Response run_op_input(MdbaseCollection* handle,
                      int (*op)(MdbaseCollection*, const char*, size_t, char**, size_t*),
                      const Object& input) {
    if (!handle) return {};
    const auto bytes = input.empty() ? std::string{} : JsonValue(input).serialize();
    OutputBuffer out;
    const int rc = op(handle, bytes.empty() ? nullptr : bytes.data(), bytes.size(),
                      &out.data, &out.size);
    return parse_response(rc, out);
}

}  // namespace

std::string bridge_version() {
    const char* v = todobench_mdbase_version();
    return v ? v : "unknown";
}

CollectionHandle::~CollectionHandle() {
    if (handle_ != nullptr) todobench_mdbase_collection_close(handle_);
}

CollectionHandle::CollectionHandle(CollectionHandle&& other) noexcept
    : handle_(other.handle_), root_(std::move(other.root_)) {
    other.handle_ = nullptr;
}

CollectionHandle& CollectionHandle::operator=(CollectionHandle&& other) noexcept {
    if (this != &other) {
        if (handle_ != nullptr) todobench_mdbase_collection_close(handle_);
        handle_ = other.handle_;
        root_ = std::move(other.root_);
        other.handle_ = nullptr;
    }
    return *this;
}

Response CollectionHandle::inspect() const {
    return run_op(handle_, todobench_mdbase_inspect);
}

Response CollectionHandle::validate(const Object& input) const {
    return run_op_input(handle_, todobench_mdbase_validate, input);
}

Response CollectionHandle::read(const Object& input) const {
    return run_op_input(handle_, todobench_mdbase_read, input);
}

Response CollectionHandle::query(const Object& input) const {
    return run_op_input(handle_, todobench_mdbase_query, input);
}

Response CollectionHandle::get_types(const Object& input) const {
    return run_op_input(handle_, todobench_mdbase_get_types, input);
}

Response CollectionHandle::list_types() const {
    return run_op(handle_, todobench_mdbase_list_types);
}

Response CollectionHandle::resolve_link(const Object& input) const {
    return run_op_input(handle_, todobench_mdbase_resolve_link, input);
}

Response open_collection(const std::filesystem::path& root, CollectionHandle& out,
                         std::string* error) {
    if (out.handle_ != nullptr) {
        todobench_mdbase_collection_close(out.handle_);
        out.handle_ = nullptr;
    }
    const auto utf8_path = root.u8string();
    CollectionHandle opened;
    OutputBuffer buffer;
    const int rc = todobench_mdbase_collection_open(
        reinterpret_cast<const char*>(utf8_path.data()), utf8_path.size(),
        &opened.handle_, &buffer.data, &buffer.size);
    Response r = parse_response(rc, buffer);
    if (rc == 0 && opened.is_open()) {
        opened.root_ = root;
        out = std::move(opened);
    } else if (error) {
        if (!r.diagnostics.empty()) *error = r.diagnostics.front().message;
        else if (!r.raw_json.empty()) *error = r.raw_json;
        else *error = "failed to open collection";
    }
    return r;
}

}  // namespace todobench::mdbase
