#include "app/SmokeRunner.h"

#include "app/agent/AgentSkillsDialog.h"

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDockWidget>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QMenu>
#include <QMenuBar>
#include <QMimeData>
#include <QMouseEvent>
#include <QSettings>
#include <QTimer>
#include <QPushButton>
#include <QTableWidget>
#include <QToolButton>

#include "app/DragDrop.h"
#include "app/ImageViewerDialog.h"
#include "app/MainWindow.h"
#include "app/agent/AgentSessionDialog.h"
#include "app/atlas/AtlasPreviewWidget.h"
#include "app/atlas/PlistFramePickerDialog.h"
#include "app/viewport/SceneViewport.h"
#include "core/workspace/WorkspacePaths.h"

namespace csdstudio::app {

bool SmokeRunner::Options::isSmokeRun() const {
    return !screenshotPath.isEmpty() || contextMenu || helpMenu || timeline ||
           !layout.isEmpty() || !selectName.isEmpty() || zoomPercent > 0.0 ||
           !creates.isEmpty() || !checkboxText.isEmpty() || skewSet ||
           !dropCtype.isEmpty() || !atlasPlist.isEmpty() || atlasClickRow >= 0 ||
           !imageViewerPath.isEmpty() || !previewDevice.isEmpty() ||
           !exportCsbDir.isEmpty() || agentPanel || agentSettings || agentSkills ||
           !agentImagePath.isEmpty();
}

bool SmokeRunner::parseArguments(int argc, char* argv[], Options* out, QString* error) {
    for (int i = 1; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg == QLatin1String("--smoke-screenshot") && i + 1 < argc) {
            out->screenshotPath = QString::fromLocal8Bit(argv[++i]);
        } else if (arg == QLatin1String("--smoke-select") && i + 1 < argc) {
            out->selectName = QString::fromLocal8Bit(argv[++i]);
        } else if (arg == QLatin1String("--smoke-create") && i + 1 < argc) {
            out->creates.append(QString::fromLocal8Bit(argv[++i]));
        } else if (arg == QLatin1String("--smoke-click-checkbox") && i + 1 < argc) {
            out->checkboxText = QString::fromLocal8Bit(argv[++i]);
        } else if (arg == QLatin1String("--smoke-layout") && i + 1 < argc) {
            out->layout = QString::fromLocal8Bit(argv[++i]);
        } else if ((arg == QLatin1String("--smoke-drop") ||
                    arg == QLatin1String("--smoke-drop-preview")) && i + 3 < argc) {
            out->dropCommit = (arg == QLatin1String("--smoke-drop"));
            out->dropCtype = QString::fromLocal8Bit(argv[++i]);
            out->dropX = QString::fromLocal8Bit(argv[++i]).toDouble();
            out->dropY = QString::fromLocal8Bit(argv[++i]).toDouble();
        } else if (arg == QLatin1String("--smoke-atlas-picker") && i + 1 < argc) {
            out->atlasPlist = QString::fromLocal8Bit(argv[++i]);
            if (i + 1 < argc &&
                !QString::fromLocal8Bit(argv[i + 1]).startsWith(QLatin1String("--"))) {
                out->atlasFrame = QString::fromLocal8Bit(argv[++i]);
            }
        } else if (arg == QLatin1String("--smoke-set-skew")) {
            bool okX = false;
            bool okY = false;
            if (i + 2 < argc) {
                out->skewX = QString::fromLocal8Bit(argv[i + 1]).toDouble(&okX);
                out->skewY = QString::fromLocal8Bit(argv[i + 2]).toDouble(&okY);
            }
            if (!okX || !okY) {
                if (error) {
                    *error = QStringLiteral(
                        "--smoke-set-skew requires two numeric degrees, e.g. "
                        "--smoke-set-skew 7 -3");
                }
                return false;
            }
            i += 2;
            out->skewSet = true;
        } else if (arg == QLatin1String("--smoke-atlas-click-row") && i + 1 < argc) {
            out->atlasClickRow = QString::fromLocal8Bit(argv[++i]).toInt();
        } else if (arg == QLatin1String("--smoke-image-viewer") && i + 1 < argc) {
            out->imageViewerPath = QString::fromLocal8Bit(argv[++i]);
        } else if (arg == QLatin1String("--smoke-zoom") && i + 1 < argc) {
            out->zoomPercent = QString::fromLocal8Bit(argv[++i]).toDouble();
        } else if (arg == QLatin1String("--smoke-context-menu")) {
            out->contextMenu = true;
        } else if (arg == QLatin1String("--smoke-help-menu")) {
            out->helpMenu = true;
        } else if (arg == QLatin1String("--smoke-timeline")) {
            out->timeline = true;
        } else if (arg == QLatin1String("--smoke-agent")) {
            out->agentPanel = true;
        } else if (arg == QLatin1String("--smoke-agent-settings")) {
            out->agentSettings = true;
            out->agentPanel = true;
        } else if (arg == QLatin1String("--smoke-agent-skills")) {
            out->agentSkills = true;
            out->agentPanel = true;
        } else if (arg == QLatin1String("--smoke-agent-image") && i + 1 < argc) {
            out->agentImagePath = QString::fromLocal8Bit(argv[++i]);
            out->agentPanel = true;
        } else if (arg == QLatin1String("--smoke-preview") && i + 1 < argc) {
            out->previewDevice = QString::fromLocal8Bit(argv[++i]);
        } else if (arg == QLatin1String("--smoke-export-csb") && i + 1 < argc) {
            out->exportCsbDir = QString::fromLocal8Bit(argv[++i]);
        } else if ((arg.endsWith(QLatin1String(".csd"), Qt::CaseInsensitive) ||
                    arg.endsWith(QLatin1String(".csi"), Qt::CaseInsensitive)) &&
                   QFileInfo::exists(arg)) {
            out->documents.append(arg);
        }
    }
    return true;
}

SmokeRunner::SmokeRunner(MainWindow& window) : window_(window) {}

bool SmokeRunner::prepare(const Options& options) {
    if (!options.selectName.isEmpty()) {
        selectNodeByName(options.selectName);
    }
    for (const QString& ctype : options.creates) {
        createNodeForSmoke(ctype);
    }
    if (!options.checkboxText.isEmpty()) {
        clickInspectorCheckboxForSmoke(options.checkboxText);
    }
    if (options.skewSet &&
        !setInspectorSkewForSmoke(options.skewX, options.skewY)) {
        return false;
    }
    if (!options.layout.isEmpty()) {
        applyLayoutPresetForSmoke(options.layout);
    }
    if (options.timeline) {
        showTimelineForSmoke();
    }
    if (options.zoomPercent > 0.0) {
        if (auto* viewport = window_.findChild<SceneViewport*>()) {
            viewport->setZoomLevel(options.zoomPercent / 100.0);
        }
    }
    // Automated runs must not overwrite the user's remembered window layout or
    // reopen their last session.
    if (options.isSmokeRun()) {
        QCoreApplication::instance()->setProperty("csdstudioSmoke", true);
    }
    return true;
}

void SmokeRunner::schedule(QApplication& app, const core::WorkspacePaths& paths,
                           const Options& options) {
    if (!options.previewDevice.isEmpty()) {
        QTimer::singleShot(250, &window_, [this, device = options.previewDevice]() {
            auto* combo = window_.findChild<QComboBox*>(
                QStringLiteral("comboPreviewResolution"));
            if (!combo) {
                qCritical("--smoke-preview failed: preview combo not found");
                return;
            }
            const int index = combo->findText(device, Qt::MatchContains);
            if (index < 0) {
                qCritical("--smoke-preview failed: no preset matching '%s'",
                          device.toLocal8Bit().constData());
                return;
            }
            combo->setCurrentIndex(index);
        });
    }

    if (!options.exportCsbDir.isEmpty()) {
        QTimer::singleShot(300, &window_, [this, dir = options.exportCsbDir]() {
            exportCurrentCsbForSmoke(dir);
        });
    }

    // Simulate a widget drag-drop from the 控件 panel at a viewport-local point.
    if (!options.dropCtype.isEmpty()) {
        QTimer::singleShot(120, &window_,
                           [this, ctype = options.dropCtype, x = options.dropX,
                            y = options.dropY, commit = options.dropCommit]() {
                               simulateWidgetDropForSmoke(ctype, x, y, commit);
                           });
    }

    // Pop the node context menu shortly after the event loop starts (the popup is a
    // separate top-level window, so capture the screen rather than win.grab()).
    if (options.contextMenu) {
        QTimer::singleShot(300, &window_,
                           [this]() { openHierarchyContextMenuForSmoke(); });
    }
    if (options.helpMenu) {
        QTimer::singleShot(300, &window_, [this]() { openHelpMenuForSmoke(); });
    }
    if (!options.atlasPlist.isEmpty()) {
        QTimer::singleShot(250, &window_,
                           [this, &paths, plist = options.atlasPlist,
                            frame = options.atlasFrame]() {
                               auto* picker = new PlistFramePickerDialog(
                                   paths, plist, frame, &window_);
                               picker->setAttribute(Qt::WA_DeleteOnClose);
                               picker->show();
                           });
    }

    if (options.atlasClickRow >= 0) {
        QTimer::singleShot(300, &window_, [this, row = options.atlasClickRow]() {
            AtlasPreviewWidget* preview = nullptr;
            for (QWidget* widget : window_.findChildren<QWidget*>()) {
                if (auto* candidate = dynamic_cast<AtlasPreviewWidget*>(widget)) {
                    preview = candidate;
                    break;
                }
            }
            if (!preview) {
                qCritical("--smoke-atlas-click-row failed: no atlas preview widget");
                return;
            }
            const QPointF local = preview->placementCenterForSmoke(row);
            if (local.isNull()) {
                qCritical("--smoke-atlas-click-row failed: row %d is not packed", row);
                return;
            }
            const QPointF global = preview->mapToGlobal(local);
            QMouseEvent press(QEvent::MouseButtonPress, local, global, Qt::LeftButton,
                              Qt::LeftButton, Qt::NoModifier);
            QMouseEvent release(QEvent::MouseButtonRelease, local, global, Qt::LeftButton,
                                Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(preview, &press);
            QApplication::sendEvent(preview, &release);
        });
    }

    if (!options.imageViewerPath.isEmpty()) {
        QTimer::singleShot(300, &window_,
                           [this, &app, path = options.imageViewerPath]() {
                               showImagePreview(path, &window_);
                               QTimer::singleShot(400, &app, [&app]() {
                                   int viewers = 0;
                                   ImageViewerDialog* viewer = nullptr;
                                   for (QWidget* widget : QApplication::topLevelWidgets()) {
                                       if (auto* v = qobject_cast<ImageViewerDialog*>(widget)) {
                                           ++viewers;
                                           viewer = v;
                                       }
                                   }
                                   if (viewers != 1 || !viewer || !viewer->isVisible()) {
                                       qCritical("--smoke-image-viewer failed: expected exactly "
                                                 "one visible image viewer, found %d",
                                                 viewers);
                                       app.exit(1);
                                   } else if (!viewer->hasImage()) {
                                       qCritical("--smoke-image-viewer failed: image did not load");
                                       app.exit(1);
                                   } else {
                                       // Exercise zoom-in, zoom-out, and reset to confirm the
                                       // canvas works.
                                       viewer->stepZoom(1.5);
                                       const double zoomed = viewer->zoomScale();
                                       viewer->stepZoom(1.0 / 1.5);
                                       viewer->resetView();
                                       if (zoomed <= 0.0 || viewer->zoomScale() <= 0.0) {
                                           qCritical("--smoke-image-viewer failed: zoom did not "
                                                     "move");
                                           app.exit(1);
                                       } else {
                                           qDebug("--smoke-image-viewer ok");
                                           app.quit();
                                       }
                                   }
                               });
                           });
    }

    if (!options.agentImagePath.isEmpty()) {
        // Drive the real drop handler after the dock has built the panel, so the
        // smoke run covers drag-and-drop and the thumbnail strip together.
        QTimer::singleShot(600, &window_, [this, path = options.agentImagePath]() {
            auto* panel = window_.findChild<agent::AgentSessionDialog*>(
                QStringLiteral("agentPanel"));
            if (!panel) {
                qCritical("--smoke-agent-image failed: Agent panel not found");
                return;
            }
            QMimeData mime;
            mime.setData(kResourcePathMimeType, path.toUtf8());
            // A synthetic drop must arrive after its enter/move events: QWidget
            // only treats a Drop as a drop-site event once a drag entered.
            // QPoint keeps this compiling against Qt < 6.16, whose drag events
            // only take QPoint; the QPointF overload was added in 6.16.
            QT_IGNORE_DEPRECATIONS(
                QDragEnterEvent enter(QPoint(20, 20), Qt::CopyAction, &mime,
                                      Qt::LeftButton, Qt::NoModifier);)
            QApplication::sendEvent(panel, &enter);
            QT_IGNORE_DEPRECATIONS(
                QDragMoveEvent move(QPoint(20, 20), Qt::CopyAction, &mime,
                                    Qt::LeftButton, Qt::NoModifier);)
            QApplication::sendEvent(panel, &move);
            QDropEvent drop(QPointF(20, 20), Qt::CopyAction, &mime,
                            Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(panel, &drop);
            if (!drop.isAccepted()) {
                qCritical("--smoke-agent-image failed: drop rejected for '%s'",
                          path.toLocal8Bit().constData());
                return;
            }
            // The strip is rebuilt synchronously, so a missing thumbnail means the
            // attachment pipeline broke before the screenshot.
            auto* thumb = panel->findChild<QToolButton*>(
                QStringLiteral("thumbPreview"));
            if (!thumb || thumb->icon().isNull()) {
                qCritical("--smoke-agent-image failed: thumbnail did not render");
                return;
            }
            // Clicking a thumbnail must open the full-size viewer, not a no-op.
            thumb->click();
            ImageViewerDialog* viewer = nullptr;
            for (QWidget* widget : QApplication::topLevelWidgets()) {
                if (auto* candidate = qobject_cast<ImageViewerDialog*>(widget)) {
                    if (candidate->isVisible()) viewer = candidate;
                }
            }
            if (!viewer || !viewer->hasImage()) {
                qCritical("--smoke-agent-image failed: thumbnail click did not "
                          "open the image viewer");
            } else {
                viewer->close();
            }
        });
    }

    if (options.agentSettings) {
        // Let the dock build the panel first, then open the settings dialog for
        // a layout screenshot (the budget row and runtime forms live there).
        QTimer::singleShot(600, &window_, [this]() {
            QWidget* panel = window_.findChild<QWidget*>(
                QStringLiteral("agentPanel"));
            auto* button = panel ? panel->findChild<QPushButton*>(
                                       QStringLiteral("settingsButton"))
                                 : nullptr;
            if (!button) {
                qCritical("--smoke-agent-settings failed: settings button not found");
                return;
            }
            button->click();
        });
    }

    if (options.agentSkills) {
        // Open the Skill manager non-modally so the screenshot can still be
        // taken from the event loop.
        QTimer::singleShot(700, &window_, [this]() {
            QDialog* dialog =
                csdstudio::app::agent::createAgentSkillsDialog(&window_);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->show();
            // Selecting a row exercises the selection path (detail panel) that a
            // user hits on the first click.
            QTimer::singleShot(150, dialog, [dialog]() {
                if (auto* table = dialog->findChild<QTableWidget*>()) {
                    table->selectRow(1);
                    QCoreApplication::processEvents();
                }
            });
        });
    }

    if (options.agentPanel) {
        // Dev aid: open the Agent panel for a screenshot without a user click.
        // Pre-setting the consent flag skips the enable dialog; the panel is
        // still built lazily by the dock's own show handler.
        QTimer::singleShot(150, &window_, [this]() {
            // Pretend the user already consented for the duration of the call,
            // then restore their real preference: a screenshot must not flip a
            // security-relevant setting on.
            QSettings settings;
            const QVariant previous =
                settings.value(QStringLiteral("agent/enabled"));
            settings.setValue(QStringLiteral("agent/enabled"), true);
            window_.showAgentBridgeDialog();
            // Restore only after the dock's deferred show handler has read the
            // flag; restoring immediately would make it hide the panel again.
            QTimer::singleShot(700, &window_, [previous]() {
                QSettings later;
                if (previous.isValid()) {
                    later.setValue(QStringLiteral("agent/enabled"), previous);
                } else {
                    later.remove(QStringLiteral("agent/enabled"));
                }
            });
        });
    }

    if (!options.screenshotPath.isEmpty()) {
        const int delay = options.agentPanel ? 1200 : 400;
        QTimer::singleShot(delay, &window_,
                           [this, &app, path = options.screenshotPath,
                            agentOnly = options.agentPanel]() {
                               QWidget* target = &window_;
                               if (agentOnly) {
                                   if (QWidget* panel = window_.findChild<QWidget*>(
                                           QStringLiteral("agentPanel"))) {
                                       target = panel;
                                   }
                                   // The settings screenshot is of the dialog,
                                   // which is a separate top-level window.
                                   for (QWidget* candidate :
                                        QApplication::topLevelWidgets()) {
                                       if (candidate->isVisible() &&
                                           (candidate->windowTitle() ==
                                                QStringLiteral("Agent 设置") ||
                                            candidate->windowTitle() ==
                                                QStringLiteral("Skill 管理"))) {
                                           target = candidate;
                                       }
                                   }
                               } else {
                                   for (QWidget* candidate : QApplication::topLevelWidgets()) {
                                       if (candidate != &window_ && candidate->isVisible()) {
                                           target = candidate;
                                       }
                                   }
                               }
                               target->grab().save(path);
                               app.quit();
                           });
    }
}

bool SmokeRunner::clickInspectorCheckboxForSmoke(const QString& textFragment) {
    for (auto* box : window_.inspectorPanel_->findChildren<QCheckBox*>()) {
        if (box->text().contains(textFragment)) {
            box->click();
            return true;
        }
    }
    return false;
}

bool SmokeRunner::setInspectorSkewForSmoke(double skewX, double skewY) {
    auto* sx = window_.inspectorPanel_->findChild<QDoubleSpinBox*>(
        QStringLiteral("spin_skew_x"));
    auto* sy = window_.inspectorPanel_->findChild<QDoubleSpinBox*>(
        QStringLiteral("spin_skew_y"));
    if (!sx || !sy) return false;
    // setValue() would silently clamp out-of-range values, hiding a broken smoke command.
    if (skewX < sx->minimum() || skewX > sx->maximum() ||
        skewY < sy->minimum() || skewY > sy->maximum()) {
        return false;
    }
    sx->setValue(skewX);
    sy->setValue(skewY);
    return true;
}

void SmokeRunner::openHierarchyContextMenuForSmoke() {
    window_.hierarchyPanel_->showContextMenuAtSelectionForSmoke();
}

void SmokeRunner::openHelpMenuForSmoke() {
    for (QAction* action : window_.menuBar()->actions()) {
        if (action->text().startsWith(QStringLiteral("帮助")) && action->menu()) {
            const QRect rect = window_.menuBar()->actionGeometry(action);
            action->menu()->popup(window_.menuBar()->mapToGlobal(rect.bottomLeft()));
            return;
        }
    }
}

void SmokeRunner::applyLayoutPresetForSmoke(const QString& presetName) {
    if (presetName.compare(QLatin1String("classic"), Qt::CaseInsensitive) == 0) {
        window_.applyDefaultCocosStudioLayout();
    } else {
        window_.applyRecommendedLayout();
    }
}

void SmokeRunner::showTimelineForSmoke() {
    window_.timelineDock_->raise();
}

bool SmokeRunner::simulateWidgetDropForSmoke(const QString& ctype, double viewportX,
                                             double viewportY, bool commit) {
    return window_.viewport_->simulateWidgetDropForSmoke(
        ctype, QPointF(viewportX, viewportY), commit);
}

bool SmokeRunner::createNodeForSmoke(const QString& ctype) {
    auto* doc = window_.activeDocument();
    if (!doc) return false;
    const size_t before = doc->session().sceneNodeCount();
    window_.createNodeUnder(window_.activeInsertionParent(), ctype);
    return doc->session().sceneNodeCount() > before;
}

bool SmokeRunner::selectNodeByName(const QString& nodeName) {
    auto* doc = window_.activeDocument();
    if (!doc) return false;
    const auto* target = doc->session().findByName(nodeName.toStdString());
    if (!target) return false;
    doc->setSelection(target->scenePath);
    window_.hierarchyPanel_->syncSelectionFromDocument();
    window_.inspectorPanel_->refreshInspector(true);
    if (window_.timelinePanel_) window_.timelinePanel_->syncNodeSelection();
    window_.viewport_->update();
    return true;
}

void SmokeRunner::exportCurrentCsbForSmoke(const QString& dir) {
    const QString saved = window_.exportCsbDir_;
    const ExportFormat savedFmt = window_.projectExportFormat_;
    window_.exportCsbDir_ = dir;
    window_.projectExportFormat_ = ExportFormat::Csb;
    window_.onExportCurrentCsb();
    window_.exportCsbDir_ = saved;
    window_.projectExportFormat_ = savedFmt;
}

} // namespace csdstudio::app
