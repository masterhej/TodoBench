// SPDX-License-Identifier: GPL-3.0-or-later
#include "storage/mdbase_bridge_client.h"
#include "tb_test.h"

#include <nuski/core/json.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <unordered_set>
#include <vector>

using namespace todobench::mdbase;

namespace {

using nuski::core::JsonValue;
using Object = JsonValue::Object;
using Array = JsonValue::Array;

std::filesystem::path fixture_root(const std::string& name) {
    // Tests run with build/dev as CWD via CTest; also handle running from repo root.
    const std::vector<std::filesystem::path> candidates = {
        std::filesystem::path("native/tests/fixtures") / name,
        std::filesystem::path("../native/tests/fixtures") / name,
        std::filesystem::path("../../native/tests/fixtures") / name,
    };
    for (const auto& candidate : candidates) {
        if (std::filesystem::exists(candidate / "mdbase.yaml")) {
            return std::filesystem::weakly_canonical(std::filesystem::absolute(candidate));
        }
    }
    // Fallback: search up from source file location
    return std::filesystem::path(__FILE__).parent_path() / "fixtures" / name;
}

std::string read_bytes(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

std::string compact_json(const Object& object, std::size_t limit = 2000) {
    return JsonValue(object).serialize().substr(0, limit);
}

bool has_enum_diagnostic(const std::vector<Diagnostic>& diagnostics) {
    return std::any_of(diagnostics.begin(), diagnostics.end(), [](const Diagnostic& diagnostic) {
        return diagnostic.code.find("schema_enum") != std::string::npos ||
               diagnostic.code.find("enum") != std::string::npos ||
               diagnostic.message.find("INVALID") != std::string::npos;
    });
}

}  // namespace

TB_TEST(bridgeVersionNonEmpty) {
    const auto version = bridge_version();
    TB_VERIFY(!version.empty());
    TB_VERIFY(version.find("0.1") != std::string::npos ||
              version.find('1') != std::string::npos || !version.empty());
}

TB_TEST(openAndInspectMinimal) {
    const auto root = fixture_root("mdbase-v03-minimal");
    TB_VERIFY2(std::filesystem::exists(root / "mdbase.yaml"), root.string());

    CollectionHandle handle;
    std::string err;
    const auto open = open_collection(root, handle, &err);
    TB_VERIFY2(open.valid, err + " raw=" + open.raw_json.substr(0, 800));
    TB_VERIFY(handle.is_open());
    TB_COMPARE(json::get<std::string>(open.result, "spec_profile"), std::string("v0.3"));

    const auto insp = handle.inspect();
    TB_VERIFY2(insp.valid, compact_json(insp.result));
    const auto& types = json::get<Array>(insp.result, "types");
    TB_COMPARE(types.size(), std::size_t{2});
    std::unordered_set<std::string> names;
    for (const auto& entry : types) {
        names.insert(json::get<std::string>(json::as<Object>(entry), "name"));
    }
    TB_VERIFY(names.contains("task"));
    TB_VERIFY(names.contains("project"));
    // No diagnostics for valid fixture
    const auto& diags = json::get<Array>(insp.result, "diagnostics");
    TB_VERIFY(diags.empty());
}

TB_TEST(readRawAndEffective) {
    const auto root = fixture_root("mdbase-v03-minimal");
    CollectionHandle handle;
    TB_VERIFY(open_collection(root, handle).valid);

    Object input;
    input["path"] = "tasks/a.md";
    const auto first = handle.read(input);
    TB_VERIFY2(first.valid, compact_json(first.result));
    const auto& front = json::get<Object>(first.result, "frontmatter");
    const auto& effective = json::get<Object>(first.result, "effective_frontmatter");
    TB_COMPARE(json::get<std::string>(front, "title"), std::string("Hello minimal"));
    TB_COMPARE(json::get<std::string>(front, "status"), std::string("todo"));
    TB_COMPARE(json::get<std::string>(effective, "status"), std::string("todo"));
    TB_COMPARE(json::get<std::string>(effective, "priority"), std::string("high"));
    TB_VERIFY(first.result.contains("body"));
    TB_VERIFY(json::get<std::string>(first.result, "body").find("Body hello") != std::string::npos);

    // Record that omits status/priority should have them only in effective
    Object input2;
    input2["path"] = "tasks/needs-default.md";
    const auto second = handle.read(input2);
    TB_VERIFY2(second.valid, compact_json(second.result));
    const auto& front2 = json::get<Object>(second.result, "frontmatter");
    const auto& eff2 = json::get<Object>(second.result, "effective_frontmatter");
    TB_VERIFY(!front2.contains("status"));
    TB_VERIFY(!front2.contains("priority"));
    TB_COMPARE(json::get<std::string>(eff2, "status"), std::string("todo"));
    TB_COMPARE(json::get<std::string>(eff2, "priority"), std::string("normal"));
}

TB_TEST(validateAndQuery) {
    const auto root = fixture_root("mdbase-v03-minimal");
    CollectionHandle handle;
    TB_VERIFY(open_collection(root, handle).valid);

    Object validate_in;
    validate_in["path"] = "tasks/a.md";
    const auto validated = handle.validate(validate_in);
    TB_VERIFY2(validated.valid, compact_json(validated.result));

    Object query_in;
    query_in["where"] = "title == 'Hello minimal'";
    const auto queried = handle.query(query_in);
    TB_VERIFY2(queried.valid, compact_json(queried.result));
    const auto& results = json::get<Array>(queried.result, "results");
    TB_COMPARE(results.size(), std::size_t{1});
    TB_COMPARE(json::get<std::string>(json::as<Object>(results.front()), "path"),
               std::string("tasks/a.md"));
}

TB_TEST(resolveLink) {
    const auto root = fixture_root("mdbase-v03-minimal");
    CollectionHandle handle;
    TB_VERIFY(open_collection(root, handle).valid);

    Object input;
    input["path"] = "tasks/a.md";
    input["link"] = "/projects/proj.md";
    const auto resolved = handle.resolve_link(input);
    TB_VERIFY2(resolved.valid, compact_json(resolved.result));
    TB_VERIFY(json::member(resolved.result, "resolved").type() != JsonValue::Type::Null);
    TB_COMPARE(json::get<std::string>(resolved.result, "resolved"), std::string("projects/proj.md"));
    TB_COMPARE(json::get<std::string>(resolved.result, "candidate"), std::string("projects/proj.md"));
    TB_VERIFY(!json::get<bool>(resolved.result, "external"));
}

TB_TEST(invalidFixtureReportsDiagnostics) {
    const auto root = fixture_root("mdbase-v03-invalid");
    TB_VERIFY2(std::filesystem::exists(root / "mdbase.yaml"), root.string());
    CollectionHandle handle;
    const auto open = open_collection(root, handle);
    // Collection should still open (spec 0.3); invalid is per-record
    TB_VERIFY(open.valid);

    Object input;
    input["path"] = "tasks/bad.md";
    const auto read_result = handle.read(input);
    TB_VERIFY2(!read_result.valid, compact_json(read_result.result));
    TB_VERIFY(!read_result.diagnostics.empty());
    TB_VERIFY2(has_enum_diagnostic(read_result.diagnostics), compact_json(read_result.result));

    const auto validated = handle.validate(input);
    TB_VERIFY(!validated.valid);
    TB_VERIFY(!validated.diagnostics.empty());
}

TB_TEST(sourceBytesUnchanged) {
    const auto root = fixture_root("mdbase-v03-minimal");
    const auto target = root / "tasks/a.md";
    const auto before = read_bytes(target);
    CollectionHandle handle;
    TB_VERIFY(open_collection(root, handle).valid);
    Object input;
    input["path"] = "tasks/a.md";
    (void)handle.read(input);
    (void)handle.validate(input);
    Object query_in;
    query_in["where"] = "title == 'Hello minimal'";
    (void)handle.query(query_in);
    const auto after = read_bytes(target);
    TB_COMPARE(before, after);
}

TB_TEST(listTypesAndGetTypes) {
    const auto root = fixture_root("mdbase-v03-minimal");
    CollectionHandle handle;
    TB_VERIFY(open_collection(root, handle).valid);

    const auto listed = handle.list_types();
    TB_VERIFY2(listed.valid, compact_json(listed.result));
    const auto& types = json::get<Array>(listed.result, "types");
    TB_VERIFY(types.size() >= std::size_t{2});

    Object get_types_in;
    get_types_in["path"] = "tasks/a.md";
    const auto got_types = handle.get_types(get_types_in);
    TB_VERIFY2(got_types.valid, compact_json(got_types.result));
    const auto& arr = json::get<Array>(got_types.result, "types");
    TB_VERIFY(arr.size() >= std::size_t{1});
    const bool has_task = std::any_of(arr.begin(), arr.end(), [](const JsonValue& value) {
        return json::as<std::string>(value) == "task";
    });
    TB_VERIFY(has_task);
}

TB_TEST_MAIN()
