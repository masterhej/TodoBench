// SPDX-License-Identifier: GPL-3.0-or-later
#include "storage/archive_safety.h"
#include "storage/attachment_store.h"
#include "storage/history_store.h"
#include "storage/settings_codec.h"
#include "storage/trash_store.h"
#include "storage/workspace_archive.h"
#include "storage/workspace_scanner.h"
#include "storage/workspace_store.h"
#include "tb_test.h"

#include <nuski/core/fs.h>
#include <nuski/core/process.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <variant>

using namespace todobench;

namespace {
bool workspace_created(const std::filesystem::path& workspace, const char* name) {
    return WorkspaceStore::create_workspace(workspace, name).status == SaveStatus::Saved;
}

bool export_import_preserves_notes(const std::filesystem::path& root) {
    const auto workspace = root / "workspace";
    if (!workspace_created(workspace, "Archive")) return false;
    std::ofstream(workspace / "notes.txt") << "portable";
    const auto archive = root / "workspace.7z";
    if (!WorkspaceArchive::export_workspace(workspace, archive).success) return false;
    if (!std::filesystem::is_regular_file(archive)) return false;
    const auto restored = root / "restored";
    if (!WorkspaceArchive::import_workspace(archive, restored).success) return false;
    return std::filesystem::exists(restored / "settings.json") &&
           std::filesystem::exists(restored / "notes.txt") &&
           std::filesystem::exists(restored / "projects");
}

bool import_enclosing_root_succeeds(const std::filesystem::path& root) {
    const auto workspace = root / "workspace";
    if (!workspace_created(workspace, "Nested")) return false;
    const auto enclosing = root / "enclosing";
    std::filesystem::create_directories(enclosing);
    std::filesystem::copy(workspace, enclosing / "My Workspace", std::filesystem::copy_options::recursive);
    const auto wrapped_archive = root / "wrapped.7z";
    if (!WorkspaceArchive::export_workspace(enclosing, wrapped_archive).success) return false;
    const auto restored = root / "restored";
    if (!WorkspaceArchive::import_workspace(wrapped_archive, restored).success) return false;
    return std::filesystem::exists(restored / "settings.json") && std::filesystem::exists(restored / "projects");
}

bool support_data_survives_round_trip(const std::filesystem::path& root) {
    const auto workspace = root / "workspace";
    if (!workspace_created(workspace, "Support data")) return false;
    for (const auto* directory : {"history", "trash", "conflicts", "recovery"}) {
        const auto path = workspace / ".todobench" / directory / "marker.txt";
        std::filesystem::create_directories(path.parent_path());
        std::ofstream(path) << directory;
    }
    const auto archive = root / "support.7z";
    if (!WorkspaceArchive::export_workspace(workspace, archive).success) return false;
    const auto restored = root / "support-restored";
    if (!WorkspaceArchive::import_workspace(archive, restored).success) return false;
    for (const auto* directory : {"history", "trash", "conflicts", "recovery"}) {
        if (!std::filesystem::exists(restored / ".todobench" / directory / "marker.txt")) return false;
    }
    return true;
}

bool cancellation_cleans_temporary_files(const std::filesystem::path& root) {
    const auto workspace = root / "workspace";
    if (!workspace_created(workspace, "Cancel")) return false;
    std::ofstream(workspace / "payload.txt") << "payload";
    const auto archive = root / "cancelled.7z";
    const auto exported = WorkspaceArchive::export_workspace(
        workspace, archive, {}, [](std::uint64_t, std::uint64_t) { return false; });
    if (exported.success || exported.error.find("cancelled") == std::string::npos) return false;
    if (std::filesystem::exists(archive)) return false;
    const auto valid_archive = root / "valid.7z";
    if (!WorkspaceArchive::export_workspace(workspace, valid_archive).success) return false;
    const auto destination = root / "cancelled-import";
    const auto imported = WorkspaceArchive::import_workspace(
        valid_archive, destination, {}, [](std::uint64_t, std::uint64_t) { return false; });
    return !imported.success && imported.error.find("cancelled") != std::string::npos &&
           !std::filesystem::exists(destination);
}

struct SeededWorkspace {
    std::filesystem::path root;
    std::string workspace_name;
    std::string task_id;
    std::string trashed_id;
    std::string history_id;
    std::string attachment_relative;
    std::string attachment_bytes;
};

void write_text(const std::filesystem::path& path, const std::string& content) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    output << content;
}

std::string read_text(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

std::filesystem::path first_project_tasks(const std::filesystem::path& workspace) {
    for (const auto& entry : std::filesystem::directory_iterator(workspace / "projects")) {
        if (std::filesystem::exists(entry.path() / "project.md")) return entry.path() / "tasks";
    }
    return {};
}

TaskRecord make_task(const std::filesystem::path& task_md, const std::string& id, const std::string& title) {
    TaskRecord task;
    task.id = id;
    task.title = title;
    task.source_path = task_md.string();
    task.body = "\nNotes that must survive the archive round trip.\n";
    task.created_at = "2026-09-04T20:00:00Z";
    task.updated_at = task.created_at;
    task.revision = "123e4567-e89b-12d3-a456-426614174099";
    return task;
}

SeededWorkspace make_seed(const std::filesystem::path& root) {
    SeededWorkspace seeded;
    seeded.root = root;
    seeded.workspace_name = "Portable identity";
    seeded.task_id = "123e4567-e89b-12d3-a456-426614174111";
    seeded.trashed_id = "123e4567-e89b-12d3-a456-426614174222";
    seeded.history_id = "123e4567-e89b-12d3-a456-426614174333";
    seeded.attachment_bytes = "fake-png-bytes";
    return seeded;
}

bool seed_portable_workspace(SeededWorkspace& seeded) {
    if (WorkspaceStore::create_workspace(seeded.root, seeded.workspace_name).status != SaveStatus::Saved) return false;
    const auto tasks = first_project_tasks(seeded.root);
    if (tasks.empty()) return false;
    auto keep = make_task(tasks / ("keep--" + seeded.task_id) / "task.md", seeded.task_id, "Keep identity");
    WorkspaceStore store(seeded.root);
    if (store.create_task(keep).status != SaveStatus::Saved) return false;
    write_text(seeded.root / "incoming.png", seeded.attachment_bytes);
    const auto attached =
        AttachmentStore::import_file(std::filesystem::path(keep.source_path).parent_path(), seeded.root / "incoming.png");
    if (!attached.success) return false;
    seeded.attachment_relative = attached.relative_link;
    HistoryStore history(seeded.root);
    if (!history.snapshot_branch({keep}, seeded.history_id).success) return false;
    auto trash_task = make_task(tasks / ("trash--" + seeded.trashed_id) / "task.md", seeded.trashed_id, "Trashed");
    if (store.create_task(trash_task).status != SaveStatus::Saved) return false;
    return TrashStore(seeded.root).move_to_trash({trash_task}).status == TrashStatus::Succeeded;
}

bool history_contains_task(const std::filesystem::path& restored, const std::string& history_id,
                           const std::string& task_id) {
    const auto directory = restored / ".todobench" / "history" / history_id;
    if (!std::filesystem::is_directory(directory)) return false;
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        if (!entry.is_regular_file()) continue;
        if (read_text(entry.path()).find(task_id) != std::string::npos) return true;
    }
    return false;
}

bool settings_name_is(const std::filesystem::path& restored, const std::string& name) {
    const auto loaded = load_settings(restored / "settings.json");
    if (!std::holds_alternative<Settings>(loaded)) return false;
    return std::get<Settings>(loaded).workspace_name == name;
}

bool trash_contains_one_item(const std::filesystem::path& restored) {
    std::string error;
    const auto items = TrashStore(restored).list(error);
    return error.empty() && items.size() == 1;
}

bool restored_workspace_matches(const SeededWorkspace& seeded, const std::filesystem::path& restored) {
    WorkspaceScanner scanner;
    const auto snapshot = scanner.scan(restored);
    if (!snapshot.tasks.contains(seeded.task_id)) return false;
    if (snapshot.tasks.contains(seeded.trashed_id)) return false;
    const auto& task = snapshot.tasks.at(seeded.task_id);
    if (task.title != "Keep identity") return false;
    const auto asset = std::filesystem::path(task.source_path).parent_path() / seeded.attachment_relative;
    if (read_text(asset) != seeded.attachment_bytes) return false;
    if (!history_contains_task(restored, seeded.history_id, seeded.task_id)) return false;
    if (!settings_name_is(restored, seeded.workspace_name)) return false;
    return trash_contains_one_item(restored);
}

std::optional<std::filesystem::path> seven_zip_path() {
    if (const auto found = nuski::core::StandardPaths::findExecutable("7z")) return found;
    if (const auto modern = nuski::core::StandardPaths::findExecutable("7zz")) return modern;
    return nuski::core::StandardPaths::findExecutable("7za");
}

bool run_command(const std::filesystem::path& program, const nuski::core::Arguments& args,
                 const std::filesystem::path& working_directory, std::string& error) {
    nuski::core::ProcessSpec spec;
    spec.executable = program;
    spec.arguments = args;
    spec.workingDirectory = working_directory;
    spec.timeoutMs = 60000;
    const auto result = nuski::core::Process::exec(spec, &error);
    if (!result) return false;
    if (result->timedOut) {
        error = "command timed out: " + program.string();
        return false;
    }
    if (result->exitCode != 0) {
        error = result->stderrData.empty() ? result->stdoutData : result->stderrData;
        return false;
    }
    return true;
}

bool export_import_round_trip(const SeededWorkspace& seeded, const std::filesystem::path& archive,
                              const std::filesystem::path& restored) {
    if (!WorkspaceArchive::export_workspace(seeded.root, archive).success) return false;
    if (!WorkspaceArchive::import_workspace(archive, restored).success) return false;
    return restored_workspace_matches(seeded, restored);
}

bool extract_with_seven_zip(const std::filesystem::path& archive, const std::filesystem::path& extracted,
                            const std::filesystem::path& working_directory) {
    const auto program = seven_zip_path();
    if (!program) return false;
    std::string error;
    const nuski::core::Arguments args{"x", archive.string(), "-o" + extracted.string(), "-y"};
    return run_command(*program, args, working_directory, error);
}

bool archive_with_seven_zip(const std::filesystem::path& workspace, const std::filesystem::path& archive) {
    const auto program = seven_zip_path();
    if (!program) return false;
    std::string error;
    const nuski::core::Arguments args{"a", "-t7z", "-m0=lzma", archive.string(), "."};
    return run_command(*program, args, workspace, error);
}
}  // namespace

TB_TEST(acceptsRegularWorkspaceEntries) {
    std::string error;
    const auto paths = validate_archive_manifest({{"settings.json", ArchiveEntryType::RegularFile},
                                                  {"projects", ArchiveEntryType::Directory},
                                                  {"projects/work/project.md", ArchiveEntryType::RegularFile}},
                                                 error);
    TB_VERIFY(error.empty());
    TB_COMPARE(paths.size(), std::size_t(3));
    TB_COMPARE(paths[2], "projects/work/project.md");
}

TB_TEST(rejectsUnsafePathsAndTypes) {
    const auto traversal = validate_archive_entry({"projects/../settings.json", ArchiveEntryType::RegularFile});
    TB_VERIFY(!traversal.valid);
    const auto absolute = validate_archive_entry({"/etc/passwd", ArchiveEntryType::RegularFile});
    TB_VERIFY(!absolute.valid);
    const auto link = validate_archive_entry({"settings.json", ArchiveEntryType::SymbolicLink});
    TB_VERIFY(!link.valid);
}

TB_TEST(exportsAndImportsSevenZipWorkspace) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    TB_VERIFY(export_import_preserves_notes(temporary.path()));
}

TB_TEST(enforcesArchiveLimits) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto workspace = temporary.path() / "workspace";
    TB_COMPARE(WorkspaceStore::create_workspace(workspace, "Limits").status, SaveStatus::Saved);
    std::ofstream(workspace / "large.txt") << "0123456789";
    const auto archive = temporary.path() / "limited.7z";
    const ArchiveLimits entry_limit{1, 1024};
    const auto exported = WorkspaceArchive::export_workspace(workspace, archive, entry_limit);
    TB_VERIFY(!exported.success);
    TB_VERIFY(exported.error.find("entry limit") != std::string::npos);
    const ArchiveLimits byte_limit{100, 4};
    const auto byte_archive = temporary.path() / "bytes.7z";
    const auto byte_export = WorkspaceArchive::export_workspace(workspace, byte_archive, byte_limit);
    TB_VERIFY(!byte_export.success);
    TB_VERIFY(byte_export.error.find("byte limit") != std::string::npos);
}

TB_TEST(importsEnclosingWorkspaceRoot) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    TB_VERIFY(import_enclosing_root_succeeds(temporary.path()));
}

TB_TEST(preservesWorkspaceSupportData) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    TB_VERIFY(support_data_survives_round_trip(temporary.path()));
}

TB_TEST(rejectsMalformedArchiveWithoutTouchingDestination) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    const auto malformed = temporary.path() / "malformed.7z";
    std::ofstream(malformed, std::ios::binary) << "not a 7z archive";
    const auto destination = temporary.path() / "destination";
    const auto imported = WorkspaceArchive::import_workspace(malformed, destination);
    TB_VERIFY(!imported.success);
    TB_VERIFY(!std::filesystem::exists(destination));
}

TB_TEST(cancellationRemovesTemporaryArtifacts) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    TB_VERIFY(cancellation_cleans_temporary_files(temporary.path()));
}

TB_TEST(rejectsNormalizedDuplicates) {
    std::string error;
    const auto paths = validate_archive_manifest({{"./settings.json", ArchiveEntryType::RegularFile},
                                                  {"settings.json", ArchiveEntryType::RegularFile}},
                                                 error);
    TB_VERIFY(paths.empty());
    TB_VERIFY(error.find("duplicate") != std::string::npos);
}

TB_TEST(roundTripsIdentityAttachmentsHistoryAndTrash) {
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    auto seeded = make_seed(temporary.path() / "workspace");
    TB_VERIFY(seed_portable_workspace(seeded));
    const auto archive = temporary.path() / "identity.7z";
    const auto restored = temporary.path() / "restored";
    TB_VERIFY(export_import_round_trip(seeded, archive, restored));
}

TB_TEST(sevenZipExtractsExportedArchive) {
    TB_VERIFY(seven_zip_path().has_value());
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    auto seeded = make_seed(temporary.path() / "workspace");
    TB_VERIFY(seed_portable_workspace(seeded));
    const auto archive = temporary.path() / "from-app.7z";
    const auto extracted = temporary.path() / "extracted";
    TB_VERIFY(WorkspaceArchive::export_workspace(seeded.root, archive).success);
    TB_VERIFY(extract_with_seven_zip(archive, extracted, temporary.path()));
    TB_VERIFY(restored_workspace_matches(seeded, extracted));
}

TB_TEST(importsArchiveCreatedBySevenZip) {
    TB_VERIFY(seven_zip_path().has_value());
    tb::test::TempDir temporary;
    TB_VERIFY(temporary.is_valid());
    auto seeded = make_seed(temporary.path() / "workspace");
    TB_VERIFY(seed_portable_workspace(seeded));
    const auto archive = temporary.path() / "from-7zip.7z";
    const auto restored = temporary.path() / "imported-from-7zip";
    TB_VERIFY(archive_with_seven_zip(seeded.root, archive));
    const auto imported = WorkspaceArchive::import_workspace(archive, restored);
    TB_VERIFY2(imported.success, imported.error);
    TB_VERIFY(restored_workspace_matches(seeded, restored));
}

TB_TEST_MAIN()
