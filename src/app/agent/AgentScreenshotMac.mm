#include "AgentScreenshotMac.h"

#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>

#include <QGuiApplication>
#include <QWidget>

namespace csdstudio::app::agent {

bool macHasScreenRecordingPermission() {
    if (@available(macOS 10.15, *)) {
        return CGPreflightScreenCaptureAccess();
    }
    return true;
}

bool macRequestScreenRecordingPermission() {
    if (@available(macOS 10.15, *)) {
        return CGRequestScreenCaptureAccess();
    }
    return true;
}

void macConfigureCaptureOverlayWindow(QWidget* widget, const QRect& screenGeometry) {
    if (!widget) return;
    // Never touch native NSView pointers when running under offscreen/minimal QPA.
    if (QGuiApplication::platformName() != QStringLiteral("cocoa")) return;

    const WId wid = widget->winId();
    if (!wid) return;

    NSView* view = reinterpret_cast<NSView*>(wid);
    NSWindow* window = [view window];
    if (!window) return;

    // NSScreenSaverWindowLevel sits above both the menu bar and the Dock so the
    // frozen screenshot aligns pixel-for-pixel with the real display.
    [window setLevel:NSScreenSaverWindowLevel];

    // Join all Spaces and mark as FullScreenAuxiliary so showing the overlay
    // while CSDStudio (or another app) is in a macOS Full-Screen Space stays
    // on that Space instead of switching back to the empty Desktop.
    [window setCollectionBehavior:
        NSWindowCollectionBehaviorCanJoinAllSpaces |
        NSWindowCollectionBehaviorFullScreenAuxiliary |
        NSWindowCollectionBehaviorStationary];
    [window setHasShadow:NO];
    [window setHidesOnDeactivate:NO];

    if (!screenGeometry.isEmpty()) {
        NSArray<NSScreen*>* screens = [NSScreen screens];
        if ([screens count] > 0) {
            const CGFloat primaryHeight = [[screens objectAtIndex:0] frame].size.height;
            const NSRect cocoaFrame = NSMakeRect(
                static_cast<CGFloat>(screenGeometry.x()),
                primaryHeight - static_cast<CGFloat>(screenGeometry.y() + screenGeometry.height()),
                static_cast<CGFloat>(screenGeometry.width()),
                static_cast<CGFloat>(screenGeometry.height()));
            [window setFrame:cocoaFrame display:YES];
        }
    }
}

} // namespace csdstudio::app::agent
