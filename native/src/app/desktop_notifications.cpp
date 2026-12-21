// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/desktop_notifications.h"


namespace todobench {
namespace {

nuski::desktop::NotificationOptions make_notification_options() {
    nuski::desktop::NotificationOptions options;
    options.appName = "TodoBench";
    options.iconName = "todobench";
    options.desktopEntry = "com.todobench.TodoBench";
    options.urgency = nuski::desktop::NotificationUrgency::Normal;
    options.defaultActionLabel = "Open reminders";
    options.timeoutMs = 10000;
    return options;
}

}  // namespace

DesktopNotifications::DesktopNotifications(nuski::desktop::DbusSession& session,
                                           nuski::desktop::SystemTrayIcon* tray)
    : notification_(session, make_notification_options())
#ifndef __linux__
      ,
      tray_(tray)
#endif
{
    clicked_connection_ = notification_.clicked.connect([this] { clicked.emit(); });
#ifdef __linux__
    (void)tray;
#else
    if (tray_ != nullptr) {
        tray_connection_ = tray_->activated.connect([this] { clicked.emit(); });
    }
#endif
}

bool DesktopNotifications::show(const std::string& title, const std::string& message) {
    notification_.fallback = fallback;
    // nuski::desktop::DesktopNotification::show already HTML-escapes the body.
    return notification_.show(title, message);
}

}  // namespace todobench
