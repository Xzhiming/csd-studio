// Widget-level regression test for the resource tree: after files change on disk and
// the user hits 刷新, the tree must re-read the directory even if QFileSystemModel's
// watcher missed the change, and expanded folders / selection should survive.

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QMenu>
#include <QTimer>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QHelpEvent>
#include <QIcon>
#include <QImage>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QScrollBar>
#include <QTemporaryDir>
#include <QTreeView>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>

#include "app/DragDrop.h"
#include "app/ImageViewerDialog.h"
#include "app/panels/ResourcePanel.h"
#include "app/panels/ResourcePanelSupport.h"

namespace {

void triggerCopyFileAction(QTreeView* view, const QPoint& pos) {
    QTimer popupTimer;
    QObject::connect(&popupTimer, &QTimer::timeout, view, [view, &popupTimer]() {
        auto* popup = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!popup) return;
        popupTimer.stop();
        for (QAction* action : popup->actions()) {
            if (!action->text().contains(QStringLiteral("复制文件"))) continue;
            action->trigger();
            break;
        }
        popup->close();
    });
    popupTimer.start(0);
    emit view->customContextMenuRequested(pos);
    popupTimer.stop();
}

bool writeFile(const QString& path, const QByteArray& bytes = QByteArray("x")) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    return file.write(bytes) == bytes.size();
}

bool waitFor(const std::function<bool()>& predicate, int timeoutMs = 5000) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        if (predicate()) return true;
        QElapsedTimer tick;
        tick.start();
        while (tick.elapsed() < 10) QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
    }
    return predicate();
}

int rowForName(const QAbstractItemModel* model, const QModelIndex& parent, const QString& name) {
    for (int row = 0; row < model->rowCount(parent); ++row) {
        const QModelIndex index = model->index(row, 0, parent);
        if (model->data(index).toString() == name) return row;
    }
    return -1;
}

QString currentName(QTreeView* view) {
    const QModelIndex current = view->currentIndex();
    return current.isValid() ? view->model()->data(current).toString() : QString();
}

// The tree shows the mounted workspace folder as its single top-level row, so the
// workspace contents live under that row rather than directly under view->rootIndex().
QModelIndex workspaceRootRow(const QTreeView* view, const QString& folderName) {
    const QAbstractItemModel* model = view->model();
    if (!model) return {};
    const int row = rowForName(model, view->rootIndex(), folderName);
    return row >= 0 ? model->index(row, 0, view->rootIndex()) : QModelIndex();
}

QString csiXml(const QString& imagePath) {
    return QStringLiteral(
        "<PlistInfoProjectFile>\n"
        "  <PropertyGroup Name=\"Atlas\" Type=\"Plist\" ID=\"atlas-id\" Version=\"3.10.0.0\" />\n"
        "  <Content ExportType=\"Png\" SortAlgorithm=\"MaxRects\" PicturePadding=\"0\" "
        "AllowRotation=\"False\" AllowAnySize=\"False\" AllowTrim=\"False\" "
        "ctype=\"PlistInfoData\">\n"
        "    <ImageFiles>\n"
        "      <FilePathData Path=\"%1\" />\n"
        "    </ImageFiles>\n"
        "    <MaxSize Width=\"128\" Height=\"128\" />\n"
        "  </Content>\n"
        "</PlistInfoProjectFile>\n")
        .arg(imagePath);
}

} // namespace

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);

    int failures = 0;
    auto check = [&](bool condition, const char* message) {
        if (condition) return;
        ++failures;
        std::fprintf(stderr, "FAIL: %s\n", message);
    };

    QTemporaryDir temp;
    if (!temp.isValid()) {
        std::fprintf(stderr, "FAIL: could not create temp dir\n");
        return 1;
    }
    const QDir root(temp.path());
    check(root.mkpath(QStringLiteral("sub")), "create sub directory");
    check(writeFile(root.filePath(QStringLiteral("a.png"))), "write a.png");
    check(writeFile(root.filePath(QStringLiteral("b.csd"))), "write b.csd");
    check(writeFile(root.filePath(QStringLiteral("b.txt"))), "write b.txt");
    check(writeFile(root.filePath(QStringLiteral("sub/x.png"))), "write sub/x.png");
    check(writeFile(root.filePath(QStringLiteral("sub/base.csd"))), "write sub/base.csd");

    csdstudio::app::ResourcePanel panel;
    panel.resize(360, 640);
    panel.show();
    panel.setRootPath(temp.path());

    QTreeView* view = panel.findChild<QTreeView*>();
    check(view != nullptr, "resource tree view exists");
    if (!view) return 1;

    QAbstractItemModel* model = view->model();
    check(model != nullptr, "resource tree has a model");
    if (!model) return 1;

    const QString workspaceName = QFileInfo(temp.path()).fileName();
    auto ws = [&]() { return workspaceRootRow(view, workspaceName); };

    // The mounted folder itself must be listed as the tree's root row (not hidden by
    // rooting the view directly at its contents), and it starts expanded.
    check(waitFor([&]() { return ws().isValid(); }),
          "workspace folder is shown as the tree root row");
    check(model->rowCount(view->rootIndex()) == 1,
          "sibling folders outside the workspace stay hidden");
    check(waitFor([&]() { return view->isExpanded(ws()); }),
          "workspace folder row starts expanded");

    // .txt must be filtered, the other three entries must show up.
    check(waitFor([&]() { return model->rowCount(ws()) == 3; }),
          "initial tree lists three visible entries");
    check(rowForName(model, ws(), QStringLiteral("b.txt")) < 0,
          "unfiltered extension stays hidden");
    check(view->isColumnHidden(1) && view->isColumnHidden(2) && view->isColumnHidden(3),
          "size/type/date columns stay hidden");

    // The proxy's existence check must not break the normal name filter.
    auto* filterEdit = panel.findChild<QLineEdit*>();
    check(filterEdit != nullptr, "resource filter edit exists");
    if (filterEdit) {
        filterEdit->setText(QStringLiteral("b.csd"));
        check(waitFor([&]() { return model->rowCount(ws()) == 1; }),
              "text filter narrows the tree");
        filterEdit->clear();
        check(waitFor([&]() { return model->rowCount(ws()) == 3; }),
              "clearing the filter restores all rows");

        // A search must also find CSDs nested in sub-folders, and clearing it must
        // put the tree back on the mounted workspace instead of the filesystem root.
        filterEdit->setText(QStringLiteral("base.csd"));
        const bool foundNested = waitFor([&]() {
            const int subRow = rowForName(model, ws(), QStringLiteral("sub"));
            if (subRow < 0) return false;
            const QModelIndex subIndex = model->index(subRow, 0, ws());
            return rowForName(model, subIndex, QStringLiteral("base.csd")) >= 0;
        });
        check(foundNested, "text filter finds a CSD inside a sub-folder");
        filterEdit->clear();
        check(waitFor([&]() { return model->rowCount(ws()) == 3; }),
              "clearing a nested search returns to the workspace root");
    }
    check(view->selectionMode() == QAbstractItemView::ExtendedSelection,
          "resource tree supports multi-selection");

    // A multi-selection drag must expose every file through text/uri-list while the
    // single-path custom format keeps the first item for one-resource drop targets.
    const int aRow = rowForName(model, ws(), QStringLiteral("a.png"));
    const int csdRow = rowForName(model, ws(), QStringLiteral("b.csd"));
    check(aRow >= 0 && csdRow >= 0, "drag fixture files are listed");
    if (aRow >= 0 && csdRow >= 0) {
        const QModelIndex aIndex = model->index(aRow, 0, ws());
        const QModelIndex csdIndex = model->index(csdRow, 0, ws());
        view->selectionModel()->select(aIndex, QItemSelectionModel::ClearAndSelect |
                                                   QItemSelectionModel::Rows);
        view->selectionModel()->select(csdIndex, QItemSelectionModel::Select |
                                                      QItemSelectionModel::Rows);
        QMimeData* mime = model->mimeData({aIndex, csdIndex});
        check(mime != nullptr, "multi-selection produces mime data");
        if (mime) {
            QStringList dropped;
            for (const QUrl& url : mime->urls()) {
                if (url.isLocalFile()) dropped.append(url.toLocalFile());
            }
            check(dropped.size() == 2, "mime data contains both selected files");
            check(dropped.contains(root.filePath(QStringLiteral("a.png"))) &&
                      dropped.contains(root.filePath(QStringLiteral("b.csd"))),
                  "mime data contains the expected file paths");
            const QString customPath =
                QString::fromUtf8(mime->data(QString::fromLatin1(
                    csdstudio::app::kResourcePathMimeType)));
            check(customPath == root.filePath(QStringLiteral("a.png")),
                  "single-path custom format carries the first selected file");
            delete mime;
        }
        view->clearSelection();
        view->setCurrentIndex(csdIndex);
    }

    const int subRow = rowForName(model, ws(), QStringLiteral("sub"));
    check(subRow >= 0, "sub folder is listed");
    if (subRow < 0) return 1;
    QModelIndex subIndex = model->index(subRow, 0, ws());
    view->expand(subIndex);
    check(view->isExpanded(subIndex), "expanded folder is tracked");

    const int bRow = rowForName(model, ws(), QStringLiteral("b.csd"));
    if (bRow >= 0) view->setCurrentIndex(model->index(bRow, 0, ws()));
    check(currentName(view) == QStringLiteral("b.csd"), "selection is tracked");

    // Simulate changes the watcher may or may not deliver, then refresh immediately.
    check(QFile::remove(root.filePath(QStringLiteral("a.png"))), "delete a.png");
    check(writeFile(root.filePath(QStringLiteral("c.png"))), "write c.png");
    panel.refresh();

    check(waitFor([&]() {
        const QModelIndex rootIdx = ws();
        return rootIdx.isValid() && view->model()->rowCount(rootIdx) == 3 &&
               rowForName(view->model(), rootIdx, QStringLiteral("c.png")) >= 0;
    }), "refresh picks up the added file");
    check(rowForName(view->model(), ws(), QStringLiteral("a.png")) < 0,
          "refresh drops the deleted file");
    check(view->isColumnHidden(1) && view->isColumnHidden(2) && view->isColumnHidden(3),
          "size/type/date columns stay hidden after refresh");

    const int newSubRow = rowForName(view->model(), ws(), QStringLiteral("sub"));
    check(newSubRow >= 0, "sub folder still listed after refresh");
    check(waitFor([&]() {
        QAbstractItemModel* current = view->model();
        const int row = rowForName(current, ws(), QStringLiteral("sub"));
        if (row < 0) return false;
        return view->isExpanded(current->index(row, 0, ws()));
    }), "expanded folder keeps its expanded state after refresh");
    check(waitFor([&]() { return currentName(view) == QStringLiteral("b.csd"); }),
          "selection survives refresh");

    // Deleting the currently selected file inside an expanded folder must also
    // disappear after refresh (this exercises the restore path with a dead index).
    const int subRowAfter = rowForName(view->model(), ws(), QStringLiteral("sub"));
    check(subRowAfter >= 0, "sub folder available for nested delete test");
    if (subRowAfter >= 0) {
        const QModelIndex subIdx = view->model()->index(subRowAfter, 0, ws());
        check(waitFor([&]() { return view->model()->rowCount(subIdx) > 0; }),
              "expanded folder loads its children");
        const int xRow = rowForName(view->model(), subIdx, QStringLiteral("x.png"));
        check(xRow >= 0, "nested image is listed");
        if (xRow >= 0) {
            view->setCurrentIndex(view->model()->index(xRow, 0, subIdx));
            check(QFile::remove(root.filePath(QStringLiteral("sub/x.png"))),
                  "delete selected nested image");
            panel.refresh();
            check(waitFor([&]() {
                QAbstractItemModel* m = view->model();
                const int row = rowForName(m, ws(), QStringLiteral("sub"));
                if (row < 0) return false;
                const QModelIndex sub = m->index(row, 0, ws());
                return rowForName(m, sub, QStringLiteral("x.png")) < 0;
            }), "refresh drops a deleted selected file inside an expanded folder");
        }
    }

    // Deleting a whole expanded folder must remove it (and its restore entry).
    check(QDir(root.filePath(QStringLiteral("sub"))).removeRecursively(),
          "delete expanded sub folder");
    panel.refresh();
    check(waitFor([&]() {
        return rowForName(view->model(), ws(), QStringLiteral("sub")) < 0;
    }), "refresh drops a deleted expanded folder");

    // Atlas-source badge: it must stay legible over a bright, saturated texture corner.
    QTemporaryDir badgeDir;
    check(badgeDir.isValid(), "badge temp dir");
    if (badgeDir.isValid()) {
        QImage texture(32, 32, QImage::Format_ARGB32_Premultiplied);
        texture.fill(QColor(250, 250, 250));
        {
            QPainter painter(&texture);
            painter.fillRect(QRect(0, 0, 16, 16), QColor(255, 149, 0));
            painter.fillRect(QRect(16, 0, 16, 32), QColor(40, 90, 170));
        }
        check(texture.save(badgeDir.filePath(QStringLiteral("a.png")), "PNG"),
              "write badge source texture");
        check(writeFile(badgeDir.filePath(QStringLiteral("atlas.csi")),
                        csiXml(QStringLiteral("a.png")).toUtf8()),
              "write badge atlas project");

        csdstudio::app::ResourcePanel badgePanel;
        badgePanel.resize(280, 200);
        badgePanel.show();
        badgePanel.setRootPath(badgeDir.path());
        badgePanel.refreshAtlasMarkers();
        QTreeView* badgeView = badgePanel.findChild<QTreeView*>();
        check(badgeView != nullptr, "badge tree view exists");
        if (badgeView) {
            const QString badgeRootName = QFileInfo(badgeDir.path()).fileName();
            auto badgeRoot = [&]() { return workspaceRootRow(badgeView, badgeRootName); };
            check(waitFor([&]() {
                QAbstractItemModel* m = badgeView->model();
                return m && badgeRoot().isValid() &&
                       rowForName(m, badgeRoot(), QStringLiteral("a.png")) >= 0;
            }), "badge source row is listed");
            const int row =
                rowForName(badgeView->model(), badgeRoot(), QStringLiteral("a.png"));
            const QString shotPath =
                qEnvironmentVariable("CSDSTUDIO_ATLAS_BADGE_SHOT");
            if (row >= 0) {
                const QModelIndex idx =
                    badgeView->model()->index(row, 0, badgeRoot());
                const QIcon icon =
                    badgeView->model()->data(idx, Qt::DecorationRole).value<QIcon>();
                const QPixmap pm = icon.pixmap(QSize(64, 64));
                check(!pm.isNull(), "atlas badge icon renders");

                // The list icon is generic; hovering the row must reveal the real
                // pixels (and the atlas explanation) in the enlarged preview.
                const QRect rowRect = badgeView->visualRect(idx);
                check(!rowRect.isEmpty(), "badge row has a hoverable rect");
                if (!rowRect.isEmpty()) {
                    const QPoint pos = rowRect.center();
                    QHelpEvent help(QEvent::ToolTip, pos,
                                    badgeView->viewport()->mapToGlobal(pos));
                    QApplication::sendEvent(badgeView->viewport(), &help);
                    auto* hoverFrame = badgePanel.findChild<QFrame*>(
                        QStringLiteral("resourceHoverPreview"));
                    auto* hoverImage = badgePanel.findChild<QLabel*>(
                        QStringLiteral("resourceHoverImage"));
                    auto* hoverCaption = badgePanel.findChild<QLabel*>(
                        QStringLiteral("resourceHoverCaption"));
                    check(hoverFrame && hoverFrame->isVisible(),
                          "image hover shows the enlarged preview");
                    check(hoverImage && !hoverImage->pixmap().isNull(),
                          "hover preview displays the real image");
                    check(hoverCaption &&
                              hoverCaption->text().contains(QStringLiteral("图集源图")),
                          "hover caption identifies atlas sources");
                    if (!shotPath.isEmpty() && hoverFrame && hoverFrame->isVisible()) {
                        hoverFrame->grab().save(shotPath + QStringLiteral(".hover.png"));
                    }
                    QEvent leave(QEvent::Leave);
                    QApplication::sendEvent(badgeView->viewport(), &leave);

                    // Primary path: mouse movement schedules the delayed preview.
                    QMouseEvent move(QEvent::MouseMove, QPointF(pos),
                                     QPointF(badgeView->viewport()->mapToGlobal(pos)),
                                     Qt::NoButton, Qt::NoButton, Qt::NoModifier);
                    QApplication::sendEvent(badgeView->viewport(), &move);
                    check(waitFor([&]() { return hoverFrame && hoverFrame->isVisible(); }, 800),
                          "hovering an image row shows the enlarged preview");
                    QApplication::sendEvent(badgeView->viewport(), &leave);
                }

                if (!shotPath.isEmpty() && !pm.isNull()) {
                    pm.save(shotPath);
                    // Also capture the actual in-tree size (16 logical px @2x) so the
                    // marker can be judged at the size users see it.
                    const QPixmap actual = icon.pixmap(QSize(16, 16), 2.0);
                    if (!actual.isNull()) actual.save(shotPath + QStringLiteral(".actual.png"));
                }
            }
            if (!shotPath.isEmpty()) {
                QApplication::processEvents();
                badgePanel.grab().save(shotPath + QStringLiteral(".panel.png"));
            }
        }
    }

    // A full refresh must re-read file contents too, not just directory entries:
    // CSD type badges and atlas markers must follow the new on-disk state, while
    // every image row keeps the shared generic glyph.
    QTemporaryDir refreshDir;
    check(refreshDir.isValid(), "refresh temp dir");
    if (refreshDir.isValid()) {
        const QString rootPath = refreshDir.path();
        auto writeImage = [&](const QString& name, const QColor& color, int side) {
            QImage image(side, side, QImage::Format_ARGB32_Premultiplied);
            image.fill(color);
            check(image.save(QDir(rootPath).filePath(name), "PNG"),
                  "write refresh image");
        };
        auto writeCsd = [&](const QString& type, const QString& extra) {
            const QString xml = QStringLiteral(
                "<GameFile>\n  <PropertyGroup Type=\"%1\" %2/>\n</GameFile>\n")
                .arg(type, extra);
            check(writeFile(QDir(rootPath).filePath(QStringLiteral("b.csd")),
                            xml.toUtf8()), "write refresh csd");
        };
        auto atlasXml = [&](const QString& imagePath) {
            return csiXml(imagePath).toUtf8();
        };
        auto iconHasBadge = [](const QIcon& icon) {
            const QImage image = icon.pixmap(QSize(16, 16), 2.0).toImage();
            if (image.isNull()) return false;
            // The badge occupies the top-left corner at any returned resolution.
            const int x0 = image.width() / 10;
            const int x1 = std::max(x0 + 1, image.width() * 2 / 5);
            const int y0 = image.height() / 10;
            const int y1 = std::max(y0 + 1, image.height() * 2 / 5);
            for (int y = y0; y < y1; ++y) {
                for (int x = x0; x < x1; ++x) {
                    const QColor c = image.pixelColor(x, y);
                    if (c.blue() > 180 && c.red() > 120 && c.green() < 170) return true;
                }
            }
            return false;
        };
        auto iconImage = [](const QIcon& icon) {
            return icon.pixmap(QSize(16, 16), 2.0).toImage();
        };

        writeImage(QStringLiteral("a.png"), QColor(255, 0, 0), 8);
        writeImage(QStringLiteral("c.png"), QColor(0, 0, 255), 8);
        writeImage(QStringLiteral("d.png"), QColor(255, 255, 0), 6);
        writeCsd(QStringLiteral("Scene"), QString());
        check(writeFile(QDir(rootPath).filePath(QStringLiteral("atlas.csi")),
                        atlasXml(QStringLiteral("a.png"))),
              "write initial refresh atlas");

        csdstudio::app::ResourcePanel refreshPanel;
        refreshPanel.resize(280, 200);
        refreshPanel.show();
        refreshPanel.setRootPath(rootPath);
        QTreeView* refreshView = refreshPanel.findChild<QTreeView*>();
        check(refreshView != nullptr, "refresh tree view exists");
        if (refreshView) {
            const QString refreshRootName = QFileInfo(rootPath).fileName();
            auto refreshRoot = [&]() { return workspaceRootRow(refreshView, refreshRootName); };
            auto rowOf = [&](const QString& name) {
                return rowForName(refreshView->model(), refreshRoot(), name);
            };
            check(waitFor([&]() {
                QAbstractItemModel* m = refreshView->model();
                return m && refreshRoot().isValid() &&
                       rowForName(m, refreshRoot(), QStringLiteral("a.png")) >= 0 &&
                       rowForName(m, refreshRoot(), QStringLiteral("d.png")) >= 0 &&
                       rowForName(m, refreshRoot(), QStringLiteral("atlas.csi")) >= 0;
            }), "initial refresh fixture is listed");

            auto iconFor = [&](const QString& name) {
                const int row = rowOf(name);
                if (row < 0) return QIcon();
                return refreshView->model()
                    ->data(refreshView->model()->index(row, 0, refreshRoot()),
                           Qt::DecorationRole)
                    .value<QIcon>();
            };
            auto tooltipFor = [&](const QString& name) {
                const int row = rowOf(name);
                if (row < 0) return QString();
                return refreshView->model()
                    ->data(refreshView->model()->index(row, 0, refreshRoot()),
                           Qt::ToolTipRole)
                    .toString();
            };

            check(iconHasBadge(iconFor(QStringLiteral("a.png"))),
                  "initial atlas marker points at a.png");
            check(tooltipFor(QStringLiteral("b.csd")).contains(QStringLiteral("场景")),
                  "initial csd type is Scene");

            // Mutate every kind of dependency behind the model's back, then refresh
            // synchronously before the watcher can deliver its own update.
            check(QFile::remove(QDir(rootPath).filePath(QStringLiteral("a.png"))),
                  "remove a.png before refresh");
            writeImage(QStringLiteral("a.png"), QColor(0, 255, 0), 12);
            check(QFile::remove(QDir(rootPath).filePath(QStringLiteral("b.csd"))),
                  "remove b.csd before refresh");
            writeCsd(QStringLiteral("Layer"), QStringLiteral("Version=\"3.10.0.0\""));
            check(QFile::remove(QDir(rootPath).filePath(QStringLiteral("atlas.csi"))),
                  "remove atlas.csi before refresh");
            check(writeFile(QDir(rootPath).filePath(QStringLiteral("atlas.csi")),
                            atlasXml(QStringLiteral("c.png"))),
                  "rewrite atlas to c.png");
            refreshPanel.refresh();

            check(waitFor([&]() {
                QAbstractItemModel* m = refreshView->model();
                return m && refreshRoot().isValid() &&
                       rowForName(m, refreshRoot(), QStringLiteral("a.png")) >= 0 &&
                       rowForName(m, refreshRoot(), QStringLiteral("c.png")) >= 0;
            }), "refresh keeps the tree populated");
            check(tooltipFor(QStringLiteral("b.csd")).contains(QStringLiteral("图层")),
                  "refresh re-reads the csd type");
            check(!iconHasBadge(iconFor(QStringLiteral("a.png"))),
                  "refresh drops the stale a.png atlas marker");
            check(iconHasBadge(iconFor(QStringLiteral("c.png"))),
                  "refresh moves the atlas marker to c.png");
            const QImage aIcon = iconImage(iconFor(QStringLiteral("a.png")));
            const QImage dIcon = iconImage(iconFor(QStringLiteral("d.png")));
            check(!aIcon.isNull() && aIcon == dIcon,
                  "all image rows use one generic picture icon");
        }
    }

    // TexturePacker .plist atlases must be expandable in QTreeView to show their loose
    // frames, while non-atlas .plist files (e.g. particle configs) remain leaf rows.
    QTemporaryDir plistDir;
    check(plistDir.isValid(), "plist temp dir");
    if (plistDir.isValid()) {
        const QDir pRoot(plistDir.path());
        check(pRoot.mkpath(QStringLiteral("images")), "create plist images dir");
        const QByteArray atlasPlist = QByteArrayLiteral(
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<!DOCTYPE plist PUBLIC \"-//Apple Computer//DTD PLIST 1.0//EN\" "
            "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
            "<plist version=\"1.0\">\n"
            "<dict>\n"
            "  <key>frames</key>\n"
            "  <dict>\n"
            "    <key>icon_b.png</key>\n"
            "    <dict>\n"
            "      <key>frame</key><string>{{0,0},{16,16}}</string>\n"
            "      <key>offset</key><string>{0,0}</string>\n"
            "      <key>rotated</key><false/>\n"
            "      <key>sourceSize</key><string>{16,16}</string>\n"
            "    </dict>\n"
            "    <key>icon_a.png</key>\n"
            "    <dict>\n"
            "      <key>frame</key><string>{{16,0},{32,24}}</string>\n"
            "      <key>offset</key><string>{0,0}</string>\n"
            "      <key>rotated</key><false/>\n"
            "      <key>sourceSize</key><string>{32,24}</string>\n"
            "    </dict>\n"
            "  </dict>\n"
            "  <key>metadata</key>\n"
            "  <dict>\n"
            "    <key>format</key><integer>2</integer>\n"
            "    <key>realTextureFileName</key><string>ui.png</string>\n"
            "  </dict>\n"
            "</dict>\n"
            "</plist>\n");
        const QByteArray particlePlist = QByteArrayLiteral(
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<plist version=\"1.0\"><dict>"
            "<key>maxParticles</key><real>100</real>"
            "</dict></plist>\n");
        QImage atlasSheet(48, 24, QImage::Format_ARGB32_Premultiplied);
        atlasSheet.fill(Qt::transparent);
        {
            QPainter sheetPainter(&atlasSheet);
            sheetPainter.fillRect(QRect(0, 0, 16, 16), QColor(30, 90, 240));   // icon_b.png = blue
            sheetPainter.fillRect(QRect(16, 0, 32, 24), QColor(235, 45, 45));  // icon_a.png = red
        }
        check(atlasSheet.save(pRoot.filePath(QStringLiteral("images/ui.png")), "PNG"),
              "write atlas sheet png");
        check(writeFile(pRoot.filePath(QStringLiteral("images/ui.plist")), atlasPlist),
              "write atlas plist");
        check(writeFile(pRoot.filePath(QStringLiteral("images/particle.plist")), particlePlist),
              "write particle plist");

        csdstudio::app::ResourcePanel plistPanel;
        plistPanel.resize(320, 400);
        plistPanel.show();
        plistPanel.setRootPath(plistDir.path());
        QTreeView* plistView = plistPanel.findChild<QTreeView*>();
        check(plistView != nullptr, "plist tree view exists");
        if (plistView) {
            const QString plistRootName = QFileInfo(plistDir.path()).fileName();
            auto plistRoot = [&]() { return workspaceRootRow(plistView, plistRootName); };
            check(waitFor([&]() {
                QAbstractItemModel* m = plistView->model();
                return m && plistRoot().isValid() &&
                       rowForName(m, plistRoot(), QStringLiteral("images")) >= 0;
            }), "images folder listed for plist test");
            QAbstractItemModel* m = plistView->model();
            auto currentImagesIdx = [&]() {
                const int row = rowForName(m, plistRoot(), QStringLiteral("images"));
                return row >= 0 ? m->index(row, 0, plistRoot()) : QModelIndex();
            };
            {
                const QModelIndex imgIdx = currentImagesIdx();
                plistView->expand(imgIdx);
                if (m->canFetchMore(imgIdx)) m->fetchMore(imgIdx);
            }
            const bool plistsListed = waitFor([&]() {
                const QModelIndex imgIdx = currentImagesIdx();
                if (!imgIdx.isValid()) return false;
                if (m->canFetchMore(imgIdx)) m->fetchMore(imgIdx);
                return rowForName(m, imgIdx, QStringLiteral("ui.plist")) >= 0 &&
                       rowForName(m, imgIdx, QStringLiteral("particle.plist")) >= 0;
            });
            check(plistsListed, "plist files listed under images folder");

            const QModelIndex imgIdx = currentImagesIdx();
            const int atlasRow =
                imgIdx.isValid() ? rowForName(m, imgIdx, QStringLiteral("ui.plist")) : -1;
            const int particleRow =
                imgIdx.isValid() ? rowForName(m, imgIdx, QStringLiteral("particle.plist")) : -1;
            QModelIndex atlasIdx =
                atlasRow >= 0 ? m->index(atlasRow, 0, imgIdx) : QModelIndex();
            const QModelIndex particleIdx =
                particleRow >= 0 ? m->index(particleRow, 0, imgIdx) : QModelIndex();

            check(!(m->flags(atlasIdx) & Qt::ItemNeverHasChildren),
                  "atlas plist clears Qt::ItemNeverHasChildren so QTreeView shows expand arrow");
            check(m->hasChildren(atlasIdx), "atlas plist reports hasChildren");
            check(m->flags(particleIdx) & Qt::ItemNeverHasChildren,
                  "non-atlas particle plist keeps Qt::ItemNeverHasChildren");
            check(!m->hasChildren(particleIdx), "non-atlas particle plist has no children");

            // A delayed sort can emit layoutChanged while events are processed, which
            // invalidates an index captured earlier. Resolve the row inside the wait
            // loop and expand again, otherwise expand() lands on a stale index.
            auto currentAtlasIdx = [&]() {
                const QModelIndex images = currentImagesIdx();
                if (!images.isValid()) return QModelIndex();
                const int row = rowForName(m, images, QStringLiteral("ui.plist"));
                return row >= 0 ? m->index(row, 0, images) : QModelIndex();
            };
            plistView->expand(currentAtlasIdx());
            check(waitFor([&]() {
                      const QModelIndex now = currentAtlasIdx();
                      if (!now.isValid()) return false;
                      if (!plistView->isExpanded(now)) plistView->expand(now);
                      return plistView->isExpanded(now) && m->rowCount(now) == 2;
                  }),
                  "atlas plist expands in QTreeView");
            atlasIdx = currentAtlasIdx();
            check(atlasIdx.isValid() && m->rowCount(atlasIdx) == 2,
                  "atlas plist exposes both frames");
            if (m->rowCount(atlasIdx) == 2) {
                const QModelIndex frame0 = m->index(0, 0, atlasIdx);
                const QModelIndex frame1 = m->index(1, 0, atlasIdx);
                check(m->data(frame0).toString() == QStringLiteral("icon_a.png") &&
                          m->data(frame1).toString() == QStringLiteral("icon_b.png"),
                      "atlas frames are sorted by name");
                check(!plistView->visualRect(frame0).isEmpty(),
                      "expanded atlas frame row is laid out in QTreeView");
                check(m->parent(frame0) == atlasIdx, "atlas frame parent maps back to plist");

                // Each expanded frame row must render its cropped thumbnail from ui.png.
                const QImage thumb0 = m->data(frame0, Qt::DecorationRole)
                                          .value<QIcon>()
                                          .pixmap(QSize(16, 16), 2.0)
                                          .toImage();
                const QImage thumb1 = m->data(frame1, Qt::DecorationRole)
                                          .value<QIcon>()
                                          .pixmap(QSize(16, 16), 2.0)
                                          .toImage();
                const QColor c0 = thumb0.pixelColor(thumb0.width() / 2, thumb0.height() / 2);
                const QColor c1 = thumb1.pixelColor(thumb1.width() / 2, thumb1.height() / 2);
                check(c0.red() > 200 && c0.blue() < 80,
                      "frame0 thumbnail renders cropped red frame from atlas texture");
                check(c1.blue() > 200 && c1.red() < 80,
                      "frame1 thumbnail renders cropped blue frame from atlas texture");

                // Hovering an expanded frame row must show the enlarged frame preview.
                const QRect frameRect = plistView->visualRect(frame0);
                if (!frameRect.isEmpty()) {
                    const QPoint fPos = frameRect.center();
                    QHelpEvent help(QEvent::ToolTip, fPos,
                                    plistView->viewport()->mapToGlobal(fPos));
                    QApplication::sendEvent(plistView->viewport(), &help);
                    auto* hoverFrame = plistPanel.findChild<QFrame*>(
                        QStringLiteral("resourceHoverPreview"));
                    auto* hoverImage = plistPanel.findChild<QLabel*>(
                        QStringLiteral("resourceHoverImage"));
                    auto* hoverCaption = plistPanel.findChild<QLabel*>(
                        QStringLiteral("resourceHoverCaption"));
                    check(hoverFrame && hoverFrame->isVisible(),
                          "hovering an atlas frame shows enlarged preview");
                    check(hoverImage && !hoverImage->pixmap().isNull(),
                          "atlas frame hover preview displays cropped frame image");
                    check(hoverCaption &&
                              hoverCaption->text().contains(QStringLiteral("icon_a.png")) &&
                              hoverCaption->text().contains(QStringLiteral("images/ui.plist")),
                          "atlas frame hover caption includes frame name and plist");
                    QEvent leave(QEvent::Leave);
                    QApplication::sendEvent(plistView->viewport(), &leave);

                    // Double-clicking an expanded frame opens the non-modal ImageViewerDialog.
                    emit plistView->doubleClicked(frame0);
                    QCoreApplication::processEvents();
                    int openViewers = 0;
                    csdstudio::app::ImageViewerDialog* frameViewer = nullptr;
                    for (QWidget* w : QApplication::topLevelWidgets()) {
                        if (auto* v = qobject_cast<csdstudio::app::ImageViewerDialog*>(w)) {
                            if (v->isVisible()) {
                                ++openViewers;
                                frameViewer = v;
                            }
                        }
                    }
                    check(openViewers == 1 && frameViewer && frameViewer->hasImage(),
                          "double-clicking an atlas frame opens ImageViewerDialog with image");
                    // The copy action puts the full image on the clipboard.
                    if (frameViewer) {
                        QGuiApplication::clipboard()->clear();
                        check(frameViewer->copyImage() &&
                                  !QGuiApplication::clipboard()->image().isNull(),
                              "ImageViewerDialog copies the image to the clipboard");
                    }
                    // Double-clicking the same frame reuses the existing viewer window.
                    emit plistView->doubleClicked(frame0);
                    QCoreApplication::processEvents();
                    int openAfterSecond = 0;
                    for (QWidget* w : QApplication::topLevelWidgets()) {
                        if (auto* v = qobject_cast<csdstudio::app::ImageViewerDialog*>(w)) {
                            if (v->isVisible()) ++openAfterSecond;
                        }
                    }
                    check(openAfterSecond == 1,
                          "double-clicking the same atlas frame reuses existing viewer");
                    if (frameViewer) frameViewer->close();
                }

                QMimeData* mime = m->mimeData({frame0});
                check(mime != nullptr, "atlas frame produces drag mime data");
                if (mime) {
                    csdstudio::app::AtlasFrameDragPayload payload;
                    const bool decoded =
                        csdstudio::app::decodeAtlasFrameDragPayload(mime, &payload);
                    check(decoded, "atlas frame drag payload decodes");
                    check(payload.plistPath == QStringLiteral("images/ui.plist"),
                          "atlas frame payload carries relative plist path");
                    check(payload.frameName == QStringLiteral("icon_a.png"),
                          "atlas frame payload carries frame name");
                    check(payload.sourceSize == QSize(32, 24),
                          "atlas frame payload carries sourceSize");
                    delete mime;
                }
            }
        }
    }

    // A manual refresh rebuilds the models from scratch. The viewport must stay on
    // the row the user was looking at instead of snapping back to the top.
    QTemporaryDir scrollDir;
    check(scrollDir.isValid(), "scroll temp dir");
    if (scrollDir.isValid()) {
        const QDir sRoot(scrollDir.path());
        for (int i = 0; i < 60; ++i) {
            const QString name = QStringLiteral("file_%1.png").arg(i, 2, 10, QLatin1Char('0'));
            check(writeFile(sRoot.filePath(name)), "write scroll fixture file");
        }

        csdstudio::app::ResourcePanel scrollPanel;
        scrollPanel.resize(280, 200);
        scrollPanel.show();
        scrollPanel.setRootPath(scrollDir.path());
        QTreeView* scrollView = scrollPanel.findChild<QTreeView*>();
        check(scrollView != nullptr, "scroll tree view exists");
        if (scrollView) {
            const QString scrollRootName = QFileInfo(scrollDir.path()).fileName();
            auto scrollRoot = [&]() { return workspaceRootRow(scrollView, scrollRootName); };
            check(waitFor([&]() {
                QAbstractItemModel* m = scrollView->model();
                return m && scrollRoot().isValid() && m->rowCount(scrollRoot()) == 60;
            }, 15000), "scroll fixture is fully listed");
            QPointer<QAbstractItemModel> before = scrollView->model();
            const QModelIndex rootBefore = scrollRoot();
            QScrollBar* bar = scrollView->verticalScrollBar();
            check(bar && bar->maximum() > 0, "scroll fixture overflows the viewport");
            if (bar && bar->maximum() > 0) {
                // Scroll a few rows down and remember the top visible row.
                bar->setValue(bar->maximum() / 2);
                QCoreApplication::processEvents();
                const QModelIndex topBefore = scrollView->indexAt(QPoint(2, 2));
                check(topBefore.isValid(), "scrolled tree has a top visible row");
                const QString topName = before->data(topBefore).toString();
                const int valueBefore = bar->value();

                scrollPanel.refresh();
                // The rebuilt model loads asynchronously; the position is restored as
                // the rows arrive (plus a deferred fallback).
                check(waitFor([&]() {
                    QAbstractItemModel* m = scrollView->model();
                    if (!m || m == before.data()) return false;
                    const QModelIndex rootNow = workspaceRootRow(scrollView, scrollRootName);
                    if (!rootNow.isValid() || m->rowCount(rootNow) != 60) return false;
                    QCoreApplication::processEvents();
                    const QModelIndex topNow = scrollView->indexAt(QPoint(2, 2));
                    return topNow.isValid() && m->data(topNow).toString() == topName;
                }, 15000), "refresh keeps the top visible row");
                check(std::abs(scrollView->verticalScrollBar()->value() - valueBefore) <=
                          scrollView->verticalScrollBar()->singleStep() * 2,
                      "refresh keeps the scrollbar near its previous position");
            }
        }
    }

    QTemporaryDir dupDir;
    check(dupDir.isValid(), "duplicate temp dir");
    if (dupDir.isValid()) {
        const QDir dupRoot(dupDir.path());
        const QByteArray body("same-csd-bytes");
        const QString source = dupRoot.filePath(QStringLiteral("Dialog.csd"));
        check(writeFile(source, body), "write source csd");
        QString error;
        const QString first = csdstudio::app::duplicateCsdFile(source, &error);
        check(first == dupRoot.filePath(QStringLiteral("Dialog_0.csd")),
              "first copy is named _0");
        QFile copied(first);
        check(copied.open(QIODevice::ReadOnly) && copied.readAll() == body,
              "copy keeps the same bytes");
        const QString second = csdstudio::app::duplicateCsdFile(source, &error);
        check(second == dupRoot.filePath(QStringLiteral("Dialog_1.csd")),
              "second copy skips the existing _0 name");
        check(csdstudio::app::duplicateCsdFile(dupRoot.filePath(QStringLiteral("missing.png")),
                                               &error)
                  .isEmpty(),
              "non-csd files are not copied");
    }

    QTemporaryDir unsavedDir;
    check(unsavedDir.isValid(), "unsaved duplicate temp dir");
    if (unsavedDir.isValid()) {
        const QDir unsavedRoot(unsavedDir.path());
        const QString source = unsavedRoot.filePath(QStringLiteral("Dialog.csd"));
        check(writeFile(source, QByteArray("disk-bytes")), "write unsaved source csd");
        csdstudio::app::ResourcePanel unsavedPanel;
        unsavedPanel.resize(360, 480);
        unsavedPanel.show();
        bool allowCopy = false;
        QObject::connect(&unsavedPanel, &csdstudio::app::ResourcePanel::aboutToDuplicateCsd,
                         &unsavedPanel, [&](const QString& path, bool* proceed) {
                             if (!allowCopy) {
                                 if (proceed) *proceed = false;
                                 return;
                             }
                             check(writeFile(path, QByteArray("session-bytes")),
                                   "save editor bytes before copy");
                         });
        unsavedPanel.setRootPath(unsavedDir.path());
        QTreeView* unsavedView = unsavedPanel.findChild<QTreeView*>();
        check(unsavedView != nullptr, "unsaved duplicate tree exists");
        if (unsavedView) {
            const QString unsavedRootName = QFileInfo(unsavedDir.path()).fileName();
            auto unsavedWs = [&]() { return workspaceRootRow(unsavedView, unsavedRootName); };
            check(waitFor([&]() {
                QAbstractItemModel* m = unsavedView->model();
                return m && unsavedWs().isValid() &&
                       rowForName(m, unsavedWs(), QStringLiteral("Dialog.csd")) >= 0;
            }), "unsaved source csd is listed");
            QAbstractItemModel* m = unsavedView->model();
            const int row = rowForName(m, unsavedWs(), QStringLiteral("Dialog.csd"));
            const QModelIndex fileIdx = m->index(row, 0, unsavedWs());
            unsavedView->setCurrentIndex(fileIdx);
            unsavedView->scrollTo(fileIdx);
            check(waitFor([&]() { return unsavedView->visualRect(fileIdx).isValid(); }),
                  "unsaved source csd is visible");
            const QPoint pos = unsavedView->visualRect(fileIdx).center();
            triggerCopyFileAction(unsavedView, pos);
            check(!QFileInfo::exists(unsavedRoot.filePath(QStringLiteral("Dialog_0.csd"))),
                  "failed save aborts the copy");
            allowCopy = true;
            triggerCopyFileAction(unsavedView, pos);
            check(waitFor([&]() {
                      return QFileInfo::exists(unsavedRoot.filePath(QStringLiteral("Dialog_0.csd")));
                  }), "copy appears after the editor is saved");
            QFile copied(unsavedRoot.filePath(QStringLiteral("Dialog_0.csd")));
            check(copied.open(QIODevice::ReadOnly) && copied.readAll() == QByteArray("session-bytes"),
                  "copy includes the saved editor bytes");
        }
    }

    QTemporaryDir selectDir;
    check(selectDir.isValid(), "duplicate selection temp dir");
    if (selectDir.isValid()) {
        const QDir selectRoot(selectDir.path());
        check(writeFile(selectRoot.filePath(QStringLiteral("Dialog.csd")),
                        QByteArray("select-me")),
              "write csd to select after copy");
        csdstudio::app::ResourcePanel selectPanel;
        selectPanel.resize(360, 480);
        selectPanel.show();
        selectPanel.setRootPath(selectDir.path());
        QTreeView* selectView = selectPanel.findChild<QTreeView*>();
        check(selectView != nullptr, "duplicate selection tree exists");
        if (selectView) {
            const QString selectRootName = QFileInfo(selectDir.path()).fileName();
            auto selectWs = [&]() { return workspaceRootRow(selectView, selectRootName); };
            check(waitFor([&]() {
                QAbstractItemModel* m = selectView->model();
                return m && selectWs().isValid() &&
                       rowForName(m, selectWs(), QStringLiteral("Dialog.csd")) >= 0;
            }), "source csd is listed before copy");
            QAbstractItemModel* m = selectView->model();
            const int row = rowForName(m, selectWs(), QStringLiteral("Dialog.csd"));
            const QModelIndex fileIdx = m->index(row, 0, selectWs());
            selectView->setCurrentIndex(fileIdx);
            selectView->scrollTo(fileIdx);
            check(waitFor([&]() { return selectView->visualRect(fileIdx).isValid(); }),
                  "source csd is visible before copy");
            const QPoint pos = selectView->visualRect(fileIdx).center();
            // The menu runs its own event loop, so keep looking until it is up.
            // Closing it when the action is missing keeps a missed click from hanging.
            // The menu runs its own event loop. Triggering the action does not
            // dismiss it, so close the popup afterwards or the test waits forever.
            QTimer popupTimer;
            QObject::connect(&popupTimer, &QTimer::timeout, selectView, [selectView, &popupTimer]() {
                auto* popup = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                if (!popup) return;
                popupTimer.stop();
                for (QAction* action : popup->actions()) {
                    if (!action->text().contains(QStringLiteral("复制文件"))) continue;
                    action->trigger();
                    break;
                }
                popup->close();
            });
            popupTimer.start(0);
            emit selectView->customContextMenuRequested(pos);
            popupTimer.stop();
            check(waitFor([&]() {
                      return currentName(selectView) == QStringLiteral("Dialog_0.csd");
                  }, 15000),
                  "selection moves to the copied csd");
        }
    }

    QTemporaryDir locateDir;
    check(locateDir.isValid(), "locate temp dir");
    if (locateDir.isValid()) {
        const QDir locateRoot(locateDir.path());
        // Enough collapsed siblings that the target starts well below the viewport.
        // The first load lays those rows out after the initial scroll.
        bool padsOk = true;
        for (int i = 0; i < 40 && padsOk; ++i) {
            const QString name = QStringLiteral("pad_%1").arg(i, 2, 10, QLatin1Char('0'));
            padsOk = locateRoot.mkpath(name) &&
                     writeFile(locateRoot.filePath(name + QStringLiteral("/x.txt")));
        }
        check(padsOk, "create padding folders");
        check(locateRoot.mkpath(QStringLiteral("zzz/dialog")), "create nested locate folders");
        const QString located =
            locateRoot.filePath(QStringLiteral("zzz/dialog/Dialog.csd"));
        check(writeFile(located, QByteArray("locate-me")), "write nested csd");
        csdstudio::app::ResourcePanel locatePanel;
        locatePanel.resize(320, 240);
        locatePanel.show();
        locatePanel.setRootPath(locateDir.path());
        QTreeView* locateView = locatePanel.findChild<QTreeView*>();
        check(locateView != nullptr, "locate tree exists");
        if (locateView) {
            const QString locateRootName = QFileInfo(locateDir.path()).fileName();
            auto locateWs = [&]() { return workspaceRootRow(locateView, locateRootName); };
            check(waitFor([&]() { return locateWs().isValid(); }), "locate workspace row exists");
            locateView->collapse(locateWs());
            check(locatePanel.locateFile(located), "locateFile accepts the nested csd");
            check(waitFor([&]() {
                      return currentName(locateView) == QStringLiteral("Dialog.csd");
                  }, 15000),
                  "locate selects the nested csd");
            QAbstractItemModel* m = locateView->model();
            const int folderRow = rowForName(m, locateWs(), QStringLiteral("zzz"));
            const QModelIndex folderIdx =
                folderRow >= 0 ? m->index(folderRow, 0, locateWs()) : QModelIndex();
            const int dialogRow =
                folderIdx.isValid() ? rowForName(m, folderIdx, QStringLiteral("dialog")) : -1;
            const QModelIndex dialogIdx =
                dialogRow >= 0 ? m->index(dialogRow, 0, folderIdx) : QModelIndex();
            check(folderIdx.isValid() && locateView->isExpanded(folderIdx), "locate expands zzz");
            check(dialogIdx.isValid() && locateView->isExpanded(dialogIdx),
                  "locate expands dialog");
            QElapsedTimer inViewFor;
            bool inView = false;
            check(waitFor([&]() {
                      const QRect rect = locateView->visualRect(locateView->currentIndex());
                      const bool visible =
                          currentName(locateView) == QStringLiteral("Dialog.csd") &&
                          rect.isValid() && locateView->viewport()->rect().intersects(rect);
                      if (!visible) {
                          inView = false;
                          return false;
                      }
                      if (!inView) {
                          inView = true;
                          inViewFor.start();
                          return false;
                      }
                      // A scroll that lands early and then jumps away must not pass.
                      return inViewFor.elapsed() > 250;
                  }, 15000),
                  "located csd stays inside the viewport");
            QElapsedTimer blink;
            blink.start();
            check(waitFor([&]() {
                      return blink.elapsed() > 700 &&
                             currentName(locateView) == QStringLiteral("Dialog.csd");
                  }, 2000),
                  "selection stays on the csd after blinking");
        }
    }

    if (failures == 0) std::printf("test_resource_panel ok\n");
    return failures == 0 ? 0 : 1;
}
