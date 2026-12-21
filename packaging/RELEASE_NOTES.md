TodoBench 0.2.0 is available for Linux, Windows, and macOS.

## Downloads

| Operating system | Installer | Portable package |
| --- | --- | --- |
| Linux x86_64 | [AppImage](https://github.com/masterhej/TodoBench/releases/download/v0.2.0/TodoBench-0.2.0-x86_64.AppImage) | [tar.gz](https://github.com/masterhej/TodoBench/releases/download/v0.2.0/TodoBench-0.2.0-linux-x86_64.tar.gz) |
| Windows x64 | [Per-user installer](https://github.com/masterhej/TodoBench/releases/download/v0.2.0/TodoBench-0.2.0-windows-x64-setup.exe) | [ZIP](https://github.com/masterhej/TodoBench/releases/download/v0.2.0/TodoBench-0.2.0-windows-x64.zip) |
| macOS Apple Silicon | [DMG](https://github.com/masterhej/TodoBench/releases/download/v0.2.0/TodoBench-0.2.0-macos-arm64.dmg) | [Application ZIP](https://github.com/masterhej/TodoBench/releases/download/v0.2.0/TodoBench-0.2.0-macos-arm64.zip) |
| macOS Intel | [DMG](https://github.com/masterhej/TodoBench/releases/download/v0.2.0/TodoBench-0.2.0-macos-x86_64.dmg) | [Application ZIP](https://github.com/masterhej/TodoBench/releases/download/v0.2.0/TodoBench-0.2.0-macos-x86_64.zip) |

The UI toolkit (**Nuski**) is statically linked and required runtime libraries are bundled. Linux targets Ubuntu 22.04 or compatible newer systems. Windows packages have no publisher certificate. macOS apps are ad-hoc signed and not notarized; see the [installation guide](https://github.com/masterhej/TodoBench/blob/main/docs/packaging.md#packages-and-unsigned-installation) for first-launch steps.

[SHA-256 checksums](https://github.com/masterhej/TodoBench/releases/download/v0.2.0/zz-TodoBench-0.2.0-SHA256SUMS.txt) and [corresponding source and build information](https://github.com/masterhej/TodoBench/releases/download/v0.2.0/zz-TodoBench-0.2.0-source-and-build-info.zip) are also available.

## What changed

- **Migrated native UI from Qt 6 to [Nuski](https://github.com/cyberfracture/nuski) (`v0.1.0`)**: TodoBench now ships with a statically linked C++20/Nuski desktop interface and zero Qt runtime dependencies.
- **Refreshed desktop UI & theming**: Consistent Nuski theme tokens across all 11 appearance presets (including custom color overrides), native framed modals, multi-size window icons, keyboard-accessible menus and context actions, and custom Visual / Source / History Markdown views.
- **Full workspace & interoperability compatibility**: Preserves Workspace Format v1 (plain Markdown + YAML front matter, JSON settings, `.7z` snapshots, conflict recovery, history, and trash) and mdbase v0.3 import/export via the statically linked Rust bridge.
- **AppImage update metadata**: Continues publishing `.AppImage.zsync` alongside the AppImage for external updaters such as AppImageUpdate. TodoBench does not automatically check for or install updates.

TodoBench source code is licensed under GPL-3.0-or-later; combined distributions including Nuski (`GPL-3.0-only`) are distributed under GPL-3.0-only.
