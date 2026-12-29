// Regression test for atlas editor window pinning and multi-file drops from the
// resource tree (text/uri-list with several local files).

#include "app/atlas/SpriteSheetEditorDialog.h"
#include "core/workspace/WorkspacePaths.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QDropEvent>
#include <QFile>
#include <QImage>
#include <QMimeData>
#include <QPushButton>
#include <QSettings>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QUrl>
#include <cstdio>

using namespace csdstudio::app;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__,   \
                         #cond);                                                       \
            return 1;                                                                  \
        }                                                                              \
    } while (0)

namespace {

bool writeFile(const QString& path, const QString& text) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const QByteArray utf8 = text.toUtf8();
    return file.write(utf8) == utf8.size();
}

QString csiXmlWithImages(const QStringList& imagePaths) {
    QString files;
    for (const QString& path : imagePaths) {
        files += QStringLiteral("      <FilePathData Path=\"%1\" />\n").arg(path);
    }
    return QStringLiteral(
        "<PlistInfoProjectFile>\n"
        "  <PropertyGroup Name=\"Atlas\" Type=\"Plist\" ID=\"atlas-id\" Version=\"3.10.0.0\" />\n"
        "  <Content ExportType=\"Png\" SortAlgorithm=\"MaxRects\" PicturePadding=\"0\" "
        "AllowRotation=\"False\" AllowAnySize=\"False\" AllowTrim=\"False\" "
        "ctype=\"PlistInfoData\">\n"
        "    <ImageFiles>\n"
        "%1"
        "    </ImageFiles>\n"
        "    <MaxSize Width=\"128\" Height=\"128\" />\n"
        "  </Content>\n"
        "</PlistInfoProjectFile>\n")
        .arg(files);
}

QString csiXml(const QString& imagePath) {
    return csiXmlWithImages({imagePath});
}

void writePng(const QString& path, int width, int height, const QColor& color) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QImage image(width, height, QImage::Format_ARGB32_Premultiplied);
    image.fill(color);
    image.save(path, "PNG");
}

class TestSpriteSheetEditorDialog : public SpriteSheetEditorDialog {
public:
    using SpriteSheetEditorDialog::SpriteSheetEditorDialog;
    using SpriteSheetEditorDialog::dropEvent;
};

} // namespace

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("CSDStudioTest"));
    QCoreApplication::setApplicationName(QStringLiteral("SpriteSheetEditorTest"));

    QTemporaryDir dir;
    CHECK(dir.isValid());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
    QSettings().remove(QStringLiteral("atlasEditor/alwaysOnTop"));

    const QString csdRoot = dir.filePath(QStringLiteral("cocosstudio"));
    const QString resRoot = dir.filePath(QStringLiteral("res"));
    CHECK(QDir().mkpath(resRoot));
    CHECK(QDir().mkpath(csdRoot + QStringLiteral("/ui")));

    writePng(csdRoot + QStringLiteral("/ui/a.png"), 32, 16, Qt::green);
    writePng(csdRoot + QStringLiteral("/ui/c.png"), 16, 32, Qt::blue);
    writePng(csdRoot + QStringLiteral("/ui/d.png"), 24, 8, Qt::red);

    const QString csiPath = csdRoot + QStringLiteral("/ui/atlas.csi");
    CHECK(writeFile(csiPath, csiXml(QStringLiteral("ui/a.png"))));

    const csdstudio::core::WorkspacePaths paths(dir.path().toStdString());
    TestSpriteSheetEditorDialog dialog(paths, csiPath, nullptr);
    CHECK(dialog.isValid());

    auto* table = dialog.findChild<QTableWidget*>();
    CHECK(table != nullptr);
    CHECK(table->rowCount() == 1);
    CHECK(table->item(0, 1) != nullptr &&
          table->item(0, 1)->text() == QStringLiteral("32 × 16"));
    // A sprite that fits the atlas shows an empty status cell.
    CHECK(table->columnCount() == 4);
    CHECK(table->item(0, 2) != nullptr);
    CHECK(table->item(0, 2)->text().isEmpty());

    // A clean editor reloads both the .csi contents and the source image dimensions
    // after a directory refresh (the resource tree refresh uses this path).
    writePng(csdRoot + QStringLiteral("/ui/a.png"), 20, 10, Qt::green);
    CHECK(writeFile(csiPath, csiXmlWithImages({QStringLiteral("ui/a.png"),
                                               QStringLiteral("ui/c.png")})));
    dialog.reloadFromDisk();
    CHECK(table->rowCount() == 2);
    CHECK(table->item(0, 1) != nullptr &&
          table->item(0, 1)->text() == QStringLiteral("20 × 10"));

    // Width and height are independent power-of-two choices in the editor.
    auto* widthCombo = dialog.findChild<QComboBox*>(QStringLiteral("atlas-max-width"));
    auto* heightCombo = dialog.findChild<QComboBox*>(QStringLiteral("atlas-max-height"));
    CHECK(widthCombo != nullptr);
    CHECK(heightCombo != nullptr);
    CHECK(widthCombo->currentData().toInt() == 128);
    CHECK(heightCombo->currentData().toInt() == 128);
    widthCombo->setCurrentIndex(widthCombo->findData(512));
    heightCombo->setCurrentIndex(heightCombo->findData(256));
    CHECK(dialog.saveIfDirty());
    {
        QFile saved(csiPath);
        CHECK(saved.open(QIODevice::ReadOnly));
        const QString savedXml = QString::fromUtf8(saved.readAll());
        CHECK(savedXml.contains(QStringLiteral("<MaxSize Width=\"512\" Height=\"256\" />")));
    }

    // Pin toggle must set/clear the always-on-top flag and persist the preference.
    auto* pin = dialog.findChild<QPushButton*>(QStringLiteral("atlas-pin"));
    CHECK(pin != nullptr);
    CHECK(pin->isCheckable());
    const bool initiallyPinned = dialog.windowFlags().testFlag(Qt::WindowStaysOnTopHint);
    CHECK(!initiallyPinned);
    pin->setChecked(true);
    CHECK(dialog.windowFlags().testFlag(Qt::WindowStaysOnTopHint));
    CHECK(QSettings().value(QStringLiteral("atlasEditor/alwaysOnTop")).toBool());
    pin->setChecked(false);
    CHECK(!dialog.windowFlags().testFlag(Qt::WindowStaysOnTopHint));
    CHECK(!QSettings().value(QStringLiteral("atlasEditor/alwaysOnTop")).toBool());

    // Toggling while visible must not hide the editor (flags re-create the window).
    dialog.show();
    QApplication::processEvents();
    CHECK(dialog.isVisible());
    pin->setChecked(true);
    CHECK(dialog.isVisible());
    CHECK(dialog.windowFlags().testFlag(Qt::WindowStaysOnTopHint));
    pin->setChecked(false);
    CHECK(dialog.isVisible());
    CHECK(!dialog.windowFlags().testFlag(Qt::WindowStaysOnTopHint));
    dialog.hide();

    // A drag from the resource tree with two selected files arrives as text/uri-list.
    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile(csdRoot + QStringLiteral("/ui/c.png")),
                  QUrl::fromLocalFile(csdRoot + QStringLiteral("/ui/d.png"))});
    QDropEvent drop(QPointF(20, 20), Qt::CopyAction, &mime, Qt::LeftButton,
                    Qt::NoModifier);
    dialog.dropEvent(&drop);
    CHECK(table->rowCount() == 3);

    // Dropping the same multi-selection again is a no-op (all duplicates).
    QDropEvent duplicate(QPointF(20, 20), Qt::CopyAction, &mime, Qt::LeftButton,
                         Qt::NoModifier);
    dialog.dropEvent(&duplicate);
    CHECK(table->rowCount() == 3);

    // Unsaved edits win: an external .csi rewrite must not discard the three rows.
    CHECK(writeFile(csiPath, csiXml(QStringLiteral("ui/a.png"))));
    dialog.reloadFromDisk();
    CHECK(table->rowCount() == 3);

    // Once saved/clean, the next refresh adopts the on-disk state.
    CHECK(dialog.saveIfDirty());
    CHECK(writeFile(csiPath, csiXml(QStringLiteral("ui/a.png"))));
    dialog.reloadFromDisk();
    CHECK(table->rowCount() == 1);

    // A sprite larger than the atlas bounds is flagged in the "状态" column and
    // drawn in the preview's overflow strip, so it is clear which image did not fit.
    writePng(csdRoot + QStringLiteral("/ui/huge.png"), 200, 200, Qt::yellow);
    const QString overflowCsi = csdRoot + QStringLiteral("/ui/overflow.csi");
    CHECK(writeFile(overflowCsi, csiXml(QStringLiteral("ui/huge.png"))));
    TestSpriteSheetEditorDialog overflow(paths, overflowCsi, nullptr);
    CHECK(overflow.isValid());
    auto* overflowTable = overflow.findChild<QTableWidget*>();
    CHECK(overflowTable != nullptr);
    CHECK(overflowTable->rowCount() == 1);
    CHECK(overflowTable->item(0, 2) != nullptr);
    CHECK(overflowTable->item(0, 2)->text() == QStringLiteral("超出"));

    const QString overflowShot = qEnvironmentVariable("CSDSTUDIO_ATLAS_OVERFLOW_SHOT");
    if (!overflowShot.isEmpty()) {
        overflow.show();
        QApplication::processEvents();
        overflow.grab().save(overflowShot);
    }

    const QString shotPath = qEnvironmentVariable("CSDSTUDIO_ATLAS_SHOT");
    if (!shotPath.isEmpty()) {
        dialog.show();
        QApplication::processEvents();
        dialog.grab().save(shotPath);
    }

    std::printf("test_sprite_sheet_editor passed\n");
    return 0;
}
