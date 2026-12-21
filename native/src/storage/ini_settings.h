// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace todobench {

class IniSettingsStore {
public:
    enum class Mode {
        read_write,
        read_only,
    };

    explicit IniSettingsStore(std::filesystem::path file_path, Mode mode = Mode::read_write);

    static IniSettingsStore for_state_directory(const std::filesystem::path& state_directory,
                                                Mode mode = Mode::read_write);
    static IniSettingsStore for_user(Mode mode = Mode::read_write);
    static std::filesystem::path settings_path_for_state_directory(
        const std::filesystem::path& state_directory);
    static std::filesystem::path default_user_settings_path();

    const std::filesystem::path& file_path() const noexcept { return file_path_; }
    Mode mode() const noexcept { return mode_; }
    bool read_only() const noexcept { return mode_ == Mode::read_only; }
    bool dirty() const noexcept { return dirty_; }
    std::error_code last_error() const noexcept { return last_error_; }

    bool reload();
    bool sync();

    bool contains(std::string_view key) const;
    bool is_invalid(std::string_view key) const;

    // std::nullopt means that the key is absent or stores Qt's @Invalid() null value.
    std::optional<std::string> string_value(std::string_view key) const;
    std::string string_value_or(std::string_view key, std::string fallback = {}) const;
    bool bool_value(std::string_view key, bool fallback = false) const;

    // std::nullopt means that the key is absent. Qt's @Invalid() converts to an empty list,
    // matching QVariant::toStringList() behavior for a null value.
    std::optional<std::vector<std::string>> string_list_value(std::string_view key) const;
    std::vector<std::string> string_list_value_or(std::string_view key,
                                                  std::vector<std::string> fallback = {}) const;

    bool set_string_value(std::string_view key, std::string value);
    bool set_bool_value(std::string_view key, bool value);
    bool set_string_list_value(std::string_view key, std::vector<std::string> values);
    bool set_invalid(std::string_view key);
    bool remove(std::string_view key);

private:
    enum class EntryKind {
        raw,
        invalid,
        string,
        boolean,
        string_list,
    };

    struct Entry {
        std::string key;
        EntryKind kind{EntryKind::raw};
        std::string serialized;
        std::string text;
        bool boolean{false};
        std::vector<std::string> strings;
    };

    struct Section {
        std::string name;
        std::vector<Entry> entries;
    };

    Section* find_section(std::string_view name);
    const Section* find_section(std::string_view name) const;
    Section& ensure_section(std::string_view name);
    Entry* find_entry(std::string_view key);
    const Entry* find_entry(std::string_view key) const;
    Entry& ensure_general_entry(std::string_view key);

    void parse_content(std::string_view content);
    void parse_line(std::string_view line, Section*& current_section);
    void set_raw_entry(Section& section, std::string key, std::string serialized);
    std::string serialize() const;

    static std::string entry_as_string(const Entry& entry);
    static std::vector<std::string> entry_as_string_list(const Entry& entry);
    static std::optional<bool> entry_as_bool(const Entry& entry);

    std::filesystem::path file_path_;
    Mode mode_{Mode::read_write};
    std::vector<Section> sections_;
    bool dirty_{false};
    std::error_code last_error_;
};

}  // namespace todobench
