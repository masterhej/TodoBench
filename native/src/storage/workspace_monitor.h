// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <nuski/core/event_loop.h>
#include <nuski/core/thread_pool.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace todobench {

struct WatchSnapshot {
    std::string signature;
    std::vector<std::filesystem::path> paths;
};

class WorkspaceMonitor final {
public:
    explicit WorkspaceMonitor(nuski::EventLoop* loop = nullptr);
    ~WorkspaceMonitor();
    WorkspaceMonitor(const WorkspaceMonitor&) = delete;
    WorkspaceMonitor& operator=(const WorkspaceMonitor&) = delete;

    void start(const std::filesystem::path& root, std::function<void()> changed);
    void stop();
    void set_scan_interval(int milliseconds);
    void request_scan();
    bool poll();

private:
    struct NativeWatcher;

    void begin_scan();
    void finish_scan(std::uint64_t generation,
                     std::uint64_t epoch,
                     WatchSnapshot result,
                     bool succeeded);
    void update_watches(const std::vector<std::filesystem::path>& paths);
    void arm_scan_timer();
    void disarm_timers();
    void attach_native_watch();
    void detach_native_watch();
    void on_native_ready();

    nuski::EventLoop* loop_{nullptr};
    nuski::WeakAnchor anchor_;
    std::unique_ptr<nuski::SerialLane> worker_;
    std::unique_ptr<NativeWatcher> native_watcher_;
    nuski::EventLoop::TimerId scan_timer_id_{0};
    nuski::EventLoop::TimerId debounce_timer_id_{0};
    nuski::EventLoop::FdWatchId fd_watch_id_{0};
    int scan_interval_ms_{0};
    std::filesystem::path root_;
    std::function<void()> changed_;
    std::string last_signature_;
    std::uint64_t generation_{0};
    std::uint64_t scan_epoch_{0};
    std::uint64_t debounce_generation_{0};
    bool pending_{false};
    std::shared_ptr<std::atomic<bool>> scan_busy_{std::make_shared<std::atomic<bool>>(false)};
};

}  // namespace todobench
