# Development and validation

The required local stage gate is:

```bash
cmake --preset dev
cmake --build --preset dev
ctest --preset dev --output-on-failure
python scripts/check-quality.py --build-dir build/dev
```

Use `cmake --preset asan` for Linux AddressSanitizer/UndefinedBehaviorSanitizer and `cmake --preset release` for a release build.

The native project uses C++20 with Nuski. CMake checks `TODOBENCH_NUSKI_DIR` first,
then looks for an installed Nuski package on `CMAKE_PREFIX_PATH`. If neither is
available, `FetchContent` defaults to Nuski `v0.1.0`. Use system packages or vcpkg
manifest mode for yaml-cpp, cmark-gfm, and libarchive.

If `VCPKG_ROOT` is set, configure with:

```bash
cmake --preset dev -DCMAKE_TOOLCHAIN_FILE="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
```

Lizard 1.24.0 is required for the cyclomatic gate. A project virtualenv is enough:

```bash
python3 -m venv .venv
.venv/bin/pip install -r requirements-dev.txt
.venv/bin/python scripts/check-quality.py --build-dir build/dev
```

Standalone 7-Zip (`7z` or `7zz`) is required for archive interoperability tests.

Packaging entry points and remaining platform gaps are documented in `docs/packaging.md`.

The public persisted-data contract is [workspace-format-v1.md](workspace-format-v1.md).


## Workspace performance regression

The main-window suite includes a 1,500-task workspace with notes and 1,500 attachment
files. It reports initial-open and note-save times, and verifies that saving one
note preserves unrelated persistent model indexes. Run it independently with:

```bash
build/dev/test_main_window large_workspace_1500_tasks_and_attachments_render_filter_and_edit
```

Normal commands update affected records instead of reparsing every task. Task rows
are retained when their identity and position are unchanged. External scan results
run in a worker and are rejected if a newer command or workspace switch supersedes
them. Filesystem notifications are debounced, watch registrations are updated by
difference, and a background ten-second poll covers missed watcher events. Windows
uses background polling every second instead of native watches, whose open handles
can block directory renames. Attachment
directories are excluded from metadata polling. Initial workspace loading and
transaction writes remain synchronous; benchmark results should not be presented
as guarantees for network disks or arbitrarily large attachments.
