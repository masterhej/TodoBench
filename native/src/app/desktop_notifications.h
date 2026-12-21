// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <nuski/core/signal.h>
#include <nuski/desktop/dbus_session.h>
#include <nuski/desktop/notification.h>
#include <nuski/desktop/tray.h>

#include <functional>
#include <string>
#include <string_view>

namespace todobench {

class DesktopNotifications final {
public:
    explicit DesktopNotifications(nuski::desktop::DbusSession& session,
                                  nuski::desktop::SystemTrayIcon* tray = nullptr);
    DesktopNotifications(const DesktopNotifications&) = delete;
    DesktopNotifications& operator=(const DesktopNotifications&) = delete;

    bool show(const std::string& title, const std::string& message);

    using FallbackHook = std::function<void(std::string_view, std::string_view)>;
    FallbackHook fallback;
    nuski::Signal<> clicked;

private:
    nuski::desktop::DesktopNotification notification_;
#ifndef __linux__
    nuski::desktop::SystemTrayIcon* tray_{nullptr};
    nuski::ScopedConnection tray_connection_;
#endif
    nuski::ScopedConnection clicked_connection_;
};

}  // namespace todobench
