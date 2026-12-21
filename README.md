![TodoBench — native Markdown workspace task manager for Linux, Windows, and macOS](docs/images/todobench-preview.png)

<p align="center">
  <img src="packaging/icons/todobench.png" width="104" height="104" alt="TodoBench blue checklist logo">
</p>

<h1 align="center">TodoBench</h1>

<p align="center">
  <strong>A clear place for your tasks. An ordinary folder for your work.</strong><br>
  A native desktop task manager with projects, subtasks, Markdown notes, and portable workspaces.<br>
  Your tasks and attachments stay in files you can read, edit, and take with you.
</p>

<p align="center">
  <a href="https://github.com/masterhej/TodoBench/actions/workflows/ci.yml"><img src="https://img.shields.io/github/actions/workflow/status/masterhej/TodoBench/ci.yml?branch=main&amp;label=build" alt="Build status"></a>
  <a href="https://github.com/masterhej/TodoBench/releases/latest"><img src="https://img.shields.io/github/v/release/masterhej/TodoBench?color=3d6ea8" alt="Latest release"></a>
  <a href="https://github.com/masterhej/TodoBench/releases"><img src="https://img.shields.io/github/downloads/masterhej/TodoBench/total?color=3d6ea8" alt="Release downloads"></a>
  <a href="https://deepwiki.com/masterhej/TodoBench"><img src="https://deepwiki.com/badge.svg" alt="Ask DeepWiki"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL--3.0-53657b" alt="GPL-3.0 license"></a>
  <a href="#download"><img src="https://img.shields.io/badge/Linux%20%C2%B7%20Windows%20%C2%B7%20macOS-25354a" alt="Available for Linux, Windows, and macOS"></a>
</p>

<p align="center">
  <a href="https://masterhej.github.io/TodoBench/">Website</a> ·
  <a href="#download">Download</a> ·
  <a href="#quick-start">Quick start</a> ·
  <a href="docs/workspace-format-v1.md">Workspace format</a> ·
  <a href="https://github.com/masterhej/TodoBench/issues">Issues</a>
</p>

![TodoBench showing the Team project sample, nested tasks, priorities, due dates, and Markdown notes](site/assets/screenshots/team.png)

<p align="center"><sub>The actual desktop app, showing the included Team project sample. Sample people and projects are fictional.</sub></p>

## Keep the task and its context together

TodoBench keeps your project tabs and task list beside the details of the selected task. Organize a household job, plan a move, or track a project through drafting, review, and handoff. Notes and attachments stay with the work they describe.

| What you need | What TodoBench gives you |
| --- | --- |
| See the next step | Nested projects and subtasks, five task states, priorities, tags, and due dates |
| Keep the details nearby | Markdown notes with **Visual**, **Source**, and **History** views, checklists, links, and attachments |
| Focus on a slice of work | Project tabs, saved views, and filters that combine text, tags, project names, and states |
| Remember recurring work | Date-only scheduling, calendar-based or after-completion recurrence, and reminders |
| Make the app comfortable | Eleven appearance choices, custom colors, and Browser or Total Commander keyboard presets |
| Keep control of your data | Ordinary Markdown and JSON files, complete `.7z` snapshots, history, trash, and conflict recovery |
| Import and export | Export your workspace as an [mdbase v0.3 collection](docs/mdbase-transfer-v1.md); import v0.3 collections with field mapping and preview |

## Download

**[TodoBench v0.2.0](https://github.com/masterhej/TodoBench/releases/tag/v0.2.0)** is available for all four targets below. The UI toolkit (**Nuski**) is statically linked; no separate GUI runtime installation is required.

| Platform | Install | Portable |
| --- | --- | --- |
| Linux x86_64 | [AppImage](https://github.com/masterhej/TodoBench/releases/download/v0.2.0/TodoBench-0.2.0-x86_64.AppImage) | [Bundled tar.gz](https://github.com/masterhej/TodoBench/releases/download/v0.2.0/TodoBench-0.2.0-linux-x86_64.tar.gz) |
| Windows x64 | [Per-user installer](https://github.com/masterhej/TodoBench/releases/download/v0.2.0/TodoBench-0.2.0-windows-x64-setup.exe) | [ZIP](https://github.com/masterhej/TodoBench/releases/download/v0.2.0/TodoBench-0.2.0-windows-x64.zip) |
| macOS Apple Silicon | [DMG](https://github.com/masterhej/TodoBench/releases/download/v0.2.0/TodoBench-0.2.0-macos-arm64.dmg) | [Application ZIP](https://github.com/masterhej/TodoBench/releases/download/v0.2.0/TodoBench-0.2.0-macos-arm64.zip) |
| macOS Intel | [DMG](https://github.com/masterhej/TodoBench/releases/download/v0.2.0/TodoBench-0.2.0-macos-x86_64.dmg) | [Application ZIP](https://github.com/masterhej/TodoBench/releases/download/v0.2.0/TodoBench-0.2.0-macos-x86_64.zip) |

Linux packages target Ubuntu 22.04 or compatible newer systems. Make the AppImage executable before opening it; without FUSE, use `APPIMAGE_EXTRACT_AND_RUN=1`. Windows packages have no publisher certificate. macOS apps are ad-hoc signed, without notarization. See the [installation guide](docs/packaging.md#packages-and-unsigned-installation) for first-launch steps.

The release includes [SHA-256 checksums](https://github.com/masterhej/TodoBench/releases/download/v0.2.0/zz-TodoBench-0.2.0-SHA256SUMS.txt) and [corresponding source and build information](https://github.com/masterhej/TodoBench/releases/download/v0.2.0/zz-TodoBench-0.2.0-source-and-build-info.zip). [All releases →](https://github.com/masterhej/TodoBench/releases)

## Quick start

1. **Open TodoBench.** The first-launch guide can create a workspace or open an existing folder.
2. **Choose a starting point.** Start with an empty Inbox, everyday to-dos, a move, a team project, a website project, or the guided feature tour.
3. **Choose an empty folder, theme, and keyboard preset.** Preview the sample before creating it. Files go directly into your chosen folder.
4. **Make it yours.** Add a task, expand its subtasks, write notes, or use **Open tab…** to choose a project or saved view.

TodoBench reopens your last workspace, tabs, and filters on launch. Return to **Help → Getting started** whenever you need the guide. Sample dates are relative to creation day and sample reminders are off.

[Read the getting-started guide →](docs/getting-started.md)

<table>
  <tr><th width="50%">Everyday to-dos</th><th width="50%">Move into a new home</th></tr>
  <tr>
    <td><a href="site/assets/screenshots/everyday.png"><img src="site/assets/screenshots/everyday.png" alt="Everyday tasks sample with shopping, appointments, and household notes"></a></td>
    <td><a href="site/assets/screenshots/home.png"><img src="site/assets/screenshots/home.png" alt="Moving home sample with bookings, packing, and moving-day notes"></a></td>
  </tr>
</table>

## Workspaces you can read and take with you

```text
my-workspace/
├── settings.json
└── projects/
    └── inbox/
        ├── project.md
        └── tasks/
            └── plan-the-week/
                ├── task.md
                └── assets/
                    └── brief.pdf
```

Task and project metadata live in YAML front matter; notes are Markdown. Settings are JSON. Stable UUIDs identify tasks and projects, folders determine project membership, and relative links keep attachments portable.

- **Edit with other tools.** Metadata edits preserve note bodies byte-for-byte and retain unknown fields, including nested extensions. Unsupported Markdown remains editable in Source.
- **Keep competing edits.** Clean external changes reload; stale saves retain competing versions for recovery. Opening or inspecting a file does not rewrite it.
- **Export the whole workspace.** Standard `.7z` snapshots include attachments, unknown files, history, trash, and recovery material. Transient locks are excluded.
- **Build another client.** The [workspace v1 specification](docs/workspace-format-v1.md), [representative fixtures](docs/fixtures/workspace-v1), and [independent reference test](scripts/reference-interop.py) define the public interoperability interface.

TodoBench works locally without a hosted account. Automatic synchronization and merging are outside this release; see the specification before coordinating external writers.

## An appearance that suits your desk

Choose **View → Appearance** for System, Light, Dark, Midnight, Blue, Green, Brown, Amber, Purple, Rose, or Paper. Each preset can keep its own custom colors. Light has a white editor; named presets use consistent Nuski theme tokens across every view and dialog.

<table>
  <tr><th width="50%">Dark</th><th width="50%">Brown</th></tr>
  <tr>
    <td><a href="site/assets/screenshots/dark.png"><img src="site/assets/screenshots/dark.png" alt="TodoBench Team handbook sample in the Dark theme"></a></td>
    <td><a href="site/assets/screenshots/brown.png"><img src="site/assets/screenshots/brown.png" alt="TodoBench Team handbook sample in the Brown theme"></a></td>
  </tr>
</table>

[Preview themes on the website →](https://masterhej.github.io/TodoBench/#appearance)

## Build from source

TodoBench uses **C++20**, **[Nuski](https://github.com/cyberfracture/nuski)**, CMake 3.24+, Ninja, yaml-cpp, libarchive, and Rust 1.94 for the statically linked mdbase bridge. CMake resolves Nuski via `-DTODOBENCH_NUSKI_DIR`, an installed `Nuski` CMake package on `CMAKE_PREFIX_PATH`, or `FetchContent`. Python 3.10+, Node 22 for the development-only mdbase oracle, the development requirements, and standalone 7-Zip are needed for full validation. Packaged TodoBench does not require Rust or Node at runtime.

```bash
python -m pip install -r requirements-dev.txt
cmake --preset dev
cmake --build --preset dev --parallel
ctest --preset dev --output-on-failure
python scripts/check-quality.py --build-dir build/dev
```

Provide your Nuski and dependency paths as described in the [build guide](docs/packaging.md#build-from-source). Windows uses MSVC and the pinned vcpkg baseline. Start the development build with `./build/dev/TodoBench`, optionally followed by a workspace path. The `asan` and `release` presets are also available.

CI runs the native suite across Linux, Windows, Intel macOS, and Apple Silicon macOS, plus Linux sanitizers, complexity checks, and workflow lint. Release gates verify packaged startup, dependencies, workspace round trips, and downloaded checksums before publication.

## Documentation and contributing

| Guide | Covers |
| --- | --- |
| [Getting started](docs/getting-started.md) | Samples, first launch, project tabs, filters, and custom colors |
| [Installation and packaging](docs/packaging.md) | Platform requirements, unsigned installation, source builds, and release verification |
| [Workspace format v1](docs/workspace-format-v1.md) | Persisted fields, safe external edits, attachment paths, and archive rules |
| [mdbase transfer v1](docs/mdbase-transfer-v1.md) | Export profile, import mappings, preserved data, safety, and current limitations |
| [Development](docs/development.md) | Tooling, native tests, sanitizers, and complexity gates |
| [Contributing](CONTRIBUTING.md) | Bug reports, changes, and validation |
| [Website maintenance](docs/website.md) | Static site build, screenshots, and GitHub Pages deployment |

Found a problem or have an idea? [Open an issue](https://github.com/masterhej/TodoBench/issues). Please include your platform, TodoBench version, and steps to reproduce a bug.

## License

Copyright © 2026 Aleksandr Oreshkin. TodoBench source code is free software under **GPL-3.0-or-later**; combined binary distributions including Nuski (`GPL-3.0-only`) are distributed under **GPL-3.0-only**. It comes without any warranty.

See [LICENSE](LICENSE) and [third-party notices](packaging/THIRD_PARTY_NOTICES.md), including Nuski (`GPL-3.0-only`), Unicode-3.0 data notices, and the bundled Lucide icons. Corresponding source and build instructions accompany release binaries.
