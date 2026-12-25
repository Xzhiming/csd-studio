cmake_minimum_required(VERSION 3.21)
project(CSDStudio VERSION 1.8.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 17)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
endif()

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Source files contain UTF-8 Chinese literals; MSVC needs /utf-8 to read them.
if(MSVC)
    # Debug info goes into the .obj files (/Z7) instead of a shared vc143.pdb.
    # This removes C1041 entirely: no two CL.EXE ever compete for one PDB,
    # and a stale/locked PDB can never block an incremental build again.
    set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT Embedded)
    foreach(_cfg DEBUG RELWITHDEBINFO)
        string(REPLACE "/Zi" "/Z7" CMAKE_CXX_FLAGS_${_cfg} "${CMAKE_CXX_FLAGS_${_cfg}}")
        string(REPLACE "/Zi" "/Z7" CMAKE_C_FLAGS_${_cfg} "${CMAKE_C_FLAGS_${_cfg}}")
    endforeach()
    add_compile_options(/utf-8)
    add_compile_definitions(NOMINMAX _CRT_SECURE_NO_WARNINGS)
endif()

# Shared warning setup: GCC/Clang flags do not exist on MSVC.
function(csdstudio_enable_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive-)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra)
    endif()
endfunction()

# Auto-detect Homebrew Qt 6 on Apple Silicon / Intel macOS if CMAKE_PREFIX_PATH is not set
if(APPLE AND NOT CMAKE_PREFIX_PATH)
    if(EXISTS "/opt/homebrew/opt/qt")
        list(APPEND CMAKE_PREFIX_PATH "/opt/homebrew/opt/qt")
    elseif(EXISTS "/usr/local/opt/qt")
        list(APPEND CMAKE_PREFIX_PATH "/usr/local/opt/qt")
    endif()
endif()

# 1. Stage 1 native CSD -> CSB serializer & linter.
# The editor links the cocos2d-x 3.3 backend IN-PROCESS (default export format,
# usable by quick-cocos2d-x 3.3). It ALSO builds the 3.10 backend as a separate
# helper executable so the user can switch export format at runtime.
#
# The two flatbuffers schemas declare identically-named C++ types in namespace
# flatbuffers (CSParseBinary, WidgetOptions, ...) with the SAME include guard,
# so they cannot be linked into one binary. Keeping the 3.10 serializer in a
# helper process gives a zero-conflict runtime switch: GUI calls the in-process
# 3.3 serializer, or launches the helper for 3.10. Lint/JSON paths are schema
# independent and always use the in-process 3.3 code.
#
# Legacy cache var CSD_CSB_BACKEND is kept for compatibility with old scripts
# but no longer changes what the GUI links (3.3 is always in-process).
set(CSD_CSB_BACKEND "33" CACHE STRING "Legacy backend hint (GUI always uses 3.3 in-process)")
set_property(CACHE CSD_CSB_BACKEND PROPERTY STRINGS "33" "3.10")

# In-process 3.3 backend: supplies csd2csb_lib (ALIAS) + csd2csb/*.h bridge headers.
add_subdirectory(csd2csb33)

# Out-of-process 3.10 helper: distinct target/output names so both backends can
# coexist in this build tree. The GUI locates it next to the app executable.
set(CSD2CSB_LIB_TARGET csd2csb310_lib)
set(CSD2CSB_EXE_TARGET csd2csb310_helper)
set(CSD2CSB_OUTPUT_NAME csd2csb310_helper)
add_subdirectory(csd2csb)

# 2. Pure C++17 Core Library (byte-exact XML patcher + pure SceneNode model + UndoStack)
add_library(csdstudio_core STATIC
    src/core/xml/AttributeCodec.cpp
    src/core/xml/XmlDocument.cpp
    src/core/command/UndoStack.cpp
    src/core/command/TurnManager.cpp
    src/core/scene/SceneModel.cpp
    src/core/scene/SceneModelInternal.h
    src/core/scene/SceneModelAnimation.cpp
    src/core/scene/NodePropertySchema.cpp
    src/core/scene/CsdTemplates.cpp
    src/core/workspace/WorkspacePaths.cpp
    src/core/workspace/PathUtils.h
)

target_include_directories(csdstudio_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

csdstudio_enable_warnings(csdstudio_core)

# 3. Qt 6 Native Desktop Workbench (CSDStudio)
find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Network)
find_package(ZLIB REQUIRED) # particle .plist textureImageData is gzip-compressed

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

add_executable(CSDStudio
    src/app/main.cpp
    src/app/SmokeRunner.h
    src/app/SmokeRunner.cpp
    src/app/HeadlessCli.h
    src/app/HeadlessCli.cpp
    src/app/EditorDocument.h
    src/app/EditorDocument.cpp
    src/app/document/DocumentViewState.h
    src/app/document/DocumentViewState.cpp
    src/app/CsdFileType.h
    src/app/CsdFileType.cpp
    src/app/CsbExport.h
    src/app/CsbExport.cpp
    src/app/DragDrop.h
    src/app/PathUtils.h
    src/app/PlatformText.h
    src/app/ResourceAudit.h
    src/app/ResourceAudit.cpp
    src/app/ProjectSettings.h
    src/app/ProjectSettings.cpp
    src/app/Theme.h
    src/app/WidgetTypes.h
    src/app/MainWindow.h
    src/app/MainWindow.cpp
    src/app/MainWindowNodes.cpp
    src/app/MainWindowResources.cpp
    src/app/MainWindowProject.cpp
    src/app/MainWindowExport.cpp
    src/app/workspace/WorkspaceController.h
    src/app/controllers/DocumentEditController.cpp
    src/app/services/NodeEditService.h
    src/app/services/NodeEditService.cpp
    src/app/services/AnimationEditService.h
    src/app/services/AnimationEditService.cpp
    src/app/workspace/WorkspaceController.cpp
    src/app/viewport/SceneViewport.h
    src/app/viewport/SceneViewport.cpp
    src/app/viewport/SceneViewportSupport.h
    src/app/viewport/SceneViewportSupport.cpp
    src/app/viewport/SceneViewportCamera.cpp
    src/app/viewport/SceneViewportRender.cpp
    src/app/viewport/SceneViewportCapture.cpp
    src/app/viewport/SceneViewportInput.cpp
    src/app/viewport/SceneViewportAlign.cpp
    src/app/panels/HierarchyPanel.h
    src/app/panels/HierarchyPanel.cpp
    src/app/panels/WidgetBoxPanel.h
    src/app/panels/WidgetBoxPanel.cpp
    src/app/panels/ResourcePanel.h
    src/app/panels/ResourcePanel.cpp
    src/app/panels/ResourcePanelSupport.h
    src/app/panels/ResourcePanelSearch.cpp
    src/app/panels/ResourcePanelPreview.cpp
    src/app/panels/ResourcePanelFiles.cpp
    src/app/panels/ResourceTreeModel.h
    src/app/panels/InspectorPanel.h
    src/app/panels/InspectorPanelSupport.h
    src/app/panels/InspectorPanel.cpp
    src/app/panels/InspectorPanelSections.cpp
    src/app/panels/InspectorPanelWidgetSections.cpp
    src/app/panels/OutputPanel.h
    src/app/panels/OutputPanel.cpp
    src/app/panels/TimelinePanel.h
    src/app/panels/TimelinePanel.cpp
    src/app/panels/TimelinePanelSupport.h
    src/app/panels/TimelinePanelPlayback.cpp
    src/app/panels/TimelinePanelKeys.cpp
    src/app/panels/TimelinePanelClips.cpp
    src/app/panels/TimelineTrackView.h
    src/app/panels/TimelineTrackViewSupport.h
    src/app/panels/TimelineTrackView.cpp
    src/app/panels/TimelineTrackViewPaint.cpp
    src/app/panels/TimelineTrackViewInput.cpp
    src/app/agent/AgentTypes.h
    src/app/agent/AgentTypes.cpp
    src/app/agent/AgentHost.h
    src/app/agent/ToolRegistry.h
    src/app/agent/ToolRegistry.cpp
    src/app/agent/McpHttpServer.h
    src/app/agent/McpHttpServer.cpp
    src/app/agent/AgentBridge.h
    src/app/agent/AgentBridge.cpp
    src/app/agent/AgentAuditLog.h
    src/app/agent/AgentBridgeSupport.h
    src/app/agent/AgentBridgeSupport.cpp
    src/app/agent/AgentBridgeIdentity.cpp
    src/app/agent/AgentBridgeJson.cpp
    src/app/agent/AgentBridgeTurn.cpp
    src/app/agent/AgentTools.h
    src/app/agent/AgentTools.cpp
    src/app/agent/AgentToolsInternal.h
    src/app/agent/AgentToolSupport.h
    src/app/agent/AgentToolSupport.cpp
    src/app/agent/AgentToolsRead.cpp
    src/app/agent/AgentCaptureGrid.h
    src/app/agent/AgentCaptureGrid.cpp
    src/app/agent/AgentToolsTransform.cpp
    src/app/agent/AgentToolsStructure.cpp
    src/app/agent/AgentToolsSelection.cpp
    src/app/agent/AgentToolsAppearance.cpp
    src/app/agent/AgentToolsResource.cpp
    src/app/agent/AgentToolsAtlas.cpp
    src/app/agent/AgentNodePatch.h
    src/app/agent/AgentNodePatch.cpp
    src/app/agent/AgentToolsPatch.cpp

    src/app/agent/AgentToolsTimeline.cpp


    src/app/agent/AgentToolsDocument.cpp
    src/app/agent/AgentToolsTurn.cpp
    src/app/agent/AgentSkills.h
    src/app/agent/AgentSkills.cpp
    src/app/agent/AgentSkillsDialog.h
    src/app/agent/AgentSkillsDialog.cpp
    src/app/agent/AgentActivity.h
    src/app/agent/AgentActivity.cpp
    src/app/agent/LiveContext.h
    src/app/agent/LiveContext.cpp
    src/app/agent/AgentStreamParser.h
    src/app/agent/AgentStreamParser.cpp
    src/app/agent/AgentLauncher.h
    src/app/agent/AgentLauncher.cpp
    src/app/agent/AgentEnvCheck.h
    src/app/agent/AgentEnvCheck.cpp
    src/app/agent/AgentPromptImages.h
    src/app/agent/AgentPromptImages.cpp
    src/app/agent/AgentSessionRetention.h
    src/app/agent/AgentSessionRetention.cpp
    src/app/agent/AgentTranscriptStore.h
    src/app/agent/AgentTranscriptStore.cpp
    src/app/agent/AgentSessionExport.h
    src/app/agent/AgentSessionExport.cpp
    src/app/agent/AgentPathResolution.h
    src/app/agent/AgentPathResolution.cpp
    src/app/agent/AgentCostBudget.h
    src/app/agent/AgentCostBudget.cpp
    src/app/agent/AgentUsageStats.h
    src/app/agent/AgentUsageStats.cpp
    src/app/agent/AgentToolStats.h
    src/app/agent/AgentToolStats.cpp
    src/app/agent/AgentHistoryDialog.h
    src/app/agent/AgentHistoryDialog.cpp
    src/app/agent/BuiltinAgent.h
    src/app/agent/BuiltinAgent.cpp
    src/app/agent/AgentKeyStore.h
    src/app/agent/AgentKeyStore.cpp
    src/app/agent/AgentScreenshotAnnotator.h
    src/app/agent/AgentScreenshotAnnotator.cpp
    src/app/agent/AgentSessionDialog.h
    src/app/agent/AgentSessionDialog.cpp
    src/app/agent/AgentSessionDialogSupport.h
    src/app/agent/AgentSessionDialogSupport.cpp
    src/app/agent/AgentSessionDialogComposer.cpp
    src/app/agent/AgentSessionDialogHistory.cpp
    src/app/agent/AgentSessionDialogUsage.cpp
    src/app/agent/AgentSessionDialogReview.cpp
    src/app/agent/AgentSessionDialogActivity.cpp
    src/app/agent/AgentConversationView.h
    src/app/agent/AgentConversationView.cpp
    src/app/agent/ImageDiff.h
    src/app/agent/ImageDiff.cpp
    src/app/agent/MainWindowAgentHost.h
    src/app/agent/MainWindowAgentHost.cpp
    src/app/ImageViewerDialog.h
    src/app/ImageViewerDialog.cpp
    src/app/EasingDialog.h
    src/app/EasingDialog.cpp
    src/app/Scale9EditorDialog.h
    src/app/Scale9EditorDialog.cpp
    src/app/atlas/SpriteSheetDocument.h
    src/app/atlas/SpriteSheetDocument.cpp
    src/app/atlas/AtlasPacker.h
    src/app/atlas/AtlasPacker.cpp
    src/app/atlas/AtlasImage.h
    src/app/atlas/AtlasImage.cpp
    src/app/atlas/AtlasExporter.h
    src/app/atlas/AtlasExporter.cpp
    src/app/atlas/AtlasSourceIndex.h
    src/app/atlas/AtlasSourceIndex.cpp
    src/app/atlas/AtlasBatch.h
    src/app/atlas/AtlasBatch.cpp
    src/app/atlas/AtlasAuthoring.h
    src/app/atlas/AtlasAuthoring.cpp
    src/app/atlas/AtlasSuggestion.h
    src/app/atlas/AtlasSuggestion.cpp
    src/app/atlas/AtlasPreviewWidget.h
    src/app/atlas/AtlasPreviewWidget.cpp
    src/app/atlas/SpriteSheetEditorDialog.h
    src/app/atlas/SpriteSheetEditorDialog.cpp
    src/app/atlas/PlistFramePickerDialog.h
    src/app/atlas/PlistFramePickerDialog.cpp
    src/renderer/PlistAtlas.h
    src/renderer/PlistAtlas.cpp
    src/renderer/AssetCache.h
    src/renderer/AssetCache.cpp
    src/renderer/ParticleSystem.h
    src/renderer/ParticleSystem.cpp
    src/renderer/SpineSystem.h
    src/renderer/SpineSystem.cpp
)

target_include_directories(CSDStudio PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_link_libraries(CSDStudio PRIVATE
    csdstudio_core
    csd2csb_lib
    Qt6::Core
    Qt6::Gui
    Qt6::Widgets
    Qt6::Network
    ZLIB::ZLIB
)

if(APPLE)
    # AgentKeyStore keeps the built-in agent's API key in the Keychain;
    # AgentScreenshotMac checks Screen Recording permission and configures the
    # full-screen capture overlay NSWindow level and Space behavior.
    target_sources(CSDStudio PRIVATE
        src/app/agent/AgentScreenshotMac.h
        src/app/agent/AgentScreenshotMac.mm
    )
    target_link_libraries(CSDStudio PRIVATE
        "-framework Security"
        "-framework CoreGraphics"
        "-framework AppKit"
    )
endif()

if(UNIX AND NOT APPLE)
    # Linux key storage is optional: libsecret (Secret Service) is used when
    # present at configure time, and without it AgentKeyStore::isAvailable()
    # stays false so the panel keeps "记住密钥" disabled — never a plaintext
    # fallback. Configure with -DCSDSTUDIO_DISABLE_LIBSECRET=ON to force off.
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND AND NOT CSDSTUDIO_DISABLE_LIBSECRET)
        pkg_check_modules(LIBSECRET QUIET libsecret-1)
    endif()
    if(LIBSECRET_FOUND)
        target_compile_definitions(CSDStudio PRIVATE CSDSTUDIO_HAVE_LIBSECRET)
        target_include_directories(CSDStudio SYSTEM PRIVATE ${LIBSECRET_INCLUDE_DIRS})
        target_link_libraries(CSDStudio PRIVATE ${LIBSECRET_LIBRARIES})
        message(STATUS "Agent key storage: libsecret-1 found (Secret Service)")
    else()
        message(STATUS "Agent key storage: libsecret-1 not found; disabled")
    endif()
endif()

csdstudio_enable_warnings(CSDStudio)

target_compile_definitions(CSDStudio PRIVATE
    CSDSTUDIO_APP_VERSION="${PROJECT_VERSION}"
)

# Application icon: embedded as a Qt resource so the window/taskbar icon works on
# Windows and Linux (macOS uses the .icns in the .app bundle).
target_sources(CSDStudio PRIVATE packaging/appicon.qrc)

# Built-in agent skills ship next to the executable so a deployed build does not
# depend on the source tree. In development the loader also falls back to
# packaging/agent/skills, but the copy keeps the packaged layout identical.
add_custom_command(TARGET CSDStudio POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${CMAKE_CURRENT_SOURCE_DIR}/packaging/agent/skills"
            "$<TARGET_FILE_DIR:CSDStudio>/agent/skills"
    COMMENT "Copying built-in agent skills"
    VERBATIM
)

if(WIN32)
    # Version info + Explorer icon for CSDStudio.exe. The .ico is copied next to
    # the generated .rc so the resource compiler needs no absolute path.
    configure_file(packaging/CSDStudio.ico
                   "${CMAKE_CURRENT_BINARY_DIR}/CSDStudio.ico" COPYONLY)
    configure_file(packaging/CSDStudio.rc.in
                   "${CMAKE_CURRENT_BINARY_DIR}/CSDStudio.rc" @ONLY)
    target_sources(CSDStudio PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/CSDStudio.rc")

    # AgentKeyStore uses CredReadW / CredWriteW / CredDeleteW.
    target_link_libraries(CSDStudio PRIVATE advapi32)

    # GUI subsystem (no console window). Qt's entry point library provides WinMain;
    # fall back to a console build if the installed Qt does not ship it.
    foreach(_entry_target Qt6::EntryPointPrivate Qt6::EntryPoint)
        if(TARGET ${_entry_target})
            target_link_libraries(CSDStudio PRIVATE ${_entry_target})
            set_target_properties(CSDStudio PROPERTIES WIN32_EXECUTABLE TRUE)
            break()
        endif()
    endforeach()
endif()

# 4. Unit tests
enable_testing()

# Dependency rules from docs/architecture-refactor.md section 3.3.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(NAME architecture_dependencies
             COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_architecture.py)
    # The app Agent reads only packaging/agent/skills, so its prose is a manual
    # copy of the canonical Claude Skill and silently drifts. Fails on drift;
    # skips when ~/.claude/skills is absent (CI, other machines).
    add_test(NAME agent_skill_sync
             COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/packaging/agent/skills/check_sync.py)
    add_test(NAME headless_cli
             COMMAND ${Python3_EXECUTABLE}
                     ${CMAKE_CURRENT_SOURCE_DIR}/scripts/test_headless_cli.py
                     $<TARGET_FILE:CSDStudio>)
    set_tests_properties(headless_cli PROPERTIES
                         ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()
add_executable(test_csdstudio_core
    tests/test_csdstudio_core.cpp
)
target_link_libraries(test_csdstudio_core PRIVATE csdstudio_core csd2csb_lib)
add_test(NAME test_csdstudio_core COMMAND test_csdstudio_core)

add_executable(test_node_property_schema
    tests/test_node_property_schema.cpp
)
target_link_libraries(test_node_property_schema PRIVATE csdstudio_core)
add_test(NAME test_node_property_schema COMMAND test_node_property_schema)

add_executable(test_node_edit_service
    tests/test_node_edit_service.cpp
    src/app/EditorDocument.cpp
    src/app/document/DocumentViewState.cpp
    src/app/controllers/DocumentEditController.cpp
    src/app/services/NodeEditService.cpp
    src/app/services/AnimationEditService.cpp
)
target_include_directories(test_node_edit_service PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_node_edit_service PRIVATE csdstudio_core csd2csb_lib Qt6::Widgets)
add_test(NAME test_node_edit_service COMMAND test_node_edit_service)

add_executable(test_sprite_sheet_document
    tests/test_sprite_sheet_document.cpp
    src/app/atlas/SpriteSheetDocument.cpp
)
target_include_directories(test_sprite_sheet_document PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(test_sprite_sheet_document PRIVATE Qt6::Core)
add_test(NAME test_sprite_sheet_document COMMAND test_sprite_sheet_document)

add_executable(test_atlas_packer
    tests/test_atlas_packer.cpp
    src/app/atlas/AtlasPacker.cpp
)
target_include_directories(test_atlas_packer PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(test_atlas_packer PRIVATE Qt6::Core)
add_test(NAME test_atlas_packer COMMAND test_atlas_packer)

add_executable(test_atlas_exporter
    tests/test_atlas_exporter.cpp
    src/app/atlas/AtlasExporter.cpp
    src/app/atlas/AtlasImage.cpp
    src/app/atlas/AtlasPacker.cpp
    src/app/atlas/SpriteSheetDocument.cpp
    src/renderer/PlistAtlas.cpp
    src/renderer/AssetCache.cpp
    src/renderer/ParticleSystem.cpp
    src/renderer/SpineSystem.cpp
)
target_include_directories(test_atlas_exporter PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(test_atlas_exporter PRIVATE csdstudio_core Qt6::Core Qt6::Gui ZLIB::ZLIB)
add_test(NAME test_atlas_exporter COMMAND test_atlas_exporter)

add_executable(test_plist_atlas
    tests/test_plist_atlas.cpp
    src/renderer/PlistAtlas.cpp
)
target_include_directories(test_plist_atlas PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(test_plist_atlas PRIVATE Qt6::Core Qt6::Gui)
add_test(NAME test_plist_atlas COMMAND test_plist_atlas)

add_executable(test_resource_audit
    tests/test_resource_audit.cpp
    src/app/ResourceAudit.cpp
)
target_include_directories(test_resource_audit PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(test_resource_audit PRIVATE csdstudio_core Qt6::Core)
add_test(NAME test_resource_audit COMMAND test_resource_audit)

add_executable(test_csd_file_type
    tests/test_csd_file_type.cpp
    src/app/CsdFileType.cpp
)
target_include_directories(test_csd_file_type PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(test_csd_file_type PRIVATE Qt6::Core)
add_test(NAME test_csd_file_type COMMAND test_csd_file_type)

add_executable(test_resource_panel
    tests/test_resource_panel.cpp
    src/app/panels/ResourcePanel.cpp
    src/app/panels/ResourcePanelSearch.cpp
    src/app/panels/ResourcePanelPreview.cpp
    src/app/panels/ResourcePanelFiles.cpp
    src/app/CsdFileType.cpp
    src/app/ResourceAudit.cpp
    src/app/ImageViewerDialog.cpp
    src/renderer/PlistAtlas.cpp
)
target_include_directories(test_resource_panel PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(test_resource_panel PRIVATE
    csdstudio_core Qt6::Core Qt6::Gui Qt6::Widgets
)
add_test(NAME test_resource_panel COMMAND test_resource_panel)
set_tests_properties(test_resource_panel PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

add_executable(test_output_log
    tests/test_output_log.cpp
    src/app/panels/OutputPanel.cpp
)
target_include_directories(test_output_log PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_output_log PRIVATE
    csd2csb_lib Qt6::Core Qt6::Gui Qt6::Widgets
)
add_test(NAME test_output_log COMMAND test_output_log)
set_tests_properties(test_output_log PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(test_timeline_track_view
    tests/test_timeline_track_view.cpp
    src/app/panels/TimelineTrackView.cpp
    src/app/panels/TimelineTrackViewPaint.cpp
    src/app/panels/TimelineTrackViewInput.cpp
)
target_include_directories(test_timeline_track_view PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(test_timeline_track_view PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets
)
add_test(NAME test_timeline_track_view COMMAND test_timeline_track_view)
set_tests_properties(test_timeline_track_view PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

add_executable(test_scale9_editor
    tests/test_scale9_editor.cpp
    src/app/Scale9EditorDialog.cpp
)
target_include_directories(test_scale9_editor PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(test_scale9_editor PRIVATE
    Qt6::Core Qt6::Gui Qt6::Widgets
)
add_test(NAME test_scale9_editor COMMAND test_scale9_editor)
set_tests_properties(test_scale9_editor PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

add_executable(test_atlas_batch
    tests/test_atlas_batch.cpp
    src/app/atlas/AtlasBatch.cpp
    src/app/atlas/AtlasExporter.cpp
    src/app/atlas/AtlasImage.cpp
    src/app/atlas/AtlasPacker.cpp
    src/app/atlas/SpriteSheetDocument.cpp
)
target_include_directories(test_atlas_batch PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(test_atlas_batch PRIVATE csdstudio_core Qt6::Core Qt6::Gui)
add_test(NAME test_atlas_batch COMMAND test_atlas_batch)

add_executable(test_sprite_sheet_editor
    tests/test_sprite_sheet_editor.cpp
    src/app/atlas/SpriteSheetEditorDialog.cpp
    src/app/atlas/AtlasPreviewWidget.cpp
    src/app/atlas/AtlasExporter.cpp
    src/app/atlas/AtlasImage.cpp
    src/app/atlas/AtlasPacker.cpp
    src/app/atlas/SpriteSheetDocument.cpp
    src/app/ImageViewerDialog.cpp
)
target_include_directories(test_sprite_sheet_editor PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(test_sprite_sheet_editor PRIVATE
    csdstudio_core Qt6::Core Qt6::Gui Qt6::Widgets
)
add_test(NAME test_sprite_sheet_editor COMMAND test_sprite_sheet_editor)
set_tests_properties(test_sprite_sheet_editor PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

add_executable(test_spine_system
    tests/test_spine_system.cpp
    src/renderer/SpineSystem.cpp
)
target_include_directories(test_spine_system PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(test_spine_system PRIVATE Qt6::Core Qt6::Gui)
add_test(NAME test_spine_system COMMAND test_spine_system)
set_tests_properties(test_spine_system PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
)

add_executable(test_project_settings
    tests/test_project_settings.cpp
    src/app/ProjectSettings.cpp
)
target_include_directories(test_project_settings PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(test_project_settings PRIVATE csdstudio_core Qt6::Core)
add_test(NAME test_project_settings COMMAND test_project_settings)

add_executable(test_inspector_panel
    tests/test_inspector_panel.cpp
    src/app/EditorDocument.cpp
    src/app/document/DocumentViewState.h
    src/app/document/DocumentViewState.cpp
    src/app/controllers/DocumentEditController.cpp
    src/app/services/NodeEditService.cpp
    src/app/services/AnimationEditService.cpp
    src/app/panels/InspectorPanel.cpp
    src/app/panels/InspectorPanelSections.cpp
    src/app/panels/InspectorPanelWidgetSections.cpp
    src/app/Scale9EditorDialog.cpp
    src/app/atlas/AtlasSourceIndex.cpp
    src/app/atlas/PlistFramePickerDialog.cpp
    src/renderer/AssetCache.cpp
    src/renderer/PlistAtlas.cpp
    src/renderer/ParticleSystem.cpp
    src/renderer/SpineSystem.cpp
)
target_include_directories(test_inspector_panel PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_inspector_panel PRIVATE csdstudio_core csd2csb_lib Qt6::Widgets ZLIB::ZLIB)
add_test(NAME test_inspector_panel COMMAND test_inspector_panel)
set_tests_properties(test_inspector_panel PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(test_scene_viewport
    tests/test_scene_viewport.cpp
    src/app/EditorDocument.cpp
    src/app/document/DocumentViewState.h
    src/app/document/DocumentViewState.cpp
    src/app/controllers/DocumentEditController.cpp
    src/app/services/NodeEditService.cpp
    src/app/services/AnimationEditService.cpp
    src/app/viewport/SceneViewport.cpp
    src/app/viewport/SceneViewportSupport.h
    src/app/viewport/SceneViewportSupport.cpp
    src/app/viewport/SceneViewportCamera.cpp
    src/app/viewport/SceneViewportRender.cpp
    src/app/viewport/SceneViewportCapture.cpp
    src/app/viewport/SceneViewportInput.cpp
    src/app/viewport/SceneViewportAlign.cpp
    src/renderer/AssetCache.cpp
    src/renderer/PlistAtlas.cpp
    src/renderer/ParticleSystem.cpp
    src/renderer/SpineSystem.cpp
)
target_include_directories(test_scene_viewport PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_scene_viewport PRIVATE csdstudio_core csd2csb_lib Qt6::Widgets ZLIB::ZLIB)
add_test(NAME test_scene_viewport COMMAND test_scene_viewport)
set_tests_properties(test_scene_viewport PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(test_hierarchy_panel
    tests/test_hierarchy_panel.cpp
    src/app/EditorDocument.cpp
    src/app/document/DocumentViewState.h
    src/app/document/DocumentViewState.cpp
    src/app/controllers/DocumentEditController.cpp
    src/app/services/NodeEditService.cpp
    src/app/services/AnimationEditService.cpp
    src/app/panels/HierarchyPanel.cpp
)
target_include_directories(test_hierarchy_panel PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_hierarchy_panel PRIVATE csdstudio_core csd2csb_lib Qt6::Widgets ZLIB::ZLIB)
add_test(NAME test_hierarchy_panel COMMAND test_hierarchy_panel)
set_tests_properties(test_hierarchy_panel PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(test_workspace_controller
    tests/test_workspace_controller.cpp
    src/app/EditorDocument.cpp
    src/app/document/DocumentViewState.h
    src/app/document/DocumentViewState.cpp
    src/app/workspace/WorkspaceController.h
    src/app/workspace/WorkspaceController.cpp
)
target_include_directories(test_workspace_controller PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_workspace_controller PRIVATE csdstudio_core csd2csb_lib Qt6::Core)
add_test(NAME test_workspace_controller COMMAND test_workspace_controller)
set_tests_properties(test_workspace_controller PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(test_agent_bridge
    tests/test_agent_bridge.cpp
    src/app/EditorDocument.cpp
    src/app/ResourceAudit.cpp
    src/app/document/DocumentViewState.h
    src/app/document/DocumentViewState.cpp
    src/app/agent/AgentTypes.h
    src/app/agent/AgentTypes.cpp
    src/app/agent/AgentHost.h
    src/app/agent/ToolRegistry.h
    src/app/agent/ToolRegistry.cpp
    src/app/agent/McpHttpServer.h
    src/app/agent/McpHttpServer.cpp
    src/app/agent/AgentBridge.h
    src/app/agent/AgentBridge.cpp
    src/app/agent/AgentAuditLog.h
    src/app/agent/AgentBridgeSupport.h
    src/app/agent/AgentBridgeSupport.cpp
    src/app/agent/AgentBridgeIdentity.cpp
    src/app/agent/AgentBridgeJson.cpp
    src/app/agent/AgentBridgeTurn.cpp
    src/app/agent/AgentTools.h
    src/app/agent/AgentTools.cpp
    src/app/agent/AgentToolsInternal.h
    src/app/agent/AgentToolSupport.h
    src/app/agent/AgentToolSupport.cpp
    src/app/agent/AgentToolsRead.cpp
    src/app/agent/AgentCaptureGrid.h
    src/app/agent/AgentCaptureGrid.cpp
    src/app/agent/AgentToolsTransform.cpp
    src/app/agent/AgentToolsStructure.cpp
    src/app/agent/AgentToolsSelection.cpp
    src/app/agent/AgentToolsAppearance.cpp
    src/app/agent/AgentToolsResource.cpp
    src/app/agent/AgentToolsAtlas.cpp
    src/app/agent/AgentNodePatch.h
    src/app/agent/AgentNodePatch.cpp
    src/app/agent/AgentToolsPatch.cpp

    src/app/agent/AgentToolsTimeline.cpp


    src/app/agent/AgentToolsDocument.cpp
    src/app/agent/AgentToolsTurn.cpp
    src/app/agent/ImageDiff.h
    src/app/agent/ImageDiff.cpp
    src/app/agent/AgentSkills.h
    src/app/agent/AgentSkills.cpp
    src/app/agent/AgentActivity.h
    src/app/agent/AgentActivity.cpp
    src/app/agent/AgentPromptImages.h
    src/app/agent/AgentPromptImages.cpp
    src/app/agent/AgentSessionRetention.h
    src/app/agent/AgentSessionRetention.cpp
    src/app/agent/AgentTranscriptStore.h
    src/app/agent/AgentTranscriptStore.cpp
    src/app/services/NodeEditService.cpp
    src/app/atlas/AtlasSourceIndex.cpp
    src/app/atlas/AtlasAuthoring.h
    src/app/atlas/AtlasAuthoring.cpp
    src/app/atlas/AtlasSuggestion.h
    src/app/atlas/AtlasSuggestion.cpp
    src/app/atlas/AtlasExporter.cpp
    src/app/atlas/AtlasImage.cpp
    src/app/atlas/AtlasPacker.cpp
    src/app/atlas/SpriteSheetDocument.cpp
    src/renderer/PlistAtlas.cpp
    src/app/agent/LiveContext.h
    src/app/agent/LiveContext.cpp
    src/app/agent/AgentToolStats.h
    src/app/agent/AgentToolStats.cpp
)
target_include_directories(test_agent_bridge PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_agent_bridge PRIVATE
    csdstudio_core csd2csb_lib Qt6::Core Qt6::Gui Qt6::Network
)
add_test(NAME test_agent_bridge COMMAND test_agent_bridge)
set_tests_properties(test_agent_bridge PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(test_agent_stream_parser
    tests/test_agent_stream_parser.cpp
    src/app/agent/AgentStreamParser.h
    src/app/agent/AgentStreamParser.cpp
)
target_include_directories(test_agent_stream_parser PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_agent_stream_parser PRIVATE Qt6::Core)
add_test(NAME test_agent_stream_parser COMMAND test_agent_stream_parser)
set_tests_properties(test_agent_stream_parser PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(test_agent_launcher
    tests/test_agent_launcher.cpp
    src/app/agent/AgentLauncher.h
    src/app/agent/AgentLauncher.cpp
    src/app/agent/AgentStreamParser.h
    src/app/agent/AgentStreamParser.cpp
)
target_include_directories(test_agent_launcher PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_agent_launcher PRIVATE Qt6::Core)
add_test(NAME test_agent_launcher COMMAND test_agent_launcher)
set_tests_properties(test_agent_launcher PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(test_agent_env_check
    tests/test_agent_env_check.cpp
    src/app/agent/AgentEnvCheck.h
    src/app/agent/AgentEnvCheck.cpp
    src/app/agent/AgentLauncher.h
    src/app/agent/AgentLauncher.cpp
    src/app/agent/AgentStreamParser.h
    src/app/agent/AgentStreamParser.cpp
)
target_include_directories(test_agent_env_check PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_agent_env_check PRIVATE Qt6::Core Qt6::Network)
add_test(NAME test_agent_env_check COMMAND test_agent_env_check)
set_tests_properties(test_agent_env_check PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(test_agent_key_store
    tests/test_agent_key_store.cpp
    src/app/agent/AgentKeyStore.h
    src/app/agent/AgentKeyStore.cpp
)
target_include_directories(test_agent_key_store PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_agent_key_store PRIVATE Qt6::Core)
if(APPLE)
    target_link_libraries(test_agent_key_store PRIVATE
        "-framework Security"
        "-framework CoreFoundation"
    )
elseif(WIN32)
    target_link_libraries(test_agent_key_store PRIVATE advapi32)
endif()
add_test(NAME test_agent_key_store COMMAND test_agent_key_store)

add_executable(test_image_diff
    tests/test_image_diff.cpp
    src/app/agent/ImageDiff.h
    src/app/agent/ImageDiff.cpp
)
target_include_directories(test_image_diff PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_image_diff PRIVATE Qt6::Core Qt6::Gui)
add_test(NAME test_image_diff COMMAND test_image_diff)

add_executable(test_builtin_agent
    tests/test_builtin_agent.cpp
    src/app/agent/BuiltinAgent.h
    src/app/agent/BuiltinAgent.cpp
    src/app/agent/AgentTypes.h
    src/app/agent/AgentTypes.cpp
)
target_include_directories(test_builtin_agent PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_builtin_agent PRIVATE Qt6::Core Qt6::Network)
add_test(NAME test_builtin_agent COMMAND test_builtin_agent)
set_tests_properties(test_builtin_agent PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(test_agent_conversation_view
    tests/test_agent_conversation_view.cpp
    src/app/agent/AgentConversationView.h
    src/app/agent/AgentConversationView.cpp
    src/app/agent/AgentSessionRetention.h
    src/app/agent/AgentSessionRetention.cpp
    src/app/agent/AgentTranscriptStore.h
    src/app/agent/AgentTranscriptStore.cpp
    src/app/ImageViewerDialog.h
    src/app/ImageViewerDialog.cpp
)
target_include_directories(test_agent_conversation_view PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_agent_conversation_view PRIVATE Qt6::Widgets)
add_test(NAME test_agent_conversation_view COMMAND test_agent_conversation_view)
set_tests_properties(test_agent_conversation_view PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(test_agent_session_export
    tests/test_agent_session_export.cpp
    src/app/agent/AgentSessionExport.h
    src/app/agent/AgentSessionExport.cpp
    src/app/agent/AgentUsageStats.h
    src/app/agent/AgentUsageStats.cpp
    src/app/agent/AgentTypes.h
    src/app/agent/AgentTypes.cpp
)
target_include_directories(test_agent_session_export PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_agent_session_export PRIVATE Qt6::Core)
add_test(NAME test_agent_session_export COMMAND test_agent_session_export)
set_tests_properties(test_agent_session_export PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(test_agent_cost_budget
    tests/test_agent_cost_budget.cpp
    src/app/agent/AgentCostBudget.h
    src/app/agent/AgentCostBudget.cpp
)
target_include_directories(test_agent_cost_budget PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_agent_cost_budget PRIVATE Qt6::Core)
add_test(NAME test_agent_cost_budget COMMAND test_agent_cost_budget)

add_executable(test_agent_usage_stats
    tests/test_agent_usage_stats.cpp
    src/app/agent/AgentUsageStats.h
    src/app/agent/AgentUsageStats.cpp
)
target_include_directories(test_agent_usage_stats PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_agent_usage_stats PRIVATE Qt6::Core)
add_test(NAME test_agent_usage_stats COMMAND test_agent_usage_stats)

add_executable(test_agent_tool_stats
    tests/test_agent_tool_stats.cpp
    src/app/agent/AgentToolStats.h
    src/app/agent/AgentToolStats.cpp
)
target_include_directories(test_agent_tool_stats PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_agent_tool_stats PRIVATE Qt6::Core)
add_test(NAME test_agent_tool_stats COMMAND test_agent_tool_stats)

add_executable(test_agent_path_resolution
    tests/test_agent_path_resolution.cpp
    src/app/agent/AgentPathResolution.h
    src/app/agent/AgentPathResolution.cpp
)
target_include_directories(test_agent_path_resolution PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_agent_path_resolution PRIVATE Qt6::Core)
add_test(NAME test_agent_path_resolution COMMAND test_agent_path_resolution)

add_executable(test_agent_session_retention
    tests/test_agent_session_retention.cpp
    src/app/agent/AgentSessionRetention.h
    src/app/agent/AgentSessionRetention.cpp
)
target_include_directories(test_agent_session_retention PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_agent_session_retention PRIVATE Qt6::Core)
add_test(NAME test_agent_session_retention COMMAND test_agent_session_retention)

add_executable(test_agent_screenshot_annotator
    tests/test_agent_screenshot_annotator.cpp
    src/app/agent/AgentScreenshotAnnotator.h
    src/app/agent/AgentScreenshotAnnotator.cpp
)
target_include_directories(test_agent_screenshot_annotator PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_agent_screenshot_annotator PRIVATE Qt6::Widgets)
if(APPLE)
    target_sources(test_agent_screenshot_annotator PRIVATE
        src/app/agent/AgentScreenshotMac.h
        src/app/agent/AgentScreenshotMac.mm
    )
    target_link_libraries(test_agent_screenshot_annotator PRIVATE
        "-framework CoreGraphics"
        "-framework AppKit"
    )
endif()
add_test(NAME test_agent_screenshot_annotator COMMAND test_agent_screenshot_annotator)
set_tests_properties(test_agent_screenshot_annotator PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(test_atlas_suggestion
    tests/test_atlas_suggestion.cpp
    src/app/atlas/AtlasSuggestion.h
    src/app/atlas/AtlasSuggestion.cpp
)
target_include_directories(test_atlas_suggestion PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_atlas_suggestion PRIVATE Qt6::Core)
add_test(NAME test_atlas_suggestion COMMAND test_atlas_suggestion)

add_executable(test_output_panel
    tests/test_output_panel.cpp
    src/app/panels/OutputPanel.cpp
)
target_include_directories(test_output_panel PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_output_panel PRIVATE csd2csb_lib Qt6::Widgets)
add_test(NAME test_output_panel COMMAND test_output_panel)
set_tests_properties(test_output_panel PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

# Manual regression harness for the CSB export router (3.3 in-process vs 3.10 helper).
# Not registered with ctest because it needs a helper path + sample csd as args.
add_executable(test_csb_export
    tests/test_csb_export.cpp
    src/app/CsbExport.cpp
)
target_include_directories(test_csb_export PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(test_csb_export PRIVATE Qt6::Core)

# Suites that use <cassert> must keep asserts alive in all build types. Release would
# otherwise compile them out (NDEBUG) and ctest would pass without running any check.
# Add every new assert-based suite here.
set(CSDSTUDIO_TEST_TARGETS
    test_inspector_panel
    test_scene_viewport
    test_hierarchy_panel
    test_output_panel
    test_csdstudio_core
    test_sprite_sheet_document
    test_atlas_packer
    test_atlas_exporter
    test_plist_atlas
    test_resource_audit
    test_csd_file_type
    test_scale9_editor
    test_atlas_batch
    test_sprite_sheet_editor
    test_project_settings
    test_spine_system
    test_resource_panel
    test_timeline_track_view
    test_workspace_controller
    test_agent_bridge
    test_agent_stream_parser
    test_agent_launcher
    test_agent_env_check
    test_agent_conversation_view
    test_agent_session_export
    test_agent_cost_budget
    test_agent_usage_stats
    test_agent_tool_stats
    test_agent_session_retention
    test_agent_screenshot_annotator
    test_atlas_suggestion
    test_builtin_agent
)
foreach(test_target IN LISTS CSDSTUDIO_TEST_TARGETS)
    if(MSVC)
        target_compile_options(${test_target} PRIVATE /UNDEBUG)
    else()
        target_compile_options(${test_target} PRIVATE -UNDEBUG)
    endif()
endforeach()
