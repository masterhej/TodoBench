// SPDX-License-Identifier: GPL-3.0-or-later
#include "tb_test.h"

#include "storage/ini_settings.h"

#include "app/todobench_embedded_icons.h"
#include "storage/todobench_embedded_workflows.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <type_traits>
#include <vector>

namespace {

namespace fs = std::filesystem;

template <typename Exception, typename Function>
bool throws_expected(Function&& function) {
    try {
        std::forward<Function>(function)();
    } catch (const Exception&) {
        return true;
    } catch (...) {
        return false;
    }
    return false;
}

void write_text_file(const fs::path& path, std::string_view content) {
    std::ofstream output(path, std::ios::binary);
    output.write(content.data(), static_cast<std::streamsize>(content.size()));
}

std::string read_text_file(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

std::size_t temporary_file_count(const fs::path& directory) {
    std::size_t count = 0;
    for (const fs::directory_entry& entry : fs::directory_iterator(directory)) {
        if (entry.path().extension() == ".tmp") ++count;
    }
    return count;
}

}  // namespace

TB_TEST(test_harness_assertions_and_exceptions) {
    TB_VERIFY(true);
    TB_VERIFY2(2 + 2 == 4, "arithmetic remains operational");
    TB_COMPARE(std::string("same"), std::string("same"));

    const bool verify_throws = throws_expected<tb::test::VerificationFailure>([] {
        TB_VERIFY(false);
    });
    const bool verify2_throws = throws_expected<tb::test::VerificationFailure>([] {
        TB_VERIFY2(false, "expected failure");
    });
    const bool compare_throws = throws_expected<tb::test::VerificationFailure>([] {
        TB_COMPARE(1, 2);
    });
    const bool fail_throws = throws_expected<tb::test::VerificationFailure>([] {
        TB_FAIL("expected failure");
    });
    const bool skip_throws = throws_expected<tb::test::TestSkipped>([] {
        TB_SKIP("expected skip");
    });

    TB_VERIFY(verify_throws);
    TB_VERIFY(verify2_throws);
    TB_VERIFY(compare_throws);
    TB_VERIFY(fail_throws);
    TB_VERIFY(skip_throws);
    TB_VERIFY(!tb::test::Suite::instance().tests().empty());
}

TB_TEST(test_temp_dir_lifetime) {
    fs::path saved_path;
    {
        tb::test::TempDir directory;
        saved_path = directory.path();
        TB_VERIFY(directory.is_valid());
        write_text_file(saved_path / "artifact.txt", "content");
        TB_VERIFY(fs::is_regular_file(saved_path / "artifact.txt"));
    }
    TB_VERIFY(!fs::exists(saved_path));
}

TB_TEST(test_signal_recorder) {
    tb::test::SignalRecorder<int, std::string> recorder;
    recorder.record(7, "seven");
    recorder(8, "eight");

    TB_COMPARE(recorder.count(), std::size_t{2});
    TB_VERIFY(!recorder.empty());
    const std::optional<tb::test::SignalRecorder<int, std::string>::tuple_type> first = recorder.first();
    const std::optional<tb::test::SignalRecorder<int, std::string>::tuple_type> last = recorder.last();
    TB_VERIFY(first.has_value());
    TB_VERIFY(last.has_value());
    TB_COMPARE(std::get<0>(*first), 7);
    TB_COMPARE(std::get<1>(*first), std::string("seven"));
    TB_COMPARE(std::get<0>(*last), 8);

    recorder.clear();
    TB_COMPARE(recorder.count(), std::size_t{0});
    TB_VERIFY(recorder.empty());
    TB_VERIFY(!recorder.first().has_value());
}

TB_TEST(test_signal_recorder_wait_and_take_first) {
    tb::test::SignalRecorder<int, std::string> recorder;
    recorder.record(1, "one");
    recorder.record(2, "two");

    const auto taken_first = recorder.take_first();
    TB_VERIFY(taken_first.has_value());
    TB_COMPARE(std::get<0>(*taken_first), 1);
    TB_COMPARE(std::get<1>(*taken_first), std::string("one"));
    TB_COMPARE(recorder.count(), std::size_t{1});

    TB_VERIFY(!recorder.wait(std::chrono::milliseconds(15)));

    std::thread producer([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        (void)recorder.take_first();
        recorder.record(3, "three");
    });
    const bool received_after_take = recorder.wait(std::chrono::milliseconds(1000));
    producer.join();
    TB_VERIFY(received_after_take);
    TB_COMPARE(recorder.count(), std::size_t{1});

    std::thread clearer([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        recorder.clear();
        recorder.record(4, "four");
    });
    const bool received_after_clear = recorder.wait(std::chrono::milliseconds(1000));
    clearer.join();
    TB_VERIFY(received_after_clear);

    const auto taken_last = recorder.take_first();
    TB_VERIFY(taken_last.has_value());
    TB_COMPARE(std::get<0>(*taken_last), 4);
    TB_VERIFY(!recorder.take_first().has_value());
}

TB_TEST(test_embedded_resources) {
    constexpr std::string_view workflows = embedded_workflows_json();
    TB_VERIFY(workflows.starts_with("[\n"));
    TB_VERIFY(workflows.find("\"id\": \"blank\"") != std::string_view::npos);
    TB_VERIFY(workflows.size() > 1024);

    constexpr std::string_view app_icon = embedded_app_icon_svg();
    TB_VERIFY(app_icon.starts_with("<svg"));
    TB_VERIFY(app_icon.find("viewBox=\"0 0 128 128\"") != std::string_view::npos);

    const auto names = embedded_lucide_icon_names();
    TB_VERIFY(names.size() >= 40);
    TB_VERIFY(std::is_sorted(names.begin(), names.end()));
    TB_VERIFY(std::find(names.begin(), names.end(), std::string_view("archive")) != names.end());
    const std::optional<std::string_view> archive = embedded_lucide_svg("archive");
    TB_VERIFY(archive.has_value());
    TB_VERIFY(archive->starts_with("<svg"));
    TB_VERIFY(archive->find("viewBox=\"0 0 24 24\"") != std::string_view::npos);
    TB_VERIFY(!embedded_lucide_svg("definitely-not-an-icon").has_value());

    const bool redo_listed = std::find(names.begin(), names.end(), std::string_view("redo-2")) != names.end();
    TB_COMPARE(redo_listed, embedded_lucide_svg("redo-2").has_value());
}

TB_TEST(test_ini_settings_round_trip_and_atomic_write) {
    tb::test::TempDir temporary;
    const fs::path state = temporary.path() / "state";
    const fs::path settings_path = state / "settings" / "TodoBench" / "TodoBench.ini";
    TB_COMPARE(todobench::IniSettingsStore::settings_path_for_state_directory(state), settings_path);

    const std::vector<std::string> workspaces = {
        "plain",
        "comma, inside",
        "quote \"inside\"",
        "back\\slash",
        "",
        " trailing space ",
    };
    {
        todobench::IniSettingsStore store = todobench::IniSettingsStore::for_state_directory(state);
        TB_COMPARE(store.file_path(), settings_path);
        TB_VERIFY(store.set_string_value("lastWorkspace", workspaces[1]));
        TB_VERIFY(store.set_bool_value("hideToTray", false));
        TB_VERIFY(store.set_string_list_value("recentWorkspaces", workspaces));
        TB_VERIFY(store.sync());
    }

    TB_VERIFY(fs::is_regular_file(settings_path));
    TB_COMPARE(temporary_file_count(settings_path.parent_path()), std::size_t{0});
    const std::string written = read_text_file(settings_path);
    TB_VERIFY(written.find("[General]\n") != std::string::npos);
    TB_VERIFY(written.find("hideToTray=false") != std::string::npos);

    const todobench::IniSettingsStore loaded(settings_path);
    TB_COMPARE(loaded.string_value_or("lastWorkspace"), workspaces[1]);
    TB_COMPARE(loaded.bool_value("hideToTray", true), false);
    TB_VERIFY(loaded.string_list_value("recentWorkspaces").has_value());
    TB_COMPARE(*loaded.string_list_value("recentWorkspaces"), workspaces);
}

TB_TEST(test_ini_settings_qt_compatible_parsing) {
    tb::test::TempDir temporary;
    const fs::path settings_path = temporary.path() / "qt.ini";
    write_text_file(settings_path,
                    "[General]\n"
                    "lastWorkspace=\"/tmp/qt workspace\"\n"
                    "hideToTray=false\n"
                    "recentWorkspaces=plain, \"comma, inside\", slash\\\\back, "
                    "\"quote \\\"inside\\\"\", escaped\\,comma, \" trailing space \"\n"
                    "nullValue=@Invalid()\n"
                    "unknown=kept verbatim\n"
                    "\n"
                    "[Other]\n"
                    "preserved=yes\n");

    todobench::IniSettingsStore store(settings_path);
    TB_COMPARE(store.string_value_or("lastWorkspace"), std::string("/tmp/qt workspace"));
    TB_COMPARE(store.bool_value("hideToTray", true), false);
    const std::vector<std::string> expected = {
        "plain",
        "comma, inside",
        "slash\\back",
        "quote \"inside\"",
        "escaped,comma",
        " trailing space ",
    };
    TB_VERIFY(store.string_list_value("recentWorkspaces").has_value());
    TB_COMPARE(*store.string_list_value("recentWorkspaces"), expected);
    TB_VERIFY(store.is_invalid("nullValue"));
    TB_VERIFY(!store.string_value("nullValue").has_value());
    TB_VERIFY(store.string_list_value("nullValue").has_value());
    TB_VERIFY(store.string_list_value("nullValue")->empty());

    TB_VERIFY(store.set_bool_value("hideToTray", true));
    TB_VERIFY(store.sync());
    const std::string rewritten = read_text_file(settings_path);
    TB_VERIFY(rewritten.find("unknown=kept verbatim") != std::string::npos);
    TB_VERIFY(rewritten.find("[Other]\npreserved=yes") != std::string::npos);
    TB_VERIFY(rewritten.find("hideToTray=true") != std::string::npos);
}

TB_TEST(test_ini_settings_read_only_never_writes) {
    tb::test::TempDir temporary;
    const fs::path state = temporary.path() / "state";
    const fs::path settings_path = todobench::IniSettingsStore::settings_path_for_state_directory(state);
    {
        todobench::IniSettingsStore store =
            todobench::IniSettingsStore::for_state_directory(state, todobench::IniSettingsStore::Mode::read_only);
        TB_VERIFY(!store.contains("lastWorkspace"));
        TB_VERIFY(!store.set_string_value("lastWorkspace", "/must/not/write"));
        TB_VERIFY(store.sync());
    }
    TB_VERIFY(!fs::exists(settings_path));
    TB_VERIFY(!fs::exists(state / "settings"));

    fs::create_directories(settings_path.parent_path());
    write_text_file(settings_path, "[General]\nlastWorkspace=/safe\nhideToTray=true\n");
    const std::string before = read_text_file(settings_path);
    {
        todobench::IniSettingsStore store(settings_path, todobench::IniSettingsStore::Mode::read_only);
        TB_COMPARE(store.string_value_or("lastWorkspace"), std::string("/safe"));
        TB_VERIFY(store.bool_value("hideToTray"));
        TB_VERIFY(!store.set_bool_value("hideToTray", false));
        TB_VERIFY(store.sync());
    }
    TB_COMPARE(read_text_file(settings_path), before);
}

TB_TEST(test_ini_settings_qt_utf16_hex_escapes) {
    tb::test::TempDir temporary;
    const fs::path settings_path = temporary.path() / "utf16.ini";
    write_text_file(settings_path,
                    "[General]\n"
                    "accent=caf\\x00e9\n"
                    "accentFollowHex=\\x00e9abc\n"
                    "shortHex=\\xe9test\n"
                    "cjk=\\x4e2d\\x6587\n"
                    "emoji=\\xd83d\\xde00\n"
                    "loneSurrogate=\\xd83d\n");

    todobench::IniSettingsStore store(settings_path);
    TB_COMPARE(store.string_value_or("accent"), std::string("caf\xc3\xa9"));
    TB_COMPARE(store.string_value_or("accentFollowHex"), std::string("\xc3\xa9" "abc"));
    TB_COMPARE(store.string_value_or("shortHex"), std::string("\xc3\xa9" "test"));
    TB_COMPARE(store.string_value_or("cjk"), std::string("\xe4\xb8\xad\xe6\x96\x87"));
    TB_COMPARE(store.string_value_or("emoji"), std::string("\xf0\x9f\x98\x80"));
    TB_COMPARE(store.string_value_or("loneSurrogate"), std::string("\xef\xbf\xbd"));

    const std::string control_before_hex = std::string("\x01") + "abcdef";
    TB_VERIFY(store.set_string_value("controlHex", control_before_hex));
    TB_VERIFY(store.sync());
    const std::string serialized = read_text_file(settings_path);
    TB_VERIFY(serialized.find("controlHex=\\x0001abcdef\n") != std::string::npos);

    const todobench::IniSettingsStore reloaded(settings_path);
    TB_COMPARE(reloaded.string_value_or("controlHex"), control_before_hex);
}

TB_TEST(test_ini_settings_invalid_literal_quoted_commas_and_sections) {
    tb::test::TempDir temporary;
    const fs::path settings_path = temporary.path() / "edge.ini";
    write_text_file(settings_path,
                    "[Escaped\\\\Section\\]Name]\n"
                    "kept=1\n");

    {
        todobench::IniSettingsStore store(settings_path);
        TB_VERIFY(store.set_string_value("scalarInvalid", "@Invalid()"));
        TB_VERIFY(store.set_string_value("quotedComma", "alpha, beta"));
        TB_VERIFY(store.set_string_list_value("singleInvalidList", {"@Invalid()"}));
        TB_VERIFY(store.set_string_list_value("mixedList", {"plain", "@Invalid()", "comma, inside"}));
        TB_VERIFY(store.sync());
    }

    const std::string written = read_text_file(settings_path);
    TB_VERIFY(written.find("[Escaped\\\\Section\\]Name]\n") != std::string::npos);
    TB_VERIFY(written.find("quotedComma=\"alpha, beta\"\n") != std::string::npos);
    TB_VERIFY(written.find("\\,") == std::string::npos);
    TB_VERIFY(written.find("singleInvalidList=\\@Invalid()\n") != std::string::npos);

    todobench::IniSettingsStore reloaded(settings_path);
    TB_VERIFY(!reloaded.is_invalid("scalarInvalid"));
    TB_COMPARE(reloaded.string_value_or("scalarInvalid"), std::string("@Invalid()"));
    TB_COMPARE(reloaded.string_value_or("quotedComma"), std::string("alpha, beta"));
    TB_VERIFY(!reloaded.is_invalid("singleInvalidList"));
    TB_VERIFY(reloaded.string_list_value("singleInvalidList").has_value());
    TB_COMPARE(*reloaded.string_list_value("singleInvalidList"), std::vector<std::string>{"@Invalid()"});
    const std::vector<std::string> expected_mixed = {"plain", "@Invalid()", "comma, inside"};
    TB_VERIFY(reloaded.string_list_value("mixedList").has_value());
    TB_COMPARE(*reloaded.string_list_value("mixedList"), expected_mixed);

    TB_VERIFY(reloaded.set_bool_value("resaved", true));
    TB_VERIFY(reloaded.sync());
    TB_VERIFY(read_text_file(settings_path).find("[Escaped\\\\Section\\]Name]\nkept=1\n") != std::string::npos);
}

TB_TEST(test_ini_settings_remove_and_error_handling) {
    tb::test::TempDir temporary;
    const fs::path settings_path = temporary.path() / "remove.ini";
    {
        todobench::IniSettingsStore store(settings_path);
        TB_VERIFY(store.set_string_value("keep", "yes"));
        TB_VERIFY(store.set_string_value("drop", "bye"));
        TB_VERIFY(store.sync());
    }

    {
        todobench::IniSettingsStore read_only(settings_path, todobench::IniSettingsStore::Mode::read_only);
        TB_VERIFY(!read_only.remove("drop"));
        TB_VERIFY(read_only.contains("drop"));
    }

    {
        todobench::IniSettingsStore store(settings_path);
        TB_VERIFY(!store.remove("nonexistent"));
        TB_VERIFY(store.remove("drop"));
        TB_VERIFY(!store.contains("drop"));
        TB_VERIFY(store.dirty());
        TB_VERIFY(store.sync());
    }

    const todobench::IniSettingsStore reloaded(settings_path);
    TB_VERIFY(!reloaded.contains("drop"));
    TB_COMPARE(reloaded.string_value_or("keep"), std::string("yes"));

    todobench::IniSettingsStore directory_store(temporary.path());
    TB_VERIFY(!directory_store.reload());
    TB_VERIFY(static_cast<bool>(directory_store.last_error()));

    todobench::IniSettingsStore empty_path_store(fs::path{});
    TB_VERIFY(!empty_path_store.reload());
    TB_VERIFY(static_cast<bool>(empty_path_store.last_error()));
}

TB_TEST_MAIN()
