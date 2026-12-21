cmake_minimum_required(VERSION 3.24)

project(TodoBench VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(MSVC)
    add_compile_options(/utf-8)
    # The statically linked Rust mdbase engine needs more than Windows' 1 MiB
    # default stack in debug builds. Match the stack available to the transfer
    # worker threads so direct storage calls are safe as well.
    add_link_options(/STACK:8388608)
endif()

option(TODOBENCH_BUILD_TESTS "Build TodoBench tests" ON)
set(TODOBENCH_NUSKI_DIR "" CACHE PATH "Path to a local Nuski source checkout")
set(TODOBENCH_NUSKI_GIT_REPOSITORY "https://github.com/cyberfracture/nuski.git"
    CACHE STRING "Git repository URL for Nuski FetchContent fallback")
set(TODOBENCH_NUSKI_GIT_TAG "v0.1.0"
    CACHE STRING "Git tag or commit for the Nuski FetchContent fallback only (TODOBENCH_NUSKI_DIR and CMAKE_PREFIX_PATH take precedence)")

if(TODOBENCH_NUSKI_DIR)
    set(NUSKI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(NUSKI_BUILD_GALLERY OFF CACHE BOOL "" FORCE)
    set(NUSKI_INSTALL OFF CACHE BOOL "" FORCE)
    add_subdirectory("${TODOBENCH_NUSKI_DIR}" "${CMAKE_BINARY_DIR}/_deps/nuski-build" EXCLUDE_FROM_ALL)
else()
    find_package(Nuski CONFIG QUIET COMPONENTS core gfx window gpu ui desktop agent)
    if(NOT Nuski_FOUND)
        include(FetchContent)
        set(NUSKI_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(NUSKI_BUILD_GALLERY OFF CACHE BOOL "" FORCE)
        set(NUSKI_INSTALL OFF CACHE BOOL "" FORCE)
        FetchContent_Declare(Nuski
            GIT_REPOSITORY "${TODOBENCH_NUSKI_GIT_REPOSITORY}"
            GIT_TAG "${TODOBENCH_NUSKI_GIT_TAG}"
        )
        FetchContent_MakeAvailable(Nuski)
    endif()
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_package(yaml-cpp CONFIG REQUIRED)
if(NOT TARGET yaml-cpp::yaml-cpp)
    add_library(yaml-cpp::yaml-cpp ALIAS yaml-cpp)
endif()
find_package(LibArchive REQUIRED)
set(TODOBENCH_LIBARCHIVE_EXTRA_LIBS "")
if(LibArchive_LIBRARIES MATCHES "\\.a$")
    find_package(Iconv QUIET)
    if(TARGET Iconv::Iconv)
        list(APPEND TODOBENCH_LIBARCHIVE_EXTRA_LIBS Iconv::Iconv)
    endif()
    find_package(ZLIB QUIET)
    if(TARGET ZLIB::ZLIB)
        list(APPEND TODOBENCH_LIBARCHIVE_EXTRA_LIBS ZLIB::ZLIB)
    endif()
    find_package(BZip2 QUIET)
    if(TARGET BZip2::BZip2)
        list(APPEND TODOBENCH_LIBARCHIVE_EXTRA_LIBS BZip2::BZip2)
    endif()
    find_package(LibLZMA QUIET)
    if(TARGET LibLZMA::LibLZMA)
        list(APPEND TODOBENCH_LIBARCHIVE_EXTRA_LIBS LibLZMA::LibLZMA)
    endif()
    find_package(zstd CONFIG QUIET)
    if(TARGET zstd::libzstd_static)
        list(APPEND TODOBENCH_LIBARCHIVE_EXTRA_LIBS zstd::libzstd_static)
    elseif(TARGET zstd::libzstd_shared)
        list(APPEND TODOBENCH_LIBARCHIVE_EXTRA_LIBS zstd::libzstd_shared)
    endif()
    find_package(lz4 CONFIG QUIET)
    if(TARGET lz4::lz4)
        list(APPEND TODOBENCH_LIBARCHIVE_EXTRA_LIBS lz4::lz4)
    endif()
endif()
find_package(Threads REQUIRED)
find_package(cmark-gfm CONFIG QUIET)
find_package(cmark-gfm-extensions CONFIG QUIET)
find_library(CMARK_EXTENSIONS_LIBRARY NAMES cmark-gfm-extensions)
find_path(CMARK_INCLUDE_DIR NAMES cmark-gfm.h)
find_library(CMARK_LIBRARY NAMES cmark-gfm cmark)

# Generate deterministic embedded workflow and Lucide SVG icon headers.
set(TODOBENCH_GENERATED_DIR "${CMAKE_BINARY_DIR}/generated")
set(TODOBENCH_EMBEDDED_WORKFLOWS_H "${TODOBENCH_GENERATED_DIR}/storage/todobench_embedded_workflows.h")
set(TODOBENCH_EMBEDDED_ICONS_H "${TODOBENCH_GENERATED_DIR}/app/todobench_embedded_icons.h")
file(GLOB TODOBENCH_LUCIDE_SVGS CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/native/resources/icons/lucide/*.svg"
)
add_custom_command(
    OUTPUT "${TODOBENCH_EMBEDDED_WORKFLOWS_H}" "${TODOBENCH_EMBEDDED_ICONS_H}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/embed-resources.py"
            --workflows "${CMAKE_SOURCE_DIR}/native/resources/workflows.json"
            --icons-dir "${CMAKE_SOURCE_DIR}/native/resources/icons/lucide"
            --app-icon "${CMAKE_SOURCE_DIR}/packaging/linux/todobench.svg"
            --out-workflows-header "${TODOBENCH_EMBEDDED_WORKFLOWS_H}"
            --out-icons-header "${TODOBENCH_EMBEDDED_ICONS_H}"
    DEPENDS "${CMAKE_SOURCE_DIR}/scripts/embed-resources.py"
            "${CMAKE_SOURCE_DIR}/native/resources/workflows.json"
            "${CMAKE_SOURCE_DIR}/packaging/linux/todobench.svg"
            ${TODOBENCH_LUCIDE_SVGS}
    COMMENT "Generating embedded workflow and SVG icon headers"
    VERBATIM
)
add_custom_target(todobench_embedded_resources_gen
    DEPENDS "${TODOBENCH_EMBEDDED_WORKFLOWS_H}" "${TODOBENCH_EMBEDDED_ICONS_H}"
)
add_library(todobench_embedded_resources INTERFACE)
add_dependencies(todobench_embedded_resources todobench_embedded_resources_gen)
target_include_directories(todobench_embedded_resources INTERFACE "${TODOBENCH_GENERATED_DIR}")

add_library(todobench_core
    native/src/domain/model.cpp
    native/src/domain/time_types.cpp
    native/src/domain/timezone.cpp
    native/src/domain/markdown_doc_model.cpp
    native/src/domain/markdown_commands.cpp
    native/src/domain/markdown_diff.cpp
    native/src/domain/markdown_validation.cpp
    native/src/domain/filter.cpp
    native/src/domain/filter_session.cpp
    native/src/domain/project_filter_labels.cpp
    native/src/domain/task_sort.cpp
    native/src/domain/formatting_rules.cpp
    native/src/domain/keyboard_bindings.cpp
    native/src/domain/reminders.cpp
    native/src/domain/reminder_scheduler.cpp
    native/src/domain/recurrence.cpp
    native/src/storage/front_matter_codec.cpp
    native/src/storage/ini_settings.cpp
    native/src/storage/workspace_scanner.cpp
    native/src/storage/workspace_store.cpp
    native/src/app/startup_diagnostics.cpp
    native/src/app/workspace_controller.cpp
    native/src/storage/command_transaction.cpp
    native/src/storage/directory_names.cpp
    native/src/storage/markdown_links.cpp
    native/src/storage/tutorial_workspace.cpp
    native/src/storage/workspace_creation.cpp
    native/src/storage/sample_workspaces.cpp
    native/src/storage/settings_codec.cpp
    native/src/storage/mdbase_bridge_client.cpp
    native/src/storage/mdbase_transfer.cpp
    native/src/storage/mdbase_export.cpp
    native/src/storage/mdbase_import.cpp
    native/src/storage/mdbase_markdown.cpp
    native/src/storage/mdbase_graph.cpp
    native/src/storage/conflict_copy.cpp
    native/src/storage/schedule_validation.cpp
    native/src/storage/history_store.cpp
    native/src/storage/archive_safety.cpp
    native/src/storage/workspace_archive.cpp
    native/src/storage/recovery_journal.cpp
    native/src/storage/trash_store.cpp
    native/src/storage/external_reconciler.cpp
    native/src/storage/workspace_monitor.cpp
    native/src/storage/attachment_store.cpp
    native/src/storage/workspace_lock.cpp
    native/src/storage/login_item.cpp
    native/src/storage/machine_state.cpp
)

# Rust bridge: compiled staticlib + C header under native/mdbase_bridge.
# The bridge is built via Cargo (pinned 1.94.0, locked Cargo.lock) and linked
# into the native process. No CLI/server/runtime is started.
set(TODOBENCH_MDBASE_BRIDGE_MANIFEST "${CMAKE_SOURCE_DIR}/native/mdbase_bridge/Cargo.toml")
set(TODOBENCH_MDBASE_BRIDGE_INCLUDE_DIR "${CMAKE_SOURCE_DIR}/native/mdbase_bridge/include")
find_program(CARGO_EXECUTABLE cargo)
if(CARGO_EXECUTABLE)
    file(GLOB_RECURSE TODOBENCH_MDBASE_BRIDGE_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_SOURCE_DIR}/native/mdbase_bridge/src/*.rs"
        "${CMAKE_SOURCE_DIR}/native/mdbase_bridge/vendor/mdbase-rs/*.toml"
        "${CMAKE_SOURCE_DIR}/native/mdbase_bridge/vendor/mdbase-rs/src/*.rs"
        "${CMAKE_SOURCE_DIR}/native/mdbase_bridge/vendor/mdbase-rs/src/**/*.rs"
    )
    if(CMAKE_BUILD_TYPE STREQUAL "Release")
        set(TODOBENCH_MDBASE_BRIDGE_PROFILE release)
        set(TODOBENCH_MDBASE_BRIDGE_CARGO_ARGS --locked --release)
    else()
        set(TODOBENCH_MDBASE_BRIDGE_PROFILE debug)
        set(TODOBENCH_MDBASE_BRIDGE_CARGO_ARGS --locked)
    endif()
    if(WIN32)
        set(TODOBENCH_MDBASE_BRIDGE_LIB "${CMAKE_BINARY_DIR}/mdbase_bridge_target/${TODOBENCH_MDBASE_BRIDGE_PROFILE}/todobench_mdbase_bridge.lib")
    else()
        set(TODOBENCH_MDBASE_BRIDGE_LIB "${CMAKE_BINARY_DIR}/mdbase_bridge_target/${TODOBENCH_MDBASE_BRIDGE_PROFILE}/libtodobench_mdbase_bridge.a")
    endif()
    add_custom_command(
        OUTPUT "${TODOBENCH_MDBASE_BRIDGE_LIB}"
        COMMAND "${CMAKE_COMMAND}" -E env
                "CARGO_TARGET_DIR=${CMAKE_BINARY_DIR}/mdbase_bridge_target"
                "${CARGO_EXECUTABLE}" +1.94.0 build --manifest-path "${TODOBENCH_MDBASE_BRIDGE_MANIFEST}" ${TODOBENCH_MDBASE_BRIDGE_CARGO_ARGS}
        DEPENDS "${TODOBENCH_MDBASE_BRIDGE_MANIFEST}"
                "${CMAKE_SOURCE_DIR}/native/mdbase_bridge/src/lib.rs"
                "${CMAKE_SOURCE_DIR}/native/mdbase_bridge/Cargo.lock"
                "${CMAKE_SOURCE_DIR}/native/mdbase_bridge/rust-toolchain.toml"
                "${CMAKE_SOURCE_DIR}/native/mdbase_bridge/include/todobench_mdbase_bridge.h"
                ${TODOBENCH_MDBASE_BRIDGE_SOURCES}
        COMMENT "Building todobench-mdbase-bridge (${TODOBENCH_MDBASE_BRIDGE_PROFILE}, locked)"
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}/native/mdbase_bridge"
        VERBATIM
    )
    add_custom_target(todobench_mdbase_bridge_build ALL DEPENDS "${TODOBENCH_MDBASE_BRIDGE_LIB}")
    add_library(todobench_mdbase_bridge STATIC IMPORTED GLOBAL)
    set_target_properties(todobench_mdbase_bridge PROPERTIES
        IMPORTED_LOCATION "${TODOBENCH_MDBASE_BRIDGE_LIB}"
        INTERFACE_INCLUDE_DIRECTORIES "${TODOBENCH_MDBASE_BRIDGE_INCLUDE_DIR}"
    )
    add_dependencies(todobench_mdbase_bridge todobench_mdbase_bridge_build)
    # Native libraries required by Rust's staticlib output.
    if(UNIX AND NOT APPLE)
        set_property(TARGET todobench_mdbase_bridge PROPERTY INTERFACE_LINK_LIBRARIES Threads::Threads dl m)
    elseif(APPLE)
        set_property(TARGET todobench_mdbase_bridge PROPERTY INTERFACE_LINK_LIBRARIES
            Threads::Threads "-framework CoreServices")
    elseif(WIN32)
        set_property(TARGET todobench_mdbase_bridge PROPERTY INTERFACE_LINK_LIBRARIES
            advapi32 bcrypt crypt32 ntdll userenv ws2_32)
    endif()
else()
    message(FATAL_ERROR "cargo not found: Rust 1.94.0 is required to build the bundled mdbase bridge")
endif()

target_include_directories(todobench_core PUBLIC native/src)
target_link_libraries(todobench_core PUBLIC
    Nuski::core
    yaml-cpp::yaml-cpp
    LibArchive::LibArchive
    ${TODOBENCH_LIBARCHIVE_EXTRA_LIBS}
    todobench_mdbase_bridge
    todobench_embedded_resources
)
target_compile_features(todobench_core PUBLIC cxx_std_20)
target_compile_definitions(todobench_core PUBLIC TODOBENCH_VERSION="${PROJECT_VERSION}")
if(TARGET libcmark-gfm AND TARGET libcmark-gfm-extensions)
    target_compile_definitions(todobench_core PRIVATE TODOBENCH_HAS_CMARK=1)
    target_link_libraries(todobench_core PRIVATE libcmark-gfm libcmark-gfm-extensions)
elseif(CMARK_INCLUDE_DIR AND CMARK_LIBRARY AND CMARK_EXTENSIONS_LIBRARY)
    target_compile_definitions(todobench_core PRIVATE TODOBENCH_HAS_CMARK=1)
    target_include_directories(todobench_core PRIVATE ${CMARK_INCLUDE_DIR})
    target_link_libraries(todobench_core PRIVATE ${CMARK_LIBRARY} ${CMARK_EXTENSIONS_LIBRARY})
else()
    message(STATUS "cmark-gfm not found: Markdown parsing uses built-in GFM document model")
endif()

target_compile_options(todobench_core PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall;-Wextra;-Wpedantic>
    $<$<CXX_COMPILER_ID:MSVC>:/W4>
)

add_library(todobench_icons
    native/src/app/icons.cpp
)
target_include_directories(todobench_icons PUBLIC native/src)
target_link_libraries(todobench_icons PUBLIC
    Nuski::ui
    todobench_embedded_resources
)
target_compile_features(todobench_icons PUBLIC cxx_std_20)

add_library(todobench_theme
    native/src/app/theme.cpp
    native/src/app/color_picker.cpp
    native/src/app/theme_editor.cpp
)
target_link_libraries(todobench_theme PUBLIC
    todobench_core
    todobench_icons
    Nuski::ui
)

add_library(todobench_task_presentation
    native/src/app/task_presentation.cpp
)
target_link_libraries(todobench_task_presentation PUBLIC
    todobench_core
    todobench_icons
    Nuski::ui
)

add_library(todobench_markdown
    native/src/app/markdown_editor.cpp
    native/src/app/markdown_visual_view.cpp
    native/src/app/markdown_history_view.cpp
)
target_link_libraries(todobench_markdown PUBLIC
    todobench_core
    todobench_icons
    Nuski::ui
    Nuski::desktop
)

add_library(todobench_notifications
    native/src/app/desktop_notifications.cpp
)
target_include_directories(todobench_notifications PUBLIC native/src)
target_link_libraries(todobench_notifications PUBLIC
    Nuski::desktop
)
target_compile_features(todobench_notifications PUBLIC cxx_std_20)

add_library(todobench_ui_app
    native/src/app/main_window.cpp
    native/src/app/main_window_workflows.cpp
    native/src/app/main_window_context.cpp
    native/src/app/onboarding_wizard.cpp
    native/src/app/mdbase_transfer_wizard.cpp
    native/src/app/calendar_picker.cpp
    native/src/app/task_schedule_editor.cpp
    native/src/app/settings_dialog.cpp
    native/src/app/instance_guard.cpp
)
target_link_libraries(todobench_ui_app PUBLIC
    todobench_core
    todobench_icons
    todobench_theme
    todobench_task_presentation
    todobench_markdown
    todobench_notifications
    Nuski::ui
    Nuski::window
    Nuski::gpu
    Nuski::desktop
)

foreach(ui_lib IN ITEMS
    todobench_icons
    todobench_theme
    todobench_task_presentation
    todobench_markdown
    todobench_notifications
    todobench_ui_app
)
    target_compile_options(${ui_lib} PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall;-Wextra;-Wpedantic>
        $<$<CXX_COMPILER_ID:MSVC>:/W4>
    )
endforeach()

add_executable(TodoBench
    native/src/app/main.cpp
)
target_link_libraries(TodoBench PRIVATE todobench_ui_app)
target_compile_options(TodoBench PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall;-Wextra;-Wpedantic>
    $<$<CXX_COMPILER_ID:MSVC>:/W4>
)
set_target_properties(TodoBench PROPERTIES
    WIN32_EXECUTABLE TRUE
    MACOSX_BUNDLE TRUE
    OUTPUT_NAME TodoBench
)
if(MSVC)
    target_link_options(TodoBench PRIVATE /ENTRY:mainCRTStartup)
endif()

include(CTest)
if(TODOBENCH_BUILD_TESTS)
    find_program(NPM_EXECUTABLE npm REQUIRED)
    set(TODOBENCH_MDBASE_ORACLE_ROOT "${CMAKE_SOURCE_DIR}/native/mdbase_oracle/ts")
    file(GLOB_RECURSE TODOBENCH_MDBASE_ORACLE_SOURCES CONFIGURE_DEPENDS
        "${TODOBENCH_MDBASE_ORACLE_ROOT}/src/*.ts"
        "${TODOBENCH_MDBASE_ORACLE_ROOT}/scripts/*.mjs"
    )
    add_custom_command(
        OUTPUT "${TODOBENCH_MDBASE_ORACLE_ROOT}/dist/index.js"
        COMMAND "${NPM_EXECUTABLE}" ci --ignore-scripts
        COMMAND "${NPM_EXECUTABLE}" run build
        WORKING_DIRECTORY "${TODOBENCH_MDBASE_ORACLE_ROOT}"
        DEPENDS "${TODOBENCH_MDBASE_ORACLE_ROOT}/package.json"
                "${TODOBENCH_MDBASE_ORACLE_ROOT}/package-lock.json"
                "${TODOBENCH_MDBASE_ORACLE_ROOT}/tsconfig.json"
                ${TODOBENCH_MDBASE_ORACLE_SOURCES}
        COMMENT "Building pinned TypeScript mdbase interoperability oracle"
        VERBATIM
    )
    add_custom_target(mdbase_oracle_build ALL
        DEPENDS "${TODOBENCH_MDBASE_ORACLE_ROOT}/dist/index.js")
    enable_testing()

    function(todobench_add_core_test test_name test_source)
        add_executable(${test_name} ${test_source})
        target_link_libraries(${test_name} PRIVATE todobench_core)
        target_compile_features(${test_name} PRIVATE cxx_std_20)
        target_compile_options(${test_name} PRIVATE
            $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall;-Wextra;-Wpedantic>
            $<$<CXX_COMPILER_ID:MSVC>:/W4>
        )
        add_test(NAME ${test_name} COMMAND ${test_name})
        set_tests_properties(${test_name} PROPERTIES TIMEOUT 120)
    endfunction()

    todobench_add_core_test(test_timezone_unit native/tests/test_timezone_unit.cpp)
    todobench_add_core_test(test_markdown_model_unit native/tests/test_markdown_model_unit.cpp)
    todobench_add_core_test(test_infra_unit native/tests/test_infra_unit.cpp)
    todobench_add_core_test(test_front_matter native/tests/test_front_matter.cpp)
    todobench_add_core_test(test_project_filter_labels native/tests/test_project_filter_labels.cpp)
    todobench_add_core_test(test_domain native/tests/test_domain.cpp)
    todobench_add_core_test(test_reliable_storage native/tests/test_reliable_storage.cpp)
    todobench_add_core_test(test_command_history native/tests/test_command_history.cpp)
    todobench_add_core_test(test_task_commands native/tests/test_task_commands.cpp)
    todobench_add_core_test(test_views native/tests/test_views.cpp)
    todobench_add_core_test(test_archive native/tests/test_archive.cpp)
    todobench_add_core_test(test_sample_workspaces native/tests/test_sample_workspaces.cpp)
    todobench_add_core_test(test_tutorial_workspace native/tests/test_tutorial_workspace.cpp)
    todobench_add_core_test(test_workspace_scanner native/tests/test_workspace_scanner.cpp)
    todobench_add_core_test(test_mdbase_bridge native/tests/test_mdbase_bridge.cpp)
    todobench_add_core_test(test_mdbase_export native/tests/test_mdbase_export.cpp)
    todobench_add_core_test(test_mdbase_transfer native/tests/test_mdbase_transfer.cpp)
    todobench_add_core_test(test_mdbase_matrix native/tests/test_mdbase_matrix.cpp)

    add_executable(interop_driver native/tests/interop_driver.cpp)
    target_link_libraries(interop_driver PRIVATE todobench_core)
    target_compile_features(interop_driver PRIVATE cxx_std_20)
    add_test(NAME reference_interop
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/reference-interop.py $<TARGET_FILE:interop_driver>)
    set_tests_properties(reference_interop PROPERTIES TIMEOUT 120)

    add_executable(mdbase_transfer_driver native/tests/mdbase_transfer_driver.cpp)
    target_link_libraries(mdbase_transfer_driver PRIVATE todobench_core)
    target_compile_features(mdbase_transfer_driver PRIVATE cxx_std_20)
    # Oracle verification: independent TS implementation (pinned 885c4f) exercises same fixtures.
    # Must not be silently skipped if oracle is missing.
    add_test(NAME mdbase_oracle_interop
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/mdbase-oracle-verify.py
                --oracle-root ${CMAKE_SOURCE_DIR}/native/mdbase_oracle/ts
                --minimal-fixture ${CMAKE_SOURCE_DIR}/native/tests/fixtures/mdbase-v03-minimal
                --invalid-fixture ${CMAKE_SOURCE_DIR}/native/tests/fixtures/mdbase-v03-invalid
                --transfer-driver $<TARGET_FILE:mdbase_transfer_driver>
    )
    set_tests_properties(mdbase_oracle_interop PROPERTIES TIMEOUT 90)

    add_test(NAME test_startup
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/test-startup.py $<TARGET_FILE:TodoBench>)
    set_tests_properties(test_startup PROPERTIES TIMEOUT 120)

    function(todobench_add_ui_test test_name test_source)
        add_executable(${test_name} ${test_source})
        target_link_libraries(${test_name} PRIVATE todobench_ui_app Nuski::agent)
        target_compile_features(${test_name} PRIVATE cxx_std_20)
        target_compile_options(${test_name} PRIVATE
            $<$<CXX_COMPILER_ID:GNU,Clang>:-Wall;-Wextra;-Wpedantic>
            $<$<CXX_COMPILER_ID:MSVC>:/W4>
        )
        add_test(NAME ${test_name} COMMAND ${test_name})
        set_tests_properties(${test_name} PROPERTIES TIMEOUT 120)
    endfunction()

    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        find_program(DBUS_RUN_SESSION_EXECUTABLE dbus-run-session REQUIRED)
        add_executable(test_desktop_notifications native/tests/test_desktop_notifications.cpp)
        target_link_libraries(test_desktop_notifications PRIVATE todobench_notifications todobench_core)
        target_compile_features(test_desktop_notifications PRIVATE cxx_std_20)
        add_test(NAME test_desktop_notifications
            COMMAND ${DBUS_RUN_SESSION_EXECUTABLE} -- $<TARGET_FILE:test_desktop_notifications>)
        set_tests_properties(test_desktop_notifications PROPERTIES TIMEOUT 60)
    endif()

    todobench_add_ui_test(test_interoperability native/tests/test_interoperability.cpp)
    todobench_add_ui_test(test_editor_attachment native/tests/test_editor_attachment.cpp)
    todobench_add_ui_test(test_theme native/tests/test_theme.cpp)
    todobench_add_ui_test(test_onboarding native/tests/test_onboarding.cpp)
    todobench_add_ui_test(test_task_schedule_editor native/tests/test_task_schedule_editor.cpp)
    todobench_add_ui_test(test_task_presentation native/tests/test_task_presentation.cpp)
    todobench_add_ui_test(test_mdbase_wizard native/tests/test_mdbase_wizard.cpp)
    todobench_add_ui_test(test_main_window native/tests/test_main_window.cpp)
    set_tests_properties(test_main_window PROPERTIES TIMEOUT 300)
endif()

include(GNUInstallDirs)
install(TARGETS TodoBench
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    BUNDLE DESTINATION .
)

if(WIN32)
    configure_file(packaging/windows/todobench.rc.in ${CMAKE_CURRENT_BINARY_DIR}/todobench.rc @ONLY)
    target_sources(TodoBench PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/todobench.rc)
elseif(APPLE)
    target_sources(TodoBench PRIVATE packaging/icons/todobench.icns)
    set_source_files_properties(packaging/icons/todobench.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    set_target_properties(TodoBench PROPERTIES INSTALL_RPATH "@executable_path/../Frameworks"
        MACOSX_BUNDLE_ICON_FILE todobench.icns
        MACOSX_BUNDLE_GUI_IDENTIFIER com.todobench.TodoBench
        MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
        MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION})
endif()
install(DIRECTORY docs/ DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/TodoBench OPTIONAL)
install(FILES LICENSE README.md packaging/THIRD_PARTY_NOTICES.md
    DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/TodoBench)
install(FILES packaging/linux/todobench.desktop
    DESTINATION ${CMAKE_INSTALL_DATADIR}/applications RENAME com.todobench.TodoBench.desktop)
install(FILES packaging/linux/todobench.svg
    DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
install(FILES packaging/linux/com.todobench.TodoBench.metainfo.xml
    DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo RENAME com.todobench.TodoBench.appdata.xml)
install(DIRECTORY native/resources/icons/lucide/ DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/TodoBench/lucide)
install(DIRECTORY packaging/licenses/ DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/TodoBench/licenses)

# Let CMake merge the application manifest through its native manifest tool.
if(MSVC)
    get_property(native_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    foreach(native_target IN LISTS native_targets)
        get_target_property(native_type ${native_target} TYPE)
        if(native_type STREQUAL "EXECUTABLE")
            target_sources(${native_target} PRIVATE packaging/windows/long-paths.manifest)
        endif()
    endforeach()
endif()
