// SPDX-License-Identifier: GPL-3.0-or-later
#include "app/icons.h"
#include "app/instance_guard.h"
#include "app/main_window.h"
#include "app/startup_diagnostics.h"
#include "storage/machine_state.h"

#include <nuski/core/fs.h>
#include <nuski/core/json.h>
#include <nuski/desktop/dbus_session.h>
#include <nuski/gfx/draw_list.h>
#include <nuski/gfx/font.h>
#include <nuski/gpu/gpu_presenter.h>
#include <nuski/window/software_presenter.h>
#include <nuski/window/window.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <utility>

namespace {
namespace fs = std::filesystem;
using namespace nuski;
using namespace todobench;

struct Options {
    fs::path workspace, state, report;
    bool diagnostics{}, safe_start{}, version{}, help{}, headless{};
};

std::string env(const char* name) {
    const auto* value = std::getenv(name);
    return value ? value : "";
}

fs::path default_state() {
#ifdef _WIN32
    return fs::path(env("LOCALAPPDATA")) / "TodoBench";
#elif defined(__APPLE__)
    return fs::path(env("HOME")) / "Library/Application Support/TodoBench";
#else
    const auto data = env("XDG_DATA_HOME");
    return (data.empty() ? fs::path(env("HOME")) / ".local/share" : fs::path(data)) / "TodoBench";
#endif
}

std::string platform(bool headless) {
    if (headless) return "headless";
#ifdef _WIN32
    return "windows";
#elif defined(__APPLE__)
    return "macos";
#else
    return "linux";
#endif
}

bool parse_flag(Options& o, std::string_view arg) {
    if (arg == "--help" || arg == "-h") return o.help = true;
    if (arg == "--version" || arg == "-v") return o.version = true;
    if (arg == "--diagnostics") return o.diagnostics = true;
    if (arg == "--safe-start") return o.safe_start = true;
    if (arg == "--headless") return o.headless = true;
    return arg.starts_with("-psn_");
}

Options parse_options(int argc, char** argv) {
    Options o;
    o.headless = env("TODOBENCH_HEADLESS") == "1";
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (parse_flag(o, arg)) continue;
        if (arg == "--state-dir" || arg == "--startup-check") {
            if (++i == argc) throw std::runtime_error("Missing value for " + arg);
            (arg == "--state-dir" ? o.state : o.report) = fs::absolute(argv[i]);
        } else if (arg.starts_with('-') || !o.workspace.empty())
            throw std::runtime_error("Unknown argument: " + arg);
        else
            o.workspace = fs::absolute(arg);
    }
    return o;
}

bool report(const Options& o, std::string state, std::int64_t pid, bool ready) {
    if (o.report.empty()) return true;
    const core::JsonValue json(core::JsonValue::Object{{"state", state},
                                                       {"ready", ready},
                                                       {"pid", pid},
                                                       {"platform", platform(o.headless)},
                                                       {"version", TODOBENCH_VERSION},
                                                       {"logs", application_log_directory()}});
    std::string error;
    if (core::AtomicFile::write(o.report, json.serialize(2), &error)) return true;
    std::cerr << "Cannot write startup report: " << error << '\n';
    return false;
}

std::optional<gfx::FontFace> load_fast_monospace() {
#ifdef _WIN32
    const fs::path root = fs::path(env("WINDIR").empty() ? "C:\\Windows" : env("WINDIR")) / "Fonts";
    const std::array candidates{root / "consola.ttf", root / "cour.ttf"};
#elif defined(__APPLE__)
    const std::array candidates{fs::path("/System/Library/Fonts/Menlo.ttc"),
                                fs::path("/System/Library/Fonts/SFNSMono.ttf"),
                                fs::path("/System/Library/Fonts/Monaco.ttf")};
#else
    const std::array candidates{fs::path("/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"),
                                fs::path("/usr/share/fonts/TTF/DejaVuSansMono.ttf"),
                                fs::path("/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf"),
                                fs::path("/usr/share/fonts/truetype/ubuntu/UbuntuMono-R.ttf"),
                                fs::path("/usr/share/fonts/noto/NotoSansMono-Regular.ttf")};
#endif
    for (const auto& path : candidates) {
        if (auto face = gfx::FontFace::loadFile(path, 0)) return face;
    }
    return std::nullopt;
}

gfx::FontFace load_font() {
    if (auto f = gfx::defaultSystemFont()) {
        if (auto face = gfx::FontFace::loadFile(f->path, f->face_index)) return *face;
    }
    for (const auto& f : gfx::discoverSystemFonts()) {
        if (auto face = gfx::FontFace::loadFile(f.path, f.face_index)) return *face;
    }
    throw std::runtime_error("No usable system font found for TodoBench");
}

void load_fast_fallbacks(gfx::FontCollection& fonts) {
#ifdef _WIN32
    const fs::path root = fs::path(env("WINDIR").empty() ? "C:\\Windows" : env("WINDIR")) / "Fonts";
    const std::array candidates{root / "seguisym.ttf", root / "arial.ttf"};
#elif defined(__APPLE__)
    const std::array candidates{fs::path("/System/Library/Fonts/LucidaGrande.ttc"),
                                fs::path("/System/Library/Fonts/Apple Symbols.ttf"),
                                fs::path("/System/Library/Fonts/SFNS.ttf"),
                                fs::path("/System/Library/Fonts/Supplemental/Arial Unicode.ttf")};
#else
    const std::array candidates{fs::path("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"),
                                fs::path("/usr/share/fonts/TTF/DejaVuSans.ttf"),
                                fs::path("/usr/share/fonts/noto/NotoSansSymbols2-Regular.ttf"),
                                fs::path("/usr/share/fonts/truetype/noto/NotoSansSymbols2-Regular.ttf")};
#endif
    for (const auto& path : candidates) {
        if (auto face = gfx::FontFace::loadFile(path, 0)) fonts.addFallback(std::move(*face));
    }
}

void configure_fonts(ui::UiContext& ctx) {
    load_fast_fallbacks(ctx.glyphs.fonts);
    ctx.glyphs.fonts.enableSystemFallbacks();
    if (auto mono = load_fast_monospace()) {
        ctx.setMonospaceFont(*mono);
        return;
    }
    for (const auto& f : gfx::discoverSystemFonts()) {
        const auto& family = f.names.family;
        if (family.find("Mono") == family.npos && family.find("Courier") == family.npos &&
            family.find("Consolas") == family.npos && family.find("Menlo") == family.npos)
            continue;
        if (auto face = gfx::FontFace::loadFile(f.path, f.face_index)) {
            ctx.setMonospaceFont(*face);
            return;
        }
    }
}

struct Session {
    EventLoop& loop;
    InstanceGuard& guard;
    const Options& options;
    window::Window& window;
    window::Presenter& presenter;
    ui::UiContext& ctx;
    MainWindow& root;
    int exit_code{}, ticks{};
    bool painted{};
    EventLoop::TimerId check{};
    Clock::Time start{};
    unsigned width{}, height{};
    float scale{};
    gfx::DrawList frame{};

    ~Session() {
        if (check) loop.cancelTimer(check);
        guard.stop();
        window.setEventCallback({});
        window.setPlatformEventCallback({});
        window.setCloseInterceptor({});
        ctx.flushDeferred();
        ctx.window = nullptr;
        ctx.presenter = nullptr;
        window.close();
    }

    void paint_error(const char* message) {
        std::fprintf(stderr, "TodoBench rendering failed: %s\n", message);
        exit_code = 2;
        loop.quit();
    }

    void paint() try {
        if (!window.isVisible() || !window.physicalWidth() || !window.physicalHeight()) return;
        if (width != window.physicalWidth() || height != window.physicalHeight() || scale != window.scale()) {
            width = window.physicalWidth();
            height = window.physicalHeight();
            scale = window.scale();
            if (!presenter.resize(width, height, scale)) return paint_error("Cannot resize presenter");
        }
        ctx.RenderFrame(root, frame, window.logicalWidth(), window.logicalHeight(), scale);
        presenter.present(frame, ctx.glyphs.atlas, ctx.sprites.atlas, ctx.rgba(ctx.theme.window));
        painted = true;
    } catch (const std::exception& error) {
        paint_error(error.what());
    }

    void check_startup() {
        const auto state = root.startup_state();
        const bool ready = window.isVisible() && (window.isExposed() || painted) && !state.empty();
        ticks = ready ? ticks + 1 : 0;
        if (ticks >= 2) {
            loop.cancelTimer(std::exchange(check, 0));
            log_startup_stage("ready-" + state);
            if (!report(options, state, guard.primary_pid(), true)) exit_code = 3;
        } else if (loop.now() - start >= std::chrono::seconds(30)) {
            log_startup_stage("startup-timeout");
            report(options, "timeout", guard.primary_pid(), false);
            exit_code = 4;
        }
        if (exit_code) loop.quit();
    }

    void wire() {
        window.setCloseInterceptor([this] { return root.handle_window_close_request(); });
        guard.on_activation([weak = WeakRef<MainWindow>(root)](const fs::path& path) {
            weak.invoke([&](MainWindow& w) { w.activate_from_ipc(path); });
        });
        window.setEventCallback([this](const window::InputEvent& e) {
            if (std::holds_alternative<window::PaintEvent>(e)) return paint();
            if (std::holds_alternative<window::CloseEvent>(e)) {
                if (window.isClosed()) {
                    root.quit_application();
                    return loop.quit();
                }
                (void)root.handle_window_close_request();
                return;
            }
            root.dispatch_input(e, ctx);
            window.requestFrame();
        });
        window.setPlatformEventCallback([this](const window::PlatformEvent& e) {
            ctx.dispatch(root, e);
            window.requestFrame();
        });
    }

    int run() {
        wire();
        window.show();
        window.requestFrame();
        start = loop.now();
        if (!options.report.empty()) check = loop.addTimer(100, true, [this] { check_startup(); });
        loop.post([this] {
            root.start_session(options.workspace, options.safe_start);
            window.requestFrame();
        });
        loop.run();
        return exit_code;
    }
};

void restore_size(window::WindowConfig& config, const Options& options) {
    config.width = 1280;
    config.height = 820;
    if (options.safe_start) return;
    const auto path = options.workspace.empty() ? last_workspace() : options.workspace;
    if (path.empty()) return;
    auto result = load_settings(path / "settings.json");
    if (const auto* settings = std::get_if<Settings>(&result)) {
        config.width = std::clamp(settings->window_width, 900, 7680);
        config.height = std::clamp(settings->window_height, 600, 4320);
    }
}

int run_primary(EventLoop& loop, InstanceGuard& guard, const Options& options) {
    ui::UiContext ctx(load_font(), themeTokens(), &loop);
    configure_fonts(ctx);
    window::WindowConfig config;
    config.title = "TodoBench";
    config.appId = "com.todobench.TodoBench";
    restore_size(config, options);
    config.minWidth = 680;
    config.minHeight = 560;
    config.visible = false;
    auto window = options.headless ? window::Window::createHeadless(config, loop)
                                   : window::Window::createNative(config, loop);
    if (!window) throw std::runtime_error("Cannot create TodoBench window");
    const std::array icons{launcher_icon_image(16), launcher_icon_image(32), launcher_icon_image(64),
                           launcher_icon_image(128)};
    window->setIcon(icons);
    std::unique_ptr<window::Presenter> presenter;
    if (options.headless)
        presenter = window::createSoftwarePresenter(window->surfaceHandle());
    else
        presenter =
            gpu::createPresenter(window->surfaceHandle(), window::RendererPolicy::HybridAuto, window.get());
    if (!presenter) throw std::runtime_error("Cannot create TodoBench presenter");
    std::unique_ptr<desktop::DbusSession> dbus;
    if (!options.headless) dbus = std::make_unique<desktop::DbusSession>(loop);
    MainWindow root({&loop,
                     window.get(),
                     dbus.get(),
                     !options.headless,
                     [&] { loop.quit(); },
                     [&](std::string_view title) { window->setTitle(title); },
                     {}});
    Session session{loop, guard, options, *window, *presenter, ctx, root};
    ctx.window = window.get();
    ctx.presenter = presenter.get();
    root.attach_context(ctx);
    log_startup_stage("main-window-created");
    return session.run();
}

int launch_gui(const Options& o) {
    set_diagnostics_platform_name(platform(o.headless));
    EventLoop loop;
    InstanceGuard guard(&loop);
    const auto outcome = guard.start(o.state.empty() ? default_state() : o.state, o.workspace);
    if (outcome == InstanceOutcome::Failed) {
        log_startup_stage("ipc-failed");
        std::cerr << guard.error() << '\n';
        report(o, "ipc-failed", 0, false);
        return 2;
    }
    if (outcome == InstanceOutcome::Activated) {
        log_startup_stage("existing-instance-activated");
        return report(o, "activated", guard.primary_pid(), true) ? 0 : 3;
    }
    log_startup_stage("primary-instance");
    return run_primary(loop, guard, o);
}
} // namespace

int main(int argc, char** argv) {
    try {
        const auto options = parse_options(argc, argv);
        if (options.help || options.version) {
            std::cout << "TodoBench " TODOBENCH_VERSION "\n";
            if (options.help)
                std::cout << "Native Markdown workspace task manager.\nUsage: TodoBench [--help|-h] "
                             "[--version|-v] [--diagnostics] [--safe-start] [--headless] [--state-dir <dir>] "
                             "[--startup-check <report.json>] [workspace-directory]\n";
            return 0;
        }
        if (!options.state.empty()) {
            fs::create_directories(options.state);
            set_machine_state_directory(options.state);
            if (!options.report.empty() &&
                !std::freopen((options.state / "stderr.log").string().c_str(), "a", stderr))
                return 2;
        }
        if (!initialize_diagnostics(options.state)) {
            std::cerr << "Cannot initialize startup logs\n";
            return 2;
        }
        if (options.diagnostics) {
            log_startup_stage("diagnostics");
            std::cout << application_diagnostics();
            return 0;
        }
        return launch_gui(options);
    } catch (const std::exception& error) {
        log_startup_stage("startup-exception");
        std::cerr << error.what() << '\n';
        return 2;
    }
}
