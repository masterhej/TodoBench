// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <chrono>
#include <concepts>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <functional>
#include <iostream>
#include <mutex>
#include <optional>
#include <ostream>
#include <sstream>
#include <string>
#include <string_view>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace tb::test {

class VerificationFailure : public std::exception {
public:
    VerificationFailure(std::string expression, std::string description, std::string file, int line)
        : expression_(std::move(expression)), description_(std::move(description)), file_(std::move(file)), line_(line) {
        std::ostringstream text;
        text << file_ << ':' << line_ << ": verification failed";
        if (!expression_.empty()) text << ": " << expression_;
        if (!description_.empty()) text << " (" << description_ << ')';
        message_ = text.str();
    }

    const char* what() const noexcept override { return message_.c_str(); }
    const std::string& expression() const noexcept { return expression_; }
    const std::string& description() const noexcept { return description_; }
    const std::string& file() const noexcept { return file_; }
    int line() const noexcept { return line_; }

private:
    std::string expression_;
    std::string description_;
    std::string file_;
    int line_;
    std::string message_;
};

class TestSkipped : public std::exception {
public:
    TestSkipped(std::string reason, std::string file, int line)
        : reason_(std::move(reason)), file_(std::move(file)), line_(line) {
        std::ostringstream text;
        text << file_ << ':' << line_ << ": test skipped";
        if (!reason_.empty()) text << ": " << reason_;
        message_ = text.str();
    }

    const char* what() const noexcept override { return message_.c_str(); }
    const std::string& reason() const noexcept { return reason_; }

private:
    std::string reason_;
    std::string file_;
    int line_;
    std::string message_;
};

[[noreturn]] inline void fail_now(std::string_view expression, std::string_view description,
                                  std::string_view file, int line) {
    throw VerificationFailure(std::string(expression), std::string(description), std::string(file), line);
}

inline void verify(bool condition, std::string_view expression, std::string_view description,
                   std::string_view file, int line) {
    if (!condition) fail_now(expression, description, file, line);
}

[[noreturn]] inline void fail(std::string_view message, std::string_view file, int line) {
    fail_now("", message, file, line);
}

[[noreturn]] inline void skip(std::string_view reason, std::string_view file, int line) {
    throw TestSkipped(std::string(reason), std::string(file), line);
}

template <typename T>
concept Streamable = requires(std::ostream& output, const T& value) {
    { output << value } -> std::same_as<std::ostream&>;
};

template <typename T>
std::string diagnostic_string(const T& value) {
    if constexpr (Streamable<T>) {
        std::ostringstream output;
        output << std::boolalpha << value;
        return output.str();
    } else {
        return "<unprintable value>";
    }
}

template <typename Actual, typename Expected>
void compare(const Actual& actual, const Expected& expected, std::string_view actual_expression,
             std::string_view expected_expression, std::string_view file, int line) {
    if (!(actual == expected)) {
        std::ostringstream description;
        description << actual_expression << " == " << expected_expression << " (actual: "
                    << diagnostic_string(actual) << ", expected: " << diagnostic_string(expected) << ')';
        fail_now("", description.str(), file, line);
    }
}

using TestFunction = void (*)();

struct TestCase {
    std::string name;
    TestFunction function;
    std::string file;
    int line{};
};

namespace detail {

struct RunSettings {
    bool verbose{false};
    bool list{false};
    std::vector<std::string> filters;
};

inline bool wildcard_match(std::string_view pattern, std::string_view text) {
    std::size_t pattern_index = 0;
    std::size_t text_index = 0;
    std::size_t star_index = std::string_view::npos;
    std::size_t star_text_index = 0;

    while (text_index < text.size()) {
        const bool exact = pattern_index < pattern.size() &&
                           (pattern[pattern_index] == '?' || pattern[pattern_index] == text[text_index]);
        if (exact) {
            ++pattern_index;
            ++text_index;
        } else if (pattern_index < pattern.size() && pattern[pattern_index] == '*') {
            star_index = pattern_index++;
            star_text_index = text_index;
        } else if (star_index != std::string_view::npos) {
            pattern_index = star_index + 1;
            text_index = ++star_text_index;
        } else {
            return false;
        }
    }
    while (pattern_index < pattern.size() && pattern[pattern_index] == '*') ++pattern_index;
    return pattern_index == pattern.size();
}

inline bool matches_one_filter(std::string_view name, std::string_view filter) {
    const bool wildcard = filter.find_first_of("*?") != std::string_view::npos;
    return wildcard ? wildcard_match(filter, name) : name.find(filter) != std::string_view::npos;
}

inline bool selected_by_filters(std::string_view name, const std::vector<std::string>& filters) {
    if (filters.empty()) return true;
    for (const std::string& filter : filters) {
        if (matches_one_filter(name, filter)) return true;
    }
    return false;
}

inline RunSettings parse_arguments(int argc, char* argv[]) {
    RunSettings settings;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        if (argument == "--verbose" || argument == "-v") {
            settings.verbose = true;
        } else if (argument == "--list") {
            settings.list = true;
        } else if (argument == "--filter" && index + 1 < argc) {
            settings.filters.emplace_back(argv[++index]);
        } else if (argument.starts_with("--filter=")) {
            settings.filters.emplace_back(argument.substr(9));
        } else {
            settings.filters.emplace_back(argument);
        }
    }
    return settings;
}

inline std::uint64_t unique_token() {
    static std::atomic<std::uint64_t> counter{0};
    const auto now = static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto thread_hash = static_cast<std::uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    return now ^ (thread_hash << 17U) ^ (counter.fetch_add(1, std::memory_order_relaxed) * 0x9e3779b97f4a7c15ULL);
}

inline std::string hex_token(std::uint64_t value) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result(16, '0');
    for (std::size_t index = 0; index < result.size(); ++index) {
        const auto shift = static_cast<unsigned>((15U - index) * 4U);
        result[index] = digits[(value >> shift) & 0xfU];
    }
    return result;
}

}  // namespace detail

class Suite {
public:
    static Suite& instance() {
        static Suite suite;
        return suite;
    }

    bool add_test(std::string_view name, TestFunction function, std::string_view file, int line) {
        if (function == nullptr) return false;
        tests_.push_back(TestCase{std::string(name), function, std::string(file), line});
        return true;
    }

    bool add(std::string_view name, TestFunction function, std::string_view file = "", int line = 0) {
        return add_test(name, function, file, line);
    }

    const std::vector<TestCase>& tests() const noexcept { return tests_; }

    int run(int argc, char* argv[], std::ostream& output = std::cout) const {
        const detail::RunSettings settings = detail::parse_arguments(argc, argv);
        if (settings.list) return list_tests(settings, output);
        return run_tests(settings, output);
    }

private:
    int list_tests(const detail::RunSettings& settings, std::ostream& output) const {
        for (const TestCase& test : tests_) {
            if (detail::selected_by_filters(test.name, settings.filters)) output << test.name << '\n';
        }
        return 0;
    }

    void print_started(const detail::RunSettings& settings, const TestCase& test, std::ostream& output) const {
        if (settings.verbose) output << "RUN      " << test.name << '\n';
    }

    void record_result(const TestCase& test, std::ostream& output, bool verbose, int& failed, int& skipped) const {
        try {
            test.function();
            if (verbose) output << "PASS     " << test.name << '\n';
        } catch (const TestSkipped& skipped_test) {
            ++skipped;
            output << "SKIP     " << test.name << ": " << skipped_test.reason() << '\n';
        } catch (const VerificationFailure& failure) {
            ++failed;
            output << "FAIL     " << test.name << ": " << failure.what() << '\n';
        } catch (const std::exception& error) {
            ++failed;
            output << "FAIL     " << test.name << ": unexpected exception: " << error.what() << '\n';
        } catch (...) {
            ++failed;
            output << "FAIL     " << test.name << ": unknown exception\n";
        }
    }

    int run_tests(const detail::RunSettings& settings, std::ostream& output) const {
        int selected = 0;
        int failed = 0;
        int skipped = 0;
        for (const TestCase& test : tests_) {
            if (!detail::selected_by_filters(test.name, settings.filters)) continue;
            ++selected;
            print_started(settings, test, output);
            record_result(test, output, settings.verbose, failed, skipped);
        }
        output << "SUMMARY  " << selected << " selected, " << (selected - failed - skipped) << " passed, "
               << failed << " failed, " << skipped << " skipped\n";
        if (failed != 0) return 1;
        return selected == 0 ? 2 : 0;
    }

    std::vector<TestCase> tests_;
};

class TempDir {
public:
    explicit TempDir(std::string_view prefix = "tb-test") : path_(create_unique(prefix)) {
        if (path_.empty()) throw std::runtime_error("unable to create a temporary test directory");
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    TempDir(TempDir&&) = delete;
    TempDir& operator=(TempDir&&) = delete;

    ~TempDir() {
        if (!auto_remove_ || path_.empty()) return;
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }

    const std::filesystem::path& path() const noexcept { return path_; }
    bool is_valid() const noexcept {
        if (path_.empty()) return false;
        std::error_code error;
        return std::filesystem::is_directory(path_, error) && !error;
    }
    void set_auto_remove(bool enabled) noexcept { auto_remove_ = enabled; }

private:
    static std::filesystem::path create_unique(std::string_view prefix) {
        const std::filesystem::path base = std::filesystem::temp_directory_path();
        for (int attempt = 0; attempt < 100; ++attempt) {
            const std::string name = std::string(prefix) + '-' + detail::hex_token(detail::unique_token());
            const std::filesystem::path candidate = base / name;
            std::error_code error;
            if (std::filesystem::create_directory(candidate, error)) {
                auto canonical = std::filesystem::canonical(candidate, error);
                return error ? candidate : canonical;
            }
        }
        return {};
    }

    std::filesystem::path path_;
    bool auto_remove_{true};
};

template <typename... Args>
class SignalRecorder {
public:
    using tuple_type = std::tuple<std::decay_t<Args>...>;

    void record(const std::decay_t<Args>&... args) {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            emissions_.emplace_back(args...);
            ++total_recorded_;
        }
        condition_.notify_all();
    }

    void operator()(const std::decay_t<Args>&... args) { record(args...); }

    template <typename Signal>
    decltype(auto) connect(Signal& signal) {
        return signal.connect([this](const std::decay_t<Args>&... args) { record(args...); });
    }

    std::size_t count() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return emissions_.size();
    }

    bool empty() const { return count() == 0; }
    bool isEmpty() const { return empty(); }

    template <typename Rep, typename Period>
    bool wait(std::chrono::duration<Rep, Period> timeout) {
        std::unique_lock<std::mutex> lock(mutex_);
        const std::uint64_t initial_total = total_recorded_;
        return condition_.wait_for(lock, timeout, [&] { return total_recorded_ > initial_total; });
    }

    template <typename Rep, typename Period>
    bool wait_for_count(std::size_t expected, std::chrono::duration<Rep, Period> timeout) {
        std::unique_lock<std::mutex> lock(mutex_);
        return condition_.wait_for(lock, timeout, [&] { return emissions_.size() >= expected; });
    }

    void clear() {
        const std::lock_guard<std::mutex> lock(mutex_);
        emissions_.clear();
    }

    std::vector<tuple_type> emissions() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return emissions_;
    }

    tuple_type at(std::size_t index) const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return emissions_.at(index);
    }

    std::optional<tuple_type> first() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (emissions_.empty()) return std::nullopt;
        return emissions_.front();
    }

    std::optional<tuple_type> take_first() {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (emissions_.empty()) return std::nullopt;
        std::optional<tuple_type> result(std::move(emissions_.front()));
        emissions_.erase(emissions_.begin());
        return result;
    }

    std::optional<tuple_type> takeFirst() { return take_first(); }

    std::optional<tuple_type> last() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (emissions_.empty()) return std::nullopt;
        return emissions_.back();
    }

private:
    mutable std::mutex mutex_;
    std::condition_variable condition_;
    std::vector<tuple_type> emissions_;
    std::uint64_t total_recorded_{0};
};

}  // namespace tb::test

#define TB_VERIFY(condition) \
    ::tb::test::verify(static_cast<bool>(condition), #condition, "", __FILE__, __LINE__)

#define TB_VERIFY2(condition, description) \
    ::tb::test::verify(static_cast<bool>(condition), #condition, (description), __FILE__, __LINE__)

#define TB_COMPARE(actual, expected) \
    ::tb::test::compare((actual), (expected), #actual, #expected, __FILE__, __LINE__)

#define TB_FAIL(message) \
    ::tb::test::fail((message), __FILE__, __LINE__)

#define TB_SKIP(message) \
    ::tb::test::skip((message), __FILE__, __LINE__)

#define TB_DETAIL_CONCAT_INNER(left, right) left##right
#define TB_DETAIL_CONCAT(left, right) TB_DETAIL_CONCAT_INNER(left, right)

#define TB_TEST(function) \
    static void function(); \
    namespace { \
    const bool TB_DETAIL_CONCAT(tb_test_registered_, function) = \
        ::tb::test::Suite::instance().add_test(#function, &function, __FILE__, __LINE__); \
    } \
    static void function()

#define TB_TEST_MAIN() \
    int main(int argc, char* argv[]) { \
        return ::tb::test::Suite::instance().run(argc, argv); \
    }
