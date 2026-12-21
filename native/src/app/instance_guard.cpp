// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/instance_guard.h"

#include <nuski/core/crypto.h>
#include <nuski/core/json.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <optional>
#include <system_error>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace todobench {
namespace {

constexpr int kAcceptPollMs = 100;
constexpr int kConnectTimeoutMs = 1000;
constexpr int kSendTimeoutMs = 1000;
constexpr int kReceiveTimeoutMs = 2000;
constexpr int kUiAckTimeoutMs = 2500;
constexpr std::size_t kMaxPosixSocketBytes = 96;

std::int64_t current_process_id() noexcept {
#ifdef _WIN32
    return static_cast<std::int64_t>(GetCurrentProcessId());
#else
    return static_cast<std::int64_t>(::getpid());
#endif
}

std::string path_to_utf8(const std::filesystem::path& path) {
    const auto utf8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
}

std::filesystem::path utf8_to_path(std::string_view text) {
    return std::filesystem::path(
        std::u8string_view(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}

std::string hash_state_directory(const std::filesystem::path& state_directory) {
    std::error_code ec;
    auto canonical = std::filesystem::weakly_canonical(state_directory, ec);
    if (ec) {
        canonical = std::filesystem::absolute(state_directory, ec);
    }
    return nuski::core::sha256Hex(path_to_utf8(canonical)).substr(0, 24);
}

std::filesystem::path socket_endpoint_for(const std::filesystem::path& state_directory,
                                          const std::string& hash24) {
#ifdef _WIN32
    return state_directory / ("TodoBench-" + hash24);
#else
    (void)state_directory;
    const std::string dir_name = "tb-" + hash24;
    std::error_code ec;
    const auto temp_dir = std::filesystem::temp_directory_path(ec);
    if (!ec && !temp_dir.empty()) {
        const auto candidate = temp_dir / dir_name / "ipc.sock";
        if (candidate.native().size() <= kMaxPosixSocketBytes) {
            return candidate;
        }
    }
    return std::filesystem::path("/tmp") / dir_name / "ipc.sock";
#endif
}

#ifndef _WIN32
bool errno_failure(std::string& error, int code) {
    error = std::generic_category().message(code);
    return false;
}

int open_socket_parent_directory(const std::filesystem::path& parent, std::string& error) {
    if (::mkdir(parent.c_str(), 0700) != 0 && errno != EEXIST) {
        error = std::generic_category().message(errno);
        return -1;
    }
    constexpr int flags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    const int dirfd = ::open(parent.c_str(), flags);
    if (dirfd < 0) {
        error = std::generic_category().message(errno);
    }
    return dirfd;
}

bool verify_socket_directory(int dirfd, std::string& error) {
    struct stat info {};
    if (::fstat(dirfd, &info) != 0) {
        return errno_failure(error, errno);
    }
    if (!S_ISDIR(info.st_mode) || info.st_uid != ::geteuid()) {
        error = "Unix socket directory must be owned by this user";
        return false;
    }
    if (::fchmod(dirfd, 0700) != 0) {
        return errno_failure(error, errno);
    }
    return true;
}

bool remove_socket_entry(int dirfd, std::string& error) {
    struct stat info {};
    if (::fstatat(dirfd, "ipc.sock", &info, AT_SYMLINK_NOFOLLOW) != 0) {
        if (errno == ENOENT) {
            return true;
        }
        return errno_failure(error, errno);
    }
    if (!S_ISSOCK(info.st_mode)) {
        error = "Refusing to remove a non-socket IPC endpoint";
        return false;
    }
    if (::unlinkat(dirfd, "ipc.sock", 0) != 0 && errno != ENOENT) {
        return errno_failure(error, errno);
    }
    return true;
}
#endif

bool prepare_primary_socket(const std::filesystem::path& endpoint, std::string& error) {
#ifdef _WIN32
    std::error_code ec;
    std::filesystem::remove(endpoint, ec);
    (void)error;
    return true;
#else
    const int dirfd = open_socket_parent_directory(endpoint.parent_path(), error);
    if (dirfd < 0) {
        return false;
    }
    bool prepared = verify_socket_directory(dirfd, error);
    if (prepared) {
        prepared = remove_socket_entry(dirfd, error);
    }
    ::close(dirfd);
    return prepared;
#endif
}

bool connect_with_timeout(nuski::core::LocalSocket& socket,
                          const std::filesystem::path& endpoint,
                          int timeout_ms,
                          std::string& io_error) {
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - Clock::now()).count();
        const int budget = static_cast<int>(std::max<std::int64_t>(1, remaining));
        if (socket.connect(endpoint, nuski::core::Framing::Newline, budget, &io_error)) {
            return true;
        }
        if (Clock::now() >= deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
}

std::string_view trim_ascii(std::string_view text) noexcept {
    while (!text.empty() && (text.back() == '\r' || text.back() == '\n' || text.back() == ' ')) {
        text.remove_suffix(1);
    }
    while (!text.empty() && text.front() == ' ') {
        text.remove_prefix(1);
    }
    return text;
}

std::optional<std::filesystem::path> parse_activate_request(const nuski::core::JsonValue& payload) {
    const auto* object = payload.getIf<nuski::core::JsonValue::Object>();
    if (object == nullptr) {
        return std::nullopt;
    }
    const auto cmd_it = object->find("command");
    if (cmd_it == object->end()) {
        return std::nullopt;
    }
    const auto* command = cmd_it->second.getIf<std::string>();
    if (command == nullptr || *command != "activate") {
        return std::nullopt;
    }
    if (const auto ws_it = object->find("workspace"); ws_it != object->end()) {
        if (const auto* workspace = ws_it->second.getIf<std::string>()) {
            return utf8_to_path(*workspace);
        }
    }
    return std::filesystem::path{};
}

}  // namespace

struct InstanceGuard::DispatchState {
    std::mutex mutex;
    std::condition_variable cv;
    bool completed{false};
    bool cancelled{false};
};

InstanceGuard::InstanceGuard(nuski::EventLoop* loop) : loop_(loop) {}

InstanceGuard::~InstanceGuard() { stop(); }

InstanceOutcome InstanceGuard::start(const std::filesystem::path& state_directory,
                                     const std::filesystem::path& workspace) {
    stop();
    error_.clear();
    primary_pid_ = 0;

    std::error_code ec;
    std::filesystem::create_directories(state_directory, ec);
    if (ec) {
        error_ = "Cannot create instance state directory";
        return InstanceOutcome::Failed;
    }

    const auto hash24 = hash_state_directory(state_directory);
    const auto endpoint = socket_endpoint_for(state_directory, hash24);

    lock_ = std::make_unique<nuski::core::FileLock>(state_directory / "instance.lock");
    std::string lock_error;
    if (lock_->tryLock(&lock_error)) {
        return start_primary(endpoint);
    }
    lock_.reset();
    return activate_existing(endpoint, workspace);
}

InstanceOutcome InstanceGuard::start_primary(const std::filesystem::path& endpoint) {
    if (!prepare_primary_socket(endpoint, error_)) {
        lock_.reset();
        return InstanceOutcome::Failed;
    }
    std::string listen_error;
    if (!server_.listen(endpoint, nuski::core::Framing::Newline, &listen_error)) {
        error_ = std::move(listen_error);
        lock_.reset();
        return InstanceOutcome::Failed;
    }
    primary_pid_ = current_process_id();
    stop_flag_.store(false, std::memory_order_release);
    acceptor_thread_ = std::thread([this] { accept_loop(); });
    return InstanceOutcome::Primary;
}

InstanceOutcome InstanceGuard::activate_existing(const std::filesystem::path& endpoint,
                                                 const std::filesystem::path& workspace) {
    nuski::core::LocalSocket socket;
    std::string io_error;
    if (!connect_with_timeout(socket, endpoint, kConnectTimeoutMs, io_error)) {
        error_ = "Existing instance did not accept activation: " + io_error;
        return InstanceOutcome::Failed;
    }
    nuski::core::JsonValue::Object request;
    request.emplace("command", "activate");
    request.emplace("workspace", path_to_utf8(workspace));
    if (!socket.sendJson(nuski::core::JsonValue(std::move(request)), kSendTimeoutMs, &io_error)) {
        error_ = "Existing instance did not acknowledge activation";
        return InstanceOutcome::Failed;
    }
    const auto reply = socket.receive(kReceiveTimeoutMs, &io_error);
    if (!reply) {
        error_ = "Existing instance did not acknowledge activation";
        return InstanceOutcome::Failed;
    }
    return parse_activation_reply(*reply);
}

InstanceOutcome InstanceGuard::parse_activation_reply(std::string_view reply) {
    constexpr std::string_view kPrefix = "activated:";
    const auto trimmed = trim_ascii(reply);
    if (!trimmed.starts_with(kPrefix)) {
        error_ = "Invalid activation response";
        return InstanceOutcome::Failed;
    }
    const auto pid_text = trimmed.substr(kPrefix.size());
    std::int64_t parsed_pid = 0;
    const auto [ptr, ec] = std::from_chars(pid_text.data(), pid_text.data() + pid_text.size(),
                                           parsed_pid);
    if (ec != std::errc{} || ptr != pid_text.data() + pid_text.size() || parsed_pid <= 0) {
        error_ = "Invalid primary process ID";
        return InstanceOutcome::Failed;
    }
    primary_pid_ = parsed_pid;
    return InstanceOutcome::Activated;
}

void InstanceGuard::stop() {
    stop_flag_.store(true, std::memory_order_release);
    {
        std::lock_guard lock(dispatch_mutex_);
        if (active_dispatch_) {
            std::lock_guard state_lock(active_dispatch_->mutex);
            active_dispatch_->cancelled = true;
            active_dispatch_->cv.notify_all();
        }
    }
    if (acceptor_thread_.joinable()) {
        acceptor_thread_.join();
    }
    server_.close();
    lock_.reset();
}

void InstanceGuard::on_activation(std::function<void(const std::filesystem::path&)> callback) {
    std::lock_guard lock(callback_mutex_);
    callback_ = std::move(callback);
}

void InstanceGuard::accept_loop() {
    while (!stop_flag_.load(std::memory_order_acquire)) {
        auto client = server_.accept(kAcceptPollMs);
        if (!client) {
            continue;
        }
        handle_client(*client);
    }
}

void InstanceGuard::handle_client(nuski::core::LocalSocket& client) {
    const auto payload = client.receiveJson(kSendTimeoutMs);
    if (!payload) {
        return;
    }
    const auto workspace = parse_activate_request(*payload);
    if (!workspace) {
        return;
    }
    if (dispatch_activation(*workspace)) {
        client.send("activated:" + std::to_string(primary_pid_), kSendTimeoutMs);
    }
}

bool InstanceGuard::dispatch_activation(const std::filesystem::path& workspace) {
    std::function<void(const std::filesystem::path&)> callback;
    {
        std::lock_guard lock(callback_mutex_);
        callback = callback_;
    }
    if (loop_ == nullptr) {
        if (callback) {
            callback(workspace);
        }
        return true;
    }

    auto state = std::make_shared<DispatchState>();
    {
        std::lock_guard lock(dispatch_mutex_);
        if (stop_flag_.load(std::memory_order_acquire)) {
            return false;
        }
        active_dispatch_ = state;
    }

    const bool posted = loop_->poster().post([state, cb = std::move(callback), workspace] {
        {
            std::lock_guard lock(state->mutex);
            if (state->cancelled) {
                return;
            }
        }
        if (cb) {
            cb(workspace);
        }
        {
            std::lock_guard lock(state->mutex);
            state->completed = true;
        }
        state->cv.notify_all();
    });

    bool acknowledged = false;
    if (posted) {
        std::unique_lock lock(state->mutex);
        state->cv.wait_for(lock, std::chrono::milliseconds(kUiAckTimeoutMs),
                           [&] { return state->completed || state->cancelled; });
        acknowledged = state->completed && !state->cancelled;
    }

    {
        std::lock_guard lock(dispatch_mutex_);
        if (active_dispatch_ == state) {
            active_dispatch_.reset();
        }
    }
    return acknowledged;
}

}  // namespace todobench
