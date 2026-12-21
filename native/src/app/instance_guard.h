// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <nuski/core/event_loop.h>
#include <nuski/core/file_lock.h>
#include <nuski/core/ipc.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

namespace todobench {

enum class InstanceOutcome { Primary, Activated, Failed };

class InstanceGuard final {
public:
    explicit InstanceGuard(nuski::EventLoop* loop = nullptr);
    ~InstanceGuard();
    InstanceGuard(const InstanceGuard&) = delete;
    InstanceGuard& operator=(const InstanceGuard&) = delete;

    InstanceOutcome start(const std::filesystem::path& state_directory,
                          const std::filesystem::path& workspace = {});
    void stop();

    const std::string& error() const noexcept { return error_; }
    std::int64_t primary_pid() const noexcept { return primary_pid_; }
    void on_activation(std::function<void(const std::filesystem::path&)> callback);

private:
    struct DispatchState;

    InstanceOutcome start_primary(const std::filesystem::path& endpoint);
    InstanceOutcome activate_existing(const std::filesystem::path& endpoint,
                                      const std::filesystem::path& workspace);
    InstanceOutcome parse_activation_reply(std::string_view reply);
    void accept_loop();
    void handle_client(nuski::core::LocalSocket& client);
    bool dispatch_activation(const std::filesystem::path& workspace);

    nuski::EventLoop* loop_{nullptr};
    nuski::core::LocalServer server_;
    std::unique_ptr<nuski::core::FileLock> lock_;
    std::mutex callback_mutex_;
    std::function<void(const std::filesystem::path&)> callback_;
    std::mutex dispatch_mutex_;
    std::shared_ptr<DispatchState> active_dispatch_;
    std::atomic<bool> stop_flag_{false};
    std::thread acceptor_thread_;
    std::string error_;
    std::int64_t primary_pid_{0};
};

}  // namespace todobench
