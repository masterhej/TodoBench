// SPDX-License-Identifier: GPL-3.0-or-later
#include "storage/workspace_monitor.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <exception>
#include <system_error>
#include <utility>
#include <vector>

#if defined(__linux__)
#include <cerrno>
#include <cstring>
#include <map>
#include <set>
#include <sys/inotify.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <cerrno>
#include <fcntl.h>
#include <map>
#include <set>
#include <sys/event.h>
#include <unistd.h>
#endif

namespace todobench {
namespace {

constexpr int kDebounceIntervalMs = 150;
#if defined(__linux__) || defined(__APPLE__)
constexpr int kMaxDrainReadsPerWake = 64;
#endif

int default_scan_interval_ms() noexcept {
#if defined(_WIN32)
    // Native Windows watches can lock directories against transactional renames.
    return 1000;
#else
    return 10000;
#endif
}

bool attachment_directory(const std::filesystem::path& path) {
    return path.filename() == "assets" && path.parent_path().parent_path().filename() == "tasks";
}

bool is_watched_file(const std::filesystem::path& path) {
    const auto name = path.filename();
    return name == "task.md" || name == "project.md" || name == "settings.json";
}

bool should_skip_entry(const std::filesystem::directory_entry& entry, std::error_code& error) {
    const auto path = entry.path();
    return entry.is_symlink(error) || path.filename() == ".todobench" || attachment_directory(path);
}

bool append_file_signature(const std::filesystem::directory_entry& entry,
                           WatchSnapshot& result,
                           std::vector<std::string>& lines,
                           std::error_code& error) {
    const auto time = entry.last_write_time(error);
    const auto size = entry.file_size(error);
    if (error) return false;
    const auto path = entry.path();
    result.paths.push_back(path);
    const auto ticks =
        std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count();
    lines.push_back(path.generic_string() + '\0' + std::to_string(size) + '\0' +
                    std::to_string(ticks));
    return true;
}

WatchSnapshot scan_files(const std::filesystem::path& root) {
    WatchSnapshot result;
    std::vector<std::string> lines;
    std::error_code error;
    if (!std::filesystem::is_directory(root, error)) return result;
    result.paths.push_back(root);
    using Iterator = std::filesystem::recursive_directory_iterator;
    for (Iterator it(root, std::filesystem::directory_options::skip_permission_denied, error), end;
         !error && it != end; it.increment(error)) {
        if (should_skip_entry(*it, error)) {
            it.disable_recursion_pending();
            continue;
        }
        if (it->is_directory(error)) {
            result.paths.push_back(it->path());
            continue;
        }
        if (!is_watched_file(it->path())) continue;
        if (!append_file_signature(*it, result, lines, error)) break;
    }
    std::sort(lines.begin(), lines.end());
    for (const auto& line : lines) {
        result.signature += line;
        result.signature += '\n';
    }
    return result;
}

bool try_scan_files(const std::filesystem::path& root, WatchSnapshot& snapshot) noexcept {
    try {
        snapshot = scan_files(root);
        return true;
    } catch (...) {
        snapshot.signature.clear();
        snapshot.paths.clear();
        return false;
    }
}

#if defined(__linux__) || defined(__APPLE__)
std::set<std::filesystem::path> collect_directories(
    const std::vector<std::filesystem::path>& paths) {
    std::set<std::filesystem::path> dirs;
    std::error_code error;
    for (const auto& path : paths) {
        error.clear();
        if (std::filesystem::is_directory(path, error) && !error) {
            dirs.insert(path);
        }
    }
    return dirs;
}
#endif

}  // namespace

#if defined(_WIN32)

struct WorkspaceMonitor::NativeWatcher {
    // Strictly poll-only on Windows so directory handles never block moves, Trash, or undo.
    int fd() const noexcept { return -1; }
    void update(const std::vector<std::filesystem::path>&) {}
    bool drain() { return false; }
    void reset() {}
};

#elif defined(__linux__)

struct WorkspaceMonitor::NativeWatcher {
    int inotify_fd{-1};
    std::map<std::filesystem::path, int> path_to_wd;

    ~NativeWatcher() { reset(); }

    int fd() const noexcept { return inotify_fd; }

    void update(const std::vector<std::filesystem::path>& paths) {
        if (paths.empty()) {
            remove_stale({});
            return;
        }
        if (!ensure_open()) return;
        const auto desired = collect_directories(paths);
        remove_stale(desired);
        add_missing(desired);
    }

    bool drain() {
        if (inotify_fd < 0) return false;
        alignas(struct inotify_event) char buffer[4096];
        bool saw_event = false;
        for (int reads = 0; reads < kMaxDrainReadsPerWake; ++reads) {
            const ssize_t count = ::read(inotify_fd, buffer, sizeof(buffer));
            if (count > 0) {
                saw_event = true;
                evict_ignored_watches(buffer, static_cast<std::size_t>(count));
                continue;
            }
            if (count < 0 && errno == EINTR) continue;
            break;
        }
        return saw_event;
    }

    void reset() {
        path_to_wd.clear();
        if (inotify_fd >= 0) {
            ::close(inotify_fd);
            inotify_fd = -1;
        }
    }

private:
    static constexpr std::uint32_t kWatchMask =
        IN_MODIFY | IN_ATTRIB | IN_CLOSE_WRITE | IN_MOVED_FROM | IN_MOVED_TO |
        IN_CREATE | IN_DELETE | IN_DELETE_SELF | IN_MOVE_SELF;

    void evict_ignored_watches(const char* buffer, std::size_t bytes) {
        std::size_t offset = 0;
        while (offset + sizeof(struct inotify_event) <= bytes) {
            struct inotify_event event {};
            std::memcpy(&event, buffer + offset, sizeof(event));
            const std::size_t step = sizeof(struct inotify_event) + static_cast<std::size_t>(event.len);
            if (step < sizeof(struct inotify_event) || offset + step > bytes) break;
            if ((event.mask & IN_IGNORED) != 0) erase_watch_descriptor(event.wd);
            offset += step;
        }
    }

    void erase_watch_descriptor(int wd) {
        for (auto it = path_to_wd.begin(); it != path_to_wd.end();) {
            if (it->second == wd) {
                it = path_to_wd.erase(it);
            } else {
                ++it;
            }
        }
    }

    bool ensure_open() {
        if (inotify_fd >= 0) return true;
        inotify_fd = ::inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        return inotify_fd >= 0;
    }

    void remove_stale(const std::set<std::filesystem::path>& desired) {
        for (auto it = path_to_wd.begin(); it != path_to_wd.end();) {
            if (desired.contains(it->first)) {
                ++it;
                continue;
            }
            if (inotify_fd >= 0) ::inotify_rm_watch(inotify_fd, it->second);
            it = path_to_wd.erase(it);
        }
    }

    void add_missing(const std::set<std::filesystem::path>& desired) {
        for (const auto& dir : desired) {
            if (path_to_wd.contains(dir)) continue;
            const int wd = ::inotify_add_watch(inotify_fd, dir.c_str(), kWatchMask);
            if (wd >= 0) path_to_wd.emplace(dir, wd);
        }
    }
};

#elif defined(__APPLE__)

struct WorkspaceMonitor::NativeWatcher {
    static constexpr std::size_t kMaxWatchedDirectories = 128;

    int kq_fd{-1};
    std::map<std::filesystem::path, int> path_to_fd;

    ~NativeWatcher() { reset(); }

    int fd() const noexcept { return kq_fd; }

    void update(const std::vector<std::filesystem::path>& paths) {
        if (paths.empty()) {
            remove_stale({});
            return;
        }
        if (!ensure_open()) return;
        const auto desired = collect_directories(paths);
        remove_stale(desired);
        add_missing(desired);
    }

    bool drain() {
        if (kq_fd < 0) return false;
        struct kevent events[32];
        const struct timespec timeout {0, 0};
        bool saw_event = false;
        for (int reads = 0; reads < kMaxDrainReadsPerWake; ++reads) {
            const int count = ::kevent(kq_fd, nullptr, 0, events, 32, &timeout);
            if (count > 0) {
                saw_event = true;
                evict_revoked_vnodes(events, count);
                continue;
            }
            if (count < 0 && errno == EINTR) continue;
            break;
        }
        return saw_event;
    }

    void reset() {
        for (const auto& [path, dir_fd] : path_to_fd) {
            static_cast<void>(path);
            ::close(dir_fd);
        }
        path_to_fd.clear();
        if (kq_fd >= 0) {
            ::close(kq_fd);
            kq_fd = -1;
        }
    }

private:
    static constexpr unsigned int kVnodeFlags =
        NOTE_WRITE | NOTE_DELETE | NOTE_EXTEND | NOTE_RENAME | NOTE_ATTRIB | NOTE_REVOKE;

    void evict_revoked_vnodes(const struct kevent* events, int count) {
        constexpr unsigned int kGoneFlags = NOTE_DELETE | NOTE_RENAME | NOTE_REVOKE;
        for (int i = 0; i < count; ++i) {
            if ((events[i].fflags & kGoneFlags) == 0) continue;
            erase_fd(static_cast<int>(events[i].ident));
        }
    }

    void erase_fd(int dir_fd) {
        for (auto it = path_to_fd.begin(); it != path_to_fd.end();) {
            if (it->second == dir_fd) {
                ::close(it->second);
                it = path_to_fd.erase(it);
            } else {
                ++it;
            }
        }
    }

    bool ensure_open() {
        if (kq_fd >= 0) return true;
        kq_fd = ::kqueue();
        if (kq_fd >= 0) ::fcntl(kq_fd, F_SETFD, FD_CLOEXEC);
        return kq_fd >= 0;
    }

    void remove_stale(const std::set<std::filesystem::path>& desired) {
        for (auto it = path_to_fd.begin(); it != path_to_fd.end();) {
            if (desired.contains(it->first)) {
                ++it;
                continue;
            }
            ::close(it->second);
            it = path_to_fd.erase(it);
        }
    }

    void add_missing(const std::set<std::filesystem::path>& desired) {
        for (const auto& dir : desired) {
            if (path_to_fd.size() >= kMaxWatchedDirectories) break;
            if (path_to_fd.contains(dir)) continue;
            const int dir_fd = ::open(dir.c_str(), O_EVTONLY | O_CLOEXEC);
            if (dir_fd < 0) continue;
            struct kevent change {};
            EV_SET(&change, static_cast<std::uintptr_t>(dir_fd), EVFILT_VNODE, EV_ADD | EV_CLEAR,
                   kVnodeFlags, 0, nullptr);
            if (::kevent(kq_fd, &change, 1, nullptr, 0, nullptr) < 0) {
                ::close(dir_fd);
                continue;
            }
            path_to_fd.emplace(dir, dir_fd);
        }
    }
};

#else

struct WorkspaceMonitor::NativeWatcher {
    int fd() const noexcept { return -1; }
    void update(const std::vector<std::filesystem::path>&) {}
    bool drain() { return false; }
    void reset() {}
};

#endif

WorkspaceMonitor::WorkspaceMonitor(nuski::EventLoop* loop)
    : loop_(loop),
      native_watcher_(std::make_unique<NativeWatcher>()),
      scan_interval_ms_(default_scan_interval_ms()) {}

WorkspaceMonitor::~WorkspaceMonitor() {
    stop();
    anchor_.detachLifetime();
    worker_.reset();
}

void WorkspaceMonitor::start(const std::filesystem::path& root, std::function<void()> changed) {
    stop();
    ++scan_epoch_;
    root_ = root;
    changed_ = std::move(changed);
    const auto initial = scan_files(root_);
    last_signature_ = initial.signature;
    update_watches(initial.paths);
    attach_native_watch();
    arm_scan_timer();
}

void WorkspaceMonitor::stop() {
    ++generation_;
    ++scan_epoch_;
    pending_ = false;
    disarm_timers();
    detach_native_watch();
    if (native_watcher_) native_watcher_->reset();
    root_.clear();
    changed_ = {};
    last_signature_.clear();
}

void WorkspaceMonitor::set_scan_interval(int milliseconds) {
    scan_interval_ms_ = std::max(1, milliseconds);
    if (!root_.empty()) arm_scan_timer();
}

void WorkspaceMonitor::request_scan() {
    if (root_.empty()) return;
    if (loop_ == nullptr) {
        begin_scan();
        return;
    }
    if (debounce_timer_id_ != 0) {
        loop_->cancelTimer(debounce_timer_id_);
        debounce_timer_id_ = 0;
    }
    const auto gen = generation_;
    const auto debounce_gen = ++debounce_generation_;
    const auto ref = nuski::WeakRef<WorkspaceMonitor>(anchor_, *this);
    debounce_timer_id_ = loop_->addTimer(kDebounceIntervalMs, false, [ref, gen, debounce_gen] {
        ref.invoke([gen, debounce_gen](WorkspaceMonitor& self) {
            if (gen != self.generation_ || debounce_gen != self.debounce_generation_) return;
            self.debounce_timer_id_ = 0;
            self.begin_scan();
        });
    });
}

bool WorkspaceMonitor::poll() {
    if (root_.empty()) return false;
    ++scan_epoch_;
    if (native_watcher_) native_watcher_->drain();
    auto result = scan_files(root_);
    update_watches(result.paths);
    if (result.signature == last_signature_) return false;
    last_signature_ = std::move(result.signature);
    if (loop_ != nullptr) {
        const auto gen = generation_;
        const auto ref = nuski::WeakRef<WorkspaceMonitor>(anchor_, *this);
        loop_->poster().post(ref, [gen](WorkspaceMonitor& self) {
            if (gen == self.generation_ && self.changed_) {
                auto callback = self.changed_;
                callback();
            }
        });
    } else if (auto callback = changed_) {
        callback();
    }
    return true;
}

void WorkspaceMonitor::begin_scan() {
    if (root_.empty()) return;
    if (scan_busy_->load(std::memory_order_acquire)) {
        pending_ = true;
        return;
    }
    scan_busy_->store(true, std::memory_order_release);
    pending_ = false;
    const auto root = root_;
    const auto gen = generation_;
    const auto epoch = ++scan_epoch_;
    if (loop_ == nullptr) {
        WatchSnapshot snapshot;
        const bool succeeded = try_scan_files(root, snapshot);
        finish_scan(gen, epoch, std::move(snapshot), succeeded);
        return;
    }
    try {
        if (!worker_) worker_ = std::make_unique<nuski::SerialLane>();
        const auto poster = loop_->poster();
        const auto ref = nuski::WeakRef<WorkspaceMonitor>(anchor_, *this);
        const auto busy = scan_busy_;
        static_cast<void>(worker_->submit([root, gen, epoch, poster, ref, busy]() mutable {
            WatchSnapshot snapshot;
            const bool succeeded = try_scan_files(root, snapshot);
            try {
                poster.post(
                    ref, [gen, epoch, succeeded, snapshot = std::move(snapshot)](
                             WorkspaceMonitor& self) mutable {
                        self.finish_scan(gen, epoch, std::move(snapshot), succeeded);
                    });
            } catch (...) {
                busy->store(false, std::memory_order_release);
            }
        }));
    } catch (const std::exception&) {
        scan_busy_->store(false, std::memory_order_release);
        pending_ = true;
    }
}

void WorkspaceMonitor::finish_scan(std::uint64_t generation,
                                   std::uint64_t epoch,
                                   WatchSnapshot result,
                                   bool succeeded) {
    scan_busy_->store(false, std::memory_order_release);
    const auto self_ref = nuski::WeakRef<WorkspaceMonitor>(anchor_, *this);
    std::function<void()> callback;
    if (succeeded && generation == generation_ && epoch == scan_epoch_ && !root_.empty()) {
        update_watches(result.paths);
        if (result.signature != last_signature_) {
            last_signature_ = std::move(result.signature);
            callback = changed_;
        }
    }
    if (callback) callback();
    if (!self_ref.alive()) return;
    if (pending_ && !root_.empty()) {
        pending_ = false;
        request_scan();
    }
}

void WorkspaceMonitor::update_watches(const std::vector<std::filesystem::path>& paths) {
    if (!native_watcher_) return;
    native_watcher_->update(paths);
    attach_native_watch();
}

void WorkspaceMonitor::arm_scan_timer() {
    if (loop_ == nullptr) return;
    if (scan_timer_id_ != 0) {
        loop_->cancelTimer(scan_timer_id_);
        scan_timer_id_ = 0;
    }
    const auto gen = generation_;
    const auto ref = nuski::WeakRef<WorkspaceMonitor>(anchor_, *this);
    scan_timer_id_ = loop_->addTimer(scan_interval_ms_, true, [ref, gen] {
        ref.invoke([gen](WorkspaceMonitor& self) {
            if (gen != self.generation_) return;
            self.begin_scan();
        });
    });
}

void WorkspaceMonitor::disarm_timers() {
    ++debounce_generation_;
    if (loop_ == nullptr) return;
    if (scan_timer_id_ != 0) {
        loop_->cancelTimer(scan_timer_id_);
        scan_timer_id_ = 0;
    }
    if (debounce_timer_id_ != 0) {
        loop_->cancelTimer(debounce_timer_id_);
        debounce_timer_id_ = 0;
    }
}

void WorkspaceMonitor::attach_native_watch() {
    if (loop_ == nullptr || fd_watch_id_ != 0 || !native_watcher_) return;
    const int watch_fd = native_watcher_->fd();
    if (watch_fd < 0) return;
    const auto ref = nuski::WeakRef<WorkspaceMonitor>(anchor_, *this);
    fd_watch_id_ = loop_->addReadinessWatch(watch_fd, nuski::ReadinessMask::Readable, [ref] {
        ref.invoke([](WorkspaceMonitor& self) { self.on_native_ready(); });
    });
}

void WorkspaceMonitor::detach_native_watch() {
    if (loop_ == nullptr || fd_watch_id_ == 0) return;
    loop_->removeFdWatch(fd_watch_id_);
    fd_watch_id_ = 0;
}

void WorkspaceMonitor::on_native_ready() {
    if (native_watcher_ && native_watcher_->drain()) {
        request_scan();
    }
}

}  // namespace todobench
