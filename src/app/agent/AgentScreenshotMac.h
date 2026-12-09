#pragma once

#include <QRect>

class QWidget;

namespace csdstudio::app::agent {

// Returns true when the current process is allowed to capture other
// applications' windows on macOS (TCC Screen Recording permission).
// Without this permission, macOS silently strips every other app window
// from non-interactive screenshots and returns only the desktop wallpaper.
bool macHasScreenRecordingPermission();

// Prompts macOS to register the app in System Settings -> Privacy & Security
// -> Screen & System Audio Recording.
bool macRequestScreenRecordingPermission();

// Elevates a frameless capture overlay NSWindow to NSScreenSaverWindowLevel,
// allows it to appear on top of any Space (including native macOS Full-Screen
// Spaces without switching back to the Desktop), and pins its frame directly
// to the target screen geometry so the menu bar does not push it down.
void macConfigureCaptureOverlayWindow(QWidget* widget, const QRect& screenGeometry);

} // namespace csdstudio::app::agent
