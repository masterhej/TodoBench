// SPDX-License-Identifier: GPL-3.0-or-later
#include "tb_test.h"
#include "app/desktop_notifications.h"
using nuski::desktop::DbusSession;
using todobench::DesktopNotifications;
#ifdef __linux__
#include <sys/socket.h>
#include <unistd.h>
#include <deque>
namespace {
using namespace nuski::core::dbus;
constexpr auto service = "org.freedesktop.Notifications";
constexpr auto bus = "org.freedesktop.DBus";

struct Peer {
    nuski::EventLoop loop;
    int fd = -1;
    StreamParser parser;
    std::deque<Message> pending;
    unsigned serial = 100;
    std::string owner = ":1.8";

    int connect_client() {
        int pair[2];
        TB_COMPARE(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair), 0);
        fd = pair[1];
        return pair[0];
    }
    DbusSession session{loop, connect_client()};
    ~Peer() { close(fd); }
    void expect(std::string line) {
        loop.runOnce(100);
        std::string input(line.size(), ' ');
        TB_COMPARE(recv(fd, input.data(), input.size(), MSG_DONTWAIT), static_cast<ssize_t>(line.size()));
        TB_COMPARE(input, line);
    }
    void send_bytes(const void* data, size_t size) {
        TB_COMPARE(send(fd, data, size, MSG_NOSIGNAL), static_cast<ssize_t>(size));
        TB_VERIFY(loop.runOnce(100));
    }
    void deliver(Message m, std::string sender = {}) {
        m.sender = sender.empty() ? owner : sender;
        m.serial = ++serial;
        auto data = encode(m);
        TB_VERIFY(!data.empty());
        send_bytes(data.data(), data.size());
    }
    Message receive() {
        while (pending.empty()) {
            loop.runOnce();
            uint8_t bytes[8192];
            auto n = recv(fd, bytes, sizeof bytes, MSG_DONTWAIT);
            TB_VERIFY(n > 0);
            std::vector<Message> messages;
            TB_VERIFY(parser.feed({bytes, static_cast<size_t>(n)}, messages));
            for (auto& message : messages)
                pending.push_back(std::move(message));
        }
        auto result = std::move(pending.front());
        pending.pop_front();
        return result;
    }
    Peer() {
        expect(externalAuth(geteuid()));
        constexpr std::string_view ok = "OK 1234567890abcdef1234567890abcdef\r\n";
        send_bytes(ok.data(), ok.size());
        expect("BEGIN\r\n");
        auto hello = receive();
        TB_COMPARE(hello.member, "Hello");
        deliver(hello.reply({Value::text(":1.3")}), bus);
        TB_VERIFY(session.ready());
    }
    Message request(DesktopNotifications& client, std::string body = "Reminder") {
        TB_VERIFY(client.show("Title", body));
        auto m = receive();
        while (m.member == "AddMatch")
            m = receive();
        TB_COMPARE(m.member, "Notify");
        TB_COMPARE(m.destination, service);
        return m;
    }
    void reply(const Message& request, unsigned id) { deliver(request.reply({Value::number('u', id)})); }
    void action(unsigned id, std::string key = "default", bool closed = false) {
        auto m = Message::call("", "/org/freedesktop/Notifications", service,
                               closed ? "NotificationClosed" : "ActionInvoked",
                               {Value::number('u', id), closed ? Value::number('u', 2) : Value::text(key)});
        m.type = Type::Signal;
        deliver(m);
    }
    void restart() {
        auto m = Message::call("", "/org/freedesktop/DBus", bus, "NameOwnerChanged",
                               {Value::text(service), Value::text(owner), Value::text(":1.9")});
        m.type = Type::Signal;
        deliver(m, bus);
        owner = ":1.9";
    }
};
struct Client {
    DesktopNotifications notifications;
    tb::test::SignalRecorder<> clicks;
    nuski::ScopedConnection connection = clicks.connect(notifications.clicked);
    explicit Client(Peer& p) : notifications(p.session) {}
};
} // namespace
TB_TEST(onlyOwnedNotificationClicksActivate) {
    Peer p;
    Client c(p);
    p.action(999);
    TB_VERIFY(c.clicks.empty());
    auto m = p.request(c.notifications, "<b>&\"'");
    TB_COMPARE(m.signature(), "susssasa{sv}i");
    TB_COMPARE(m.body[0].string, "TodoBench");
    TB_COMPARE(m.body[2].string, "todobench");
    TB_COMPARE(m.body[3].string, "Title");
    TB_COMPARE(m.body[4].string, "&lt;b&gt;&amp;&quot;&apos;");
    const auto& actions = m.body[5].items;
    TB_COMPARE(actions.size(), 2u);
    TB_COMPARE(actions[0].string, "default");
    TB_COMPARE(actions[1].string, "Open reminders");
    const auto& hints = m.body[6].items;
    TB_COMPARE(hints.size(), 2u);
    TB_COMPARE(hints[0].items.at(0).string, "urgency");
    const auto& urgency = hints[0].items.at(1).items.at(0);
    TB_COMPARE(urgency.signature, "y");
    TB_COMPARE(urgency.bits, 1u);
    TB_COMPARE(hints[1].items.at(0).string, "desktop-entry");
    TB_COMPARE(hints[1].items.at(1).items.at(0).string, "com.todobench.TodoBench");
    TB_COMPARE(m.body[7].asInt(), 10000);
    p.reply(m, 10);
    p.action(999);
    p.action(10, "reply");
    TB_VERIFY(c.clicks.empty());
    p.action(10);
    TB_COMPARE(c.clicks.count(), 1u);
    p.action(10);
    TB_COMPARE(c.clicks.count(), 1u);
}
TB_TEST(closedAndFailedNotificationsDoNotActivate) {
    Peer p;
    Client c(p);
    p.reply(p.request(c.notifications), 10);
    p.action(10, "", true);
    p.action(10);
    TB_VERIFY(c.clicks.empty());
    auto failure = p.request(c.notifications).reply();
    failure.type = Type::Error;
    failure.error = "org.example.Failed";
    p.deliver(failure);
    p.action(11);
    p.action(0);
    TB_VERIFY(c.clicks.empty());
}
TB_TEST(independentClientsDoNotActivateEachOther) {
    Peer p;
    Client first(p), second(p);
    p.reply(p.request(first.notifications), 10);
    p.reply(p.request(second.notifications), 11);
    p.action(10);
    TB_COMPARE(first.clicks.count(), 1u);
    TB_VERIFY(second.clicks.empty());
    p.action(11);
    TB_COMPARE(first.clicks.count(), 1u);
    TB_COMPARE(second.clicks.count(), 1u);
}
TB_TEST(serverRestartInvalidatesIDsAndPendingReplies) {
    Peer p;
    Client c(p);
    p.reply(p.request(c.notifications), 10);
    auto pending = p.request(c.notifications);
    p.restart();
    p.reply(pending, 11);
    p.action(10);
    p.action(11);
    TB_VERIFY(c.clicks.empty());
    p.reply(p.request(c.notifications), 10);
    p.action(10);
    TB_COMPARE(c.clicks.count(), 1u);
}
#else
TB_TEST(fallbackAndTrayActivation) {
    nuski::EventLoop loop;
    DbusSession session(loop);
    nuski::desktop::SystemTrayIcon tray(loop);
    DesktopNotifications client(session, &tray);
    tb::test::SignalRecorder<> clicks;
    auto connection = clicks.connect(client.clicked);
    std::string received;
    client.fallback = [&](auto title, auto body) { received = std::string(title) + std::string(body); };
    TB_VERIFY(client.show("Reminder", "<raw>&"));
    TB_COMPARE(received, "Reminder<raw>&");
    tray.activated.emit();
    TB_COMPARE(clicks.count(), 1u);
}
#endif
TB_TEST_MAIN()
