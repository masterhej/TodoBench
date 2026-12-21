// SPDX-License-Identifier: GPL-3.0-or-later
#include "storage/ini_settings.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <sys/stat.h>
#include <thread>

#if defined(_WIN32)
#include <cwchar>
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace todobench {
namespace {

constexpr std::string_view kGeneralSection = "General";
constexpr std::string_view kInvalidMarker = "@Invalid()";

std::string_view trim_view(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    const auto last = text.find_last_not_of(" \t\r\n");
    return text.substr(first, last - first + 1);
}

std::string lower_ascii(std::string_view text) {
    std::string result(text);
    std::transform(result.begin(), result.end(), result.begin(), [](unsigned char value) {
        return static_cast<char>(std::tolower(value));
    });
    return result;
}

bool is_invalid_marker(std::string_view text) { return trim_view(text) == kInvalidMarker; }

int hex_value(char value) {
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
}

void append_hex_escape(std::string& output, unsigned char value) {
    static constexpr char digits[] = "0123456789abcdef";
    output += "\\x00";
    output += digits[(value >> 4U) & 0x0fU];
    output += digits[value & 0x0fU];
}

void append_utf8(std::string& output, std::uint32_t codepoint) {
    if (codepoint <= 0x7fU) {
        output += static_cast<char>(codepoint);
    } else if (codepoint <= 0x7ffU) {
        output += static_cast<char>(0xc0U | (codepoint >> 6U));
        output += static_cast<char>(0x80U | (codepoint & 0x3fU));
    } else if (codepoint <= 0xffffU) {
        output += static_cast<char>(0xe0U | (codepoint >> 12U));
        output += static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3fU));
        output += static_cast<char>(0x80U | (codepoint & 0x3fU));
    } else if (codepoint <= 0x10ffffU) {
        output += static_cast<char>(0xf0U | (codepoint >> 18U));
        output += static_cast<char>(0x80U | ((codepoint >> 12U) & 0x3fU));
        output += static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3fU));
        output += static_cast<char>(0x80U | (codepoint & 0x3fU));
    } else {
        append_utf8(output, 0xfffdU);
    }
}

bool try_parse_hex_unit(std::string_view text, std::size_t start, std::uint16_t& unit,
                        std::size_t& next_index) {
    std::uint32_t value = 0;
    int digits = 0;
    std::size_t pos = start;
    while (digits < 4 && pos < text.size()) {
        const int nibble = hex_value(text[pos]);
        if (nibble < 0) break;
        value = (value << 4U) | static_cast<std::uint32_t>(nibble);
        ++pos;
        ++digits;
    }
    if (digits == 0) return false;
    unit = static_cast<std::uint16_t>(value);
    next_index = pos;
    return true;
}

bool is_high_surrogate(std::uint16_t unit) { return unit >= 0xd800U && unit <= 0xdbffU; }

bool is_low_surrogate(std::uint16_t unit) { return unit >= 0xdc00U && unit <= 0xdfffU; }

void decode_hex_escape(std::string_view text, std::size_t& index, std::string& output) {
    std::uint16_t first = 0;
    std::size_t next_index = 0;
    if (!try_parse_hex_unit(text, index + 1, first, next_index)) return;
    index = next_index - 1;

    if (is_high_surrogate(first) && next_index + 2 < text.size() &&
        text[next_index] == '\\' && text[next_index + 1] == 'x') {
        std::uint16_t second = 0;
        std::size_t after_second = 0;
        if (try_parse_hex_unit(text, next_index + 2, second, after_second) && is_low_surrogate(second)) {
            const std::uint32_t codepoint = 0x10000U +
                                            ((static_cast<std::uint32_t>(first - 0xd800U) << 10U) |
                                             static_cast<std::uint32_t>(second - 0xdc00U));
            append_utf8(output, codepoint);
            index = after_second - 1;
            return;
        }
    }
    if (is_high_surrogate(first) || is_low_surrogate(first)) {
        append_utf8(output, 0xfffdU);
        return;
    }
    append_utf8(output, first);
}

std::string unescape_text(std::string_view text) {
    std::string output;
    output.reserve(text.size());
    for (std::size_t index = 0; index < text.size(); ++index) {
        const char value = text[index];
        if (value != '\\' || index + 1 >= text.size()) {
            output += value;
            continue;
        }
        const char escaped = text[++index];
        switch (escaped) {
            case 'n': output += '\n'; break;
            case 'r': output += '\r'; break;
            case 't': output += '\t'; break;
            case '0': output += '\0'; break;
            case 'x': decode_hex_escape(text, index, output); break;
            default: output += escaped; break;
        }
    }
    return output;
}

bool has_outer_quotes(std::string_view token) {
    if (token.size() < 2 || token.front() != '"') return false;
    bool escaped = false;
    for (std::size_t index = 1; index < token.size(); ++index) {
        if (escaped) {
            escaped = false;
        } else if (token[index] == '\\') {
            escaped = true;
        } else if (token[index] == '"') {
            return index == token.size() - 1;
        }
    }
    return false;
}

std::string decode_scalar(std::string_view serialized) {
    const std::string_view token = trim_view(serialized);
    if (has_outer_quotes(token)) return unescape_text(token.substr(1, token.size() - 2));
    return unescape_text(token);
}

std::vector<std::string_view> split_list_tokens(std::string_view serialized) {
    std::vector<std::string_view> tokens;
    bool in_quotes = false;
    bool escaped = false;
    std::size_t start = 0;
    for (std::size_t index = 0; index < serialized.size(); ++index) {
        const char value = serialized[index];
        if (escaped) {
            escaped = false;
        } else if (value == '\\') {
            escaped = true;
        } else if (value == '"') {
            in_quotes = !in_quotes;
        } else if (value == ',' && !in_quotes) {
            tokens.push_back(trim_view(serialized.substr(start, index - start)));
            start = index + 1;
        }
    }
    tokens.push_back(trim_view(serialized.substr(start)));
    if (tokens.size() > 1 && tokens.back().empty()) tokens.pop_back();
    return tokens;
}

std::vector<std::string> decode_string_list(std::string_view serialized) {
    if (is_invalid_marker(serialized)) return {};
    std::vector<std::string> result;
    for (const std::string_view token : split_list_tokens(serialized)) {
        if (has_outer_quotes(token)) {
            result.push_back(unescape_text(token.substr(1, token.size() - 2)));
        } else {
            result.push_back(unescape_text(token));
        }
    }
    return result;
}

std::optional<bool> parse_bool(std::string_view text) {
    const std::string lowered = lower_ascii(trim_view(text));
    if (lowered == "true" || lowered == "yes" || lowered == "on" || lowered == "1") return true;
    if (lowered == "false" || lowered == "no" || lowered == "off" || lowered == "0") return false;
    return std::nullopt;
}

void append_escaped_character(std::string& output, char character, bool escape_comma) {
    const auto byte = static_cast<unsigned char>(character);
    switch (character) {
        case '\\': output += "\\\\"; return;
        case '"': output += "\\\""; return;
        case '\n': output += "\\n"; return;
        case '\r': output += "\\r"; return;
        case '\t': output += "\\t"; return;
        case ',':
            output += escape_comma ? "\\," : ",";
            return;
        default: break;
    }
    if (byte < 0x20U || byte == 0x7fU) {
        append_hex_escape(output, byte);
    } else {
        output += character;
    }
}

std::string escape_text(std::string_view text, bool escape_comma) {
    std::string output;
    output.reserve(text.size());
    for (const char character : text) append_escaped_character(output, character, escape_comma);
    return output;
}

bool needs_outer_quotes(std::string_view text) {
    return text.empty() || text.front() == ' ' || text.front() == '\t' || text.back() == ' ' ||
           text.back() == '\t' || text.find(',') != std::string_view::npos;
}

std::string escape_value(std::string_view text) {
    if (text == kInvalidMarker) return "\\@Invalid()";
    const bool quoted = needs_outer_quotes(text);
    const std::string escaped = escape_text(text, !quoted);
    return quoted ? ('"' + escaped + '"') : escaped;
}

std::string escape_scalar(std::string_view text) { return escape_value(text); }

std::string escape_list_item(std::string_view text) { return escape_value(text); }

std::string serialize_string_list(const std::vector<std::string>& values) {
    if (values.empty()) return std::string(kInvalidMarker);
    std::string output;
    for (std::size_t index = 0; index < values.size(); ++index) {
        if (index != 0) output += ", ";
        output += escape_list_item(values[index]);
    }
    return output;
}

void append_escaped_control_or_raw(std::string& output, char character, bool force_hex) {
    const auto byte = static_cast<unsigned char>(character);
    if (character == '\n') {
        output += "\\n";
    } else if (character == '\r') {
        output += "\\r";
    } else if (character == '\t') {
        output += "\\t";
    } else if (force_hex || byte < 0x20U || byte == 0x7fU) {
        append_hex_escape(output, byte);
    } else {
        output += character;
    }
}

std::string escape_key(std::string_view key) {
    std::string output;
    output.reserve(key.size());
    for (const char character : key) {
        if (character == '\\' || character == '=' || character == ':') {
            output += '\\';
            output += character;
        } else {
            append_escaped_control_or_raw(output, character, false);
        }
    }
    return output;
}

std::string escape_section_name(std::string_view name) {
    std::string output;
    output.reserve(name.size());
    for (std::size_t index = 0; index < name.size(); ++index) {
        const char character = name[index];
        const bool edge_space = character == ' ' && (index == 0 || index + 1 == name.size());
        if (character == '\\' || character == ']') {
            output += '\\';
            output += character;
        } else {
            append_escaped_control_or_raw(output, character, edge_space);
        }
    }
    return output;
}

std::size_t find_closing_bracket(std::string_view line) {
    bool escaped = false;
    for (std::size_t index = 1; index < line.size(); ++index) {
        const char value = line[index];
        if (escaped) {
            escaped = false;
        } else if (value == '\\') {
            escaped = true;
        } else if (value == ']') {
            return index;
        }
    }
    return std::string_view::npos;
}

std::size_t find_separator(std::string_view line) {
    bool escaped = false;
    for (std::size_t index = 0; index < line.size(); ++index) {
        const char value = line[index];
        if (escaped) {
            escaped = false;
        } else if (value == '\\') {
            escaped = true;
        } else if (value == '=' || value == ':') {
            return index;
        }
    }
    return std::string_view::npos;
}

std::string hex_token(std::uint64_t value) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result(16, '0');
    for (std::size_t index = 0; index < result.size(); ++index) {
        const auto shift = static_cast<unsigned>((15U - index) * 4U);
        result[index] = digits[(value >> shift) & 0x0fU];
    }
    return result;
}

std::filesystem::path temporary_path_for(const std::filesystem::path& target) {
    static std::atomic<std::uint64_t> counter{0};
    const auto now = static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto thread_hash = static_cast<std::uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    const auto nonce = now ^ (thread_hash << 13U) ^
                       (counter.fetch_add(1, std::memory_order_relaxed) * 0x9e3779b97f4a7c15ULL);
    std::filesystem::path temporary = target;
    temporary += "." + hex_token(nonce) + ".tmp";
    return temporary;
}

std::error_code errno_error(int fallback = EIO) {
    const int value = errno == 0 ? fallback : errno;
    return {value, std::generic_category()};
}

int open_exclusive(const std::filesystem::path& path) {
#if defined(_WIN32)
    return ::_wopen(path.native().c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY,
                    _S_IREAD | _S_IWRITE);
#else
    return ::open(path.native().c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
#endif
}

std::FILE* stream_from_descriptor(int descriptor) {
#if defined(_WIN32)
    return ::_fdopen(descriptor, "wb");
#else
    return ::fdopen(descriptor, "wb");
#endif
}

void close_descriptor_without_stream(int descriptor) {
#if defined(_WIN32)
    ::_close(descriptor);
#else
    ::close(descriptor);
#endif
}

bool commit_stream(std::FILE* stream) {
    if (std::fflush(stream) != 0) return false;
#if defined(_WIN32)
    return ::_commit(::_fileno(stream)) == 0;
#else
    return ::fsync(::fileno(stream)) == 0;
#endif
}

bool write_temporary_file(const std::filesystem::path& path, std::string_view content,
                          std::error_code& error) {
    errno = 0;
    const int descriptor = open_exclusive(path);
    if (descriptor < 0) {
        error = errno_error();
        return false;
    }
    std::FILE* stream = stream_from_descriptor(descriptor);
    if (stream == nullptr) {
        error = errno_error();
        close_descriptor_without_stream(descriptor);
        return false;
    }

    bool success = content.empty() || std::fwrite(content.data(), 1, content.size(), stream) == content.size();
    if (success) success = commit_stream(stream);
    int failure = errno;
    if (std::fclose(stream) != 0 && success) {
        success = false;
        failure = errno;
    }
    if (!success) error = {failure == 0 ? EIO : failure, std::generic_category()};
    return success;
}

bool replace_file(const std::filesystem::path& temporary, const std::filesystem::path& target,
                  std::error_code& error) {
#if defined(_WIN32)
    DWORD last_win_error = ERROR_SUCCESS;
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (::MoveFileExW(temporary.native().c_str(), target.native().c_str(),
                          MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0) {
            error.clear();
            return true;
        }
        last_win_error = ::GetLastError();
        if (last_win_error != ERROR_ACCESS_DENIED && last_win_error != ERROR_SHARING_VIOLATION) {
            break;
        }
        if (attempt + 1 < 5) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10 * (1 << attempt)));
        }
    }
    error = {static_cast<int>(last_win_error), std::system_category()};
    return false;
#else
    std::filesystem::rename(temporary, target, error);
    return !error;
#endif
}

void copy_existing_permissions(const std::filesystem::path& target, const std::filesystem::path& temporary) {
    std::error_code error;
    const auto status = std::filesystem::status(target, error);
    if (error || !std::filesystem::exists(status)) return;
    std::filesystem::permissions(temporary, status.permissions(), error);
}

void sync_parent_directory(const std::filesystem::path& target) noexcept {
#if !defined(_WIN32)
    const std::filesystem::path parent = target.has_parent_path() ? target.parent_path() : std::filesystem::path(".");
    const int descriptor = ::open(parent.native().c_str(), O_RDONLY | O_CLOEXEC);
    if (descriptor < 0) return;
    (void)::fsync(descriptor);
    (void)::close(descriptor);
#else
    (void)target;
#endif
}

bool write_file_atomically(const std::filesystem::path& target, std::string_view content,
                           std::error_code& error) {
    error.clear();
    if (target.has_parent_path()) std::filesystem::create_directories(target.parent_path(), error);
    if (error) return false;

    for (int attempt = 0; attempt < 100; ++attempt) {
        const std::filesystem::path temporary = temporary_path_for(target);
        if (!write_temporary_file(temporary, content, error)) {
            if (error == std::errc::file_exists) continue;
            std::error_code ignored;
            std::filesystem::remove(temporary, ignored);
            return false;
        }
        copy_existing_permissions(target, temporary);
        if (replace_file(temporary, target, error)) {
            sync_parent_directory(target);
            return true;
        }
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        return false;
    }
    error = std::make_error_code(std::errc::file_exists);
    return false;
}

#if defined(_WIN32)
std::filesystem::path env_path(const wchar_t* name) {
    const wchar_t* value = ::_wgetenv(name);
    if (value == nullptr || *value == L'\0') return {};
    return std::filesystem::path(value);
}
#else
std::filesystem::path env_path(const char* name) {
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0') return {};
    return std::filesystem::path(value);
}
#endif

std::filesystem::path home_directory() {
#if defined(_WIN32)
    return env_path(L"USERPROFILE");
#else
    return env_path("HOME");
#endif
}

bool is_absent_status(const std::filesystem::file_status& status, const std::error_code& error) {
    if (status.type() == std::filesystem::file_type::not_found) return true;
    return error == std::errc::no_such_file_or_directory || error == std::errc::not_a_directory;
}

[[maybe_unused]] bool file_exists(const std::filesystem::path& path) {
    std::error_code error;
    return std::filesystem::is_regular_file(path, error) && !error;
}

}  // namespace

IniSettingsStore::IniSettingsStore(std::filesystem::path file_path, Mode mode)
    : file_path_(std::move(file_path)), mode_(mode) {
    reload();
}

IniSettingsStore IniSettingsStore::for_state_directory(const std::filesystem::path& state_directory,
                                                       Mode mode) {
    return IniSettingsStore(settings_path_for_state_directory(state_directory), mode);
}

IniSettingsStore IniSettingsStore::for_user(Mode mode) {
    return IniSettingsStore(default_user_settings_path(), mode);
}

std::filesystem::path IniSettingsStore::settings_path_for_state_directory(
    const std::filesystem::path& state_directory) {
    return state_directory / "settings" / "TodoBench" / "TodoBench.ini";
}

std::filesystem::path IniSettingsStore::default_user_settings_path() {
#if defined(_WIN32)
    std::filesystem::path base = env_path(L"APPDATA");
    if (base.empty()) {
        const std::filesystem::path home = home_directory();
        if (home.empty()) return {};
        base = home / "AppData" / "Roaming";
    }
    return base / "TodoBench" / "TodoBench.ini";
#elif defined(__APPLE__)
    const std::filesystem::path home = home_directory();
    if (home.empty() || !home.is_absolute()) return {};
    const std::filesystem::path preferences = home / "Library" / "Preferences";
    const std::filesystem::path primary = preferences / "com.todobench.TodoBench.ini";
    if (file_exists(primary)) return primary;
    const std::filesystem::path legacy_candidates[] = {
        preferences / "TodoBench" / "TodoBench.ini",
        preferences / "com.TodoBench.TodoBench.ini",
    };
    for (const std::filesystem::path& candidate : legacy_candidates) {
        if (file_exists(candidate)) return candidate;
    }
    return primary;
#else
    const std::filesystem::path xdg_config = env_path("XDG_CONFIG_HOME");
    if (!xdg_config.empty() && xdg_config.is_absolute()) {
        return xdg_config / "TodoBench" / "TodoBench.conf";
    }
    const std::filesystem::path home = home_directory();
    if (home.empty() || !home.is_absolute()) return {};
    return home / ".config" / "TodoBench" / "TodoBench.conf";
#endif
}

bool IniSettingsStore::reload() {
    sections_.clear();
    dirty_ = false;
    last_error_.clear();

    if (file_path_.empty()) {
        last_error_ = std::make_error_code(std::errc::invalid_argument);
        return false;
    }

    std::error_code status_error;
    const auto status = std::filesystem::status(file_path_, status_error);
    if (is_absent_status(status, status_error)) return true;
    if (status_error) {
        last_error_ = status_error;
        return false;
    }
    if (std::filesystem::is_directory(status)) {
        last_error_ = std::make_error_code(std::errc::is_a_directory);
        return false;
    }

    errno = 0;
    std::ifstream input(file_path_, std::ios::binary);
    if (!input.is_open()) {
        const int open_error = errno;
        std::error_code recheck_error;
        const auto recheck = std::filesystem::status(file_path_, recheck_error);
        if (is_absent_status(recheck, recheck_error)) return true;
        if (open_error != 0) {
            last_error_ = {open_error, std::generic_category()};
        } else {
            last_error_ = recheck_error ? recheck_error : std::make_error_code(std::errc::io_error);
        }
        return false;
    }
    const std::string content((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    if (input.bad()) {
        last_error_ = errno_error();
        return false;
    }
    parse_content(content);
    return true;
}

bool IniSettingsStore::sync() {
    last_error_.clear();
    if (read_only() || !dirty_) return true;
    if (file_path_.empty()) {
        last_error_ = std::make_error_code(std::errc::invalid_argument);
        return false;
    }
    const bool success = write_file_atomically(file_path_, serialize(), last_error_);
    if (success) dirty_ = false;
    return success;
}

bool IniSettingsStore::contains(std::string_view key) const { return find_entry(key) != nullptr; }

bool IniSettingsStore::is_invalid(std::string_view key) const {
    const Entry* entry = find_entry(key);
    return entry != nullptr &&
           (entry->kind == EntryKind::invalid || (entry->kind == EntryKind::raw && is_invalid_marker(entry->serialized)));
}

std::optional<std::string> IniSettingsStore::string_value(std::string_view key) const {
    const Entry* entry = find_entry(key);
    if (entry == nullptr || entry->kind == EntryKind::invalid) return std::nullopt;
    if (entry->kind == EntryKind::raw && is_invalid_marker(entry->serialized)) return std::nullopt;
    return entry_as_string(*entry);
}

std::string IniSettingsStore::string_value_or(std::string_view key, std::string fallback) const {
    const std::optional<std::string> value = string_value(key);
    return value.has_value() ? *value : fallback;
}

bool IniSettingsStore::bool_value(std::string_view key, bool fallback) const {
    const Entry* entry = find_entry(key);
    if (entry == nullptr) return fallback;
    const std::optional<bool> value = entry_as_bool(*entry);
    return value.has_value() ? *value : fallback;
}

std::optional<std::vector<std::string>> IniSettingsStore::string_list_value(std::string_view key) const {
    const Entry* entry = find_entry(key);
    if (entry == nullptr) return std::nullopt;
    return entry_as_string_list(*entry);
}

std::vector<std::string> IniSettingsStore::string_list_value_or(
    std::string_view key, std::vector<std::string> fallback) const {
    const std::optional<std::vector<std::string>> value = string_list_value(key);
    return value.has_value() ? *value : std::move(fallback);
}

bool IniSettingsStore::set_string_value(std::string_view key, std::string value) {
    if (read_only() || key.empty()) return false;
    Entry& entry = ensure_general_entry(key);
    entry.kind = EntryKind::string;
    entry.serialized.clear();
    entry.text = std::move(value);
    entry.boolean = false;
    entry.strings.clear();
    dirty_ = true;
    return true;
}

bool IniSettingsStore::set_bool_value(std::string_view key, bool value) {
    if (read_only() || key.empty()) return false;
    Entry& entry = ensure_general_entry(key);
    entry.kind = EntryKind::boolean;
    entry.serialized.clear();
    entry.text.clear();
    entry.boolean = value;
    entry.strings.clear();
    dirty_ = true;
    return true;
}

bool IniSettingsStore::set_string_list_value(std::string_view key, std::vector<std::string> values) {
    if (read_only() || key.empty()) return false;
    Entry& entry = ensure_general_entry(key);
    entry.kind = EntryKind::string_list;
    entry.serialized.clear();
    entry.text.clear();
    entry.boolean = false;
    entry.strings = std::move(values);
    dirty_ = true;
    return true;
}

bool IniSettingsStore::set_invalid(std::string_view key) {
    if (read_only() || key.empty()) return false;
    Entry& entry = ensure_general_entry(key);
    entry.kind = EntryKind::invalid;
    entry.serialized.clear();
    entry.text.clear();
    entry.boolean = false;
    entry.strings.clear();
    dirty_ = true;
    return true;
}

bool IniSettingsStore::remove(std::string_view key) {
    if (read_only()) return false;
    Section* section = find_section(kGeneralSection);
    if (section == nullptr) return false;
    const auto position = std::remove_if(section->entries.begin(), section->entries.end(),
                                         [key](const Entry& entry) { return entry.key == key; });
    if (position == section->entries.end()) return false;
    section->entries.erase(position, section->entries.end());
    dirty_ = true;
    return true;
}

IniSettingsStore::Section* IniSettingsStore::find_section(std::string_view name) {
    for (Section& section : sections_) {
        if (section.name == name) return &section;
    }
    return nullptr;
}

const IniSettingsStore::Section* IniSettingsStore::find_section(std::string_view name) const {
    for (const Section& section : sections_) {
        if (section.name == name) return &section;
    }
    return nullptr;
}

IniSettingsStore::Section& IniSettingsStore::ensure_section(std::string_view name) {
    Section* existing = find_section(name);
    if (existing != nullptr) return *existing;
    sections_.push_back(Section{std::string(name), {}});
    return sections_.back();
}

IniSettingsStore::Entry* IniSettingsStore::find_entry(std::string_view key) {
    Section* section = find_section(kGeneralSection);
    if (section == nullptr) return nullptr;
    for (Entry& entry : section->entries) {
        if (entry.key == key) return &entry;
    }
    return nullptr;
}

const IniSettingsStore::Entry* IniSettingsStore::find_entry(std::string_view key) const {
    const Section* section = find_section(kGeneralSection);
    if (section == nullptr) return nullptr;
    for (const Entry& entry : section->entries) {
        if (entry.key == key) return &entry;
    }
    return nullptr;
}

IniSettingsStore::Entry& IniSettingsStore::ensure_general_entry(std::string_view key) {
    Section& section = ensure_section(kGeneralSection);
    for (Entry& entry : section.entries) {
        if (entry.key == key) return entry;
    }
    Entry created;
    created.key = std::string(key);
    section.entries.push_back(std::move(created));
    return section.entries.back();
}

void IniSettingsStore::parse_content(std::string_view content) {
    Section* current_section = nullptr;
    std::size_t start = 0;
    bool first_line = true;
    while (start <= content.size()) {
        const std::size_t end = content.find('\n', start);
        const std::size_t length = end == std::string_view::npos ? content.size() - start : end - start;
        std::string_view line = content.substr(start, length);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (first_line && line.starts_with("\xef\xbb\xbf")) line.remove_prefix(3);
        first_line = false;
        parse_line(line, current_section);
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
}

void IniSettingsStore::parse_line(std::string_view line, Section*& current_section) {
    const std::string_view trimmed = trim_view(line);
    if (trimmed.empty() || trimmed.front() == '#' || trimmed.front() == ';') return;
    if (trimmed.front() == '[') {
        const std::size_t closing = find_closing_bracket(trimmed);
        if (closing != std::string_view::npos) {
            const std::string name = unescape_text(trim_view(trimmed.substr(1, closing - 1)));
            current_section = &ensure_section(name);
            return;
        }
    }

    const std::size_t separator = find_separator(trimmed);
    const std::string_view encoded_key = separator == std::string_view::npos
                                             ? trimmed
                                             : trim_view(trimmed.substr(0, separator));
    if (encoded_key.empty()) return;
    const std::string_view serialized = separator == std::string_view::npos
                                            ? std::string_view{}
                                            : trim_view(trimmed.substr(separator + 1));
    if (current_section == nullptr) current_section = &ensure_section(kGeneralSection);
    set_raw_entry(*current_section, unescape_text(encoded_key), std::string(serialized));
}

void IniSettingsStore::set_raw_entry(Section& section, std::string key, std::string serialized) {
    for (Entry& entry : section.entries) {
        if (entry.key == key) {
            entry.kind = EntryKind::raw;
            entry.serialized = std::move(serialized);
            return;
        }
    }
    Entry entry;
    entry.key = std::move(key);
    entry.kind = EntryKind::raw;
    entry.serialized = std::move(serialized);
    section.entries.push_back(std::move(entry));
}

std::string IniSettingsStore::serialize() const {
    std::string output;
    bool wrote_section = false;
    for (const Section& section : sections_) {
        if (wrote_section) output += '\n';
        output += '[';
        output += escape_section_name(section.name);
        output += "]\n";
        wrote_section = true;
        for (const Entry& entry : section.entries) {
            output += escape_key(entry.key);
            output += '=';
            switch (entry.kind) {
                case EntryKind::raw: output += entry.serialized; break;
                case EntryKind::invalid: output += kInvalidMarker; break;
                case EntryKind::string: output += escape_scalar(entry.text); break;
                case EntryKind::boolean: output += entry.boolean ? "true" : "false"; break;
                case EntryKind::string_list: output += serialize_string_list(entry.strings); break;
            }
            output += '\n';
        }
    }
    return output;
}

std::string IniSettingsStore::entry_as_string(const Entry& entry) {
    switch (entry.kind) {
        case EntryKind::invalid: return {};
        case EntryKind::string: return entry.text;
        case EntryKind::boolean: return entry.boolean ? "true" : "false";
        case EntryKind::string_list: {
            std::string joined;
            for (std::size_t index = 0; index < entry.strings.size(); ++index) {
                if (index != 0) joined += ", ";
                joined += entry.strings[index];
            }
            return joined;
        }
        case EntryKind::raw: return decode_scalar(entry.serialized);
    }
    return {};
}

std::vector<std::string> IniSettingsStore::entry_as_string_list(const Entry& entry) {
    switch (entry.kind) {
        case EntryKind::invalid: return {};
        case EntryKind::string_list: return entry.strings;
        case EntryKind::string: return {entry.text};
        case EntryKind::boolean: return {entry.boolean ? "true" : "false"};
        case EntryKind::raw: return decode_string_list(entry.serialized);
    }
    return {};
}

std::optional<bool> IniSettingsStore::entry_as_bool(const Entry& entry) {
    switch (entry.kind) {
        case EntryKind::boolean: return entry.boolean;
        case EntryKind::string: return parse_bool(entry.text);
        case EntryKind::raw: return parse_bool(decode_scalar(entry.serialized));
        case EntryKind::string_list:
            if (entry.strings.size() == 1) return parse_bool(entry.strings.front());
            return std::nullopt;
        case EntryKind::invalid: return std::nullopt;
    }
    return std::nullopt;
}

}  // namespace todobench
