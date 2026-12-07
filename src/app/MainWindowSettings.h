#pragma once

// QSettings keys shared by the MainWindow partial-class translation units.
namespace csdstudio::app::mwkeys {

inline constexpr int kDockLayoutVersion = 1;
inline constexpr const char* kSettingsGeometryKey = "ui/windowGeometry";
inline constexpr const char* kSettingsLayoutKey = "ui/windowLayout";
inline constexpr const char* kSettingsWorkspaceKey = "workspace/lastCocosStudioDir";
inline constexpr const char* kSettingsOpenFilesKey = "session/openFiles";
inline constexpr const char* kSettingsActiveFileKey = "session/activeFile";

} // namespace csdstudio::app::mwkeys
