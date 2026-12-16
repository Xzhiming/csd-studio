#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QMimeData>
#include <QPushButton>
#include <QRadioButton>
#include <QSlider>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QToolButton>
#include <QWheelEvent>
#include <cassert>
#include <cmath>

#include "app/DragDrop.h"
#include "app/EditorDocument.h"
#include "app/PathUtils.h"
#include "app/atlas/AtlasSourceIndex.h"
#include "app/panels/InspectorPanel.h"
#include "core/workspace/WorkspacePaths.h"
#include "renderer/AssetCache.h"

using namespace csdstudio;

static void replaceImage(const core::WorkspacePaths& paths, const QString& replacement,
                         float oldWidth, float oldHeight) {
    app::EditorDocument doc;
    assert(doc.session().loadFromString(R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Children><AbstractNodeData Name="Sprite" ActionTag="1" ctype="SpriteObjectData">
        <Size X="100" Y="100" />
        <Scale ScaleX="2" ScaleY="2" />
        <FileData Type="Normal" Path="old.png" Plist="" />
      </AbstractNodeData></Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)"));
    doc.session().setNodeSize({0}, oldWidth, oldHeight);
    doc.setSelection({0});
    renderer::AssetCache cache(paths);
    app::InspectorPanel panel(paths, &cache);
    panel.setDocument(&doc);
    QLineEdit* resourceEdit = nullptr;
    for (auto* edit : panel.findChildren<QLineEdit*>()) {
        if (edit->text() == QStringLiteral("old.png")) resourceEdit = edit;
    }
    assert(resourceEdit);
    resourceEdit->setText(replacement);
    assert(QMetaObject::invokeMethod(resourceEdit, "editingFinished", Qt::DirectConnection));
    QApplication::processEvents();
    const auto* node = doc.selectedNode();
    assert(node && node->size.x == 80 && node->size.y == 30);
    assert(node->scale.x == 2 && node->scale.y == 2);
    auto* width = panel.findChild<QLabel*>(QStringLiteral("label_size_w"));
    auto* height = panel.findChild<QLabel*>(QStringLiteral("label_size_h"));
    assert(width && height && width->text() == QStringLiteral("80") && height->text() == QStringLiteral("30"));
    assert(panel.findChild<QDoubleSpinBox*>(QStringLiteral("spin_size_w")) == nullptr);

    // Focus-out without a resource change must preserve a manually edited size.
    assert(doc.session().setNodeSize({0}, 160, 60));
    panel.refreshInspector(true);
    for (auto* edit : panel.findChildren<QLineEdit*>()) {
        if (edit->text() == replacement) {
            assert(QMetaObject::invokeMethod(edit, "editingFinished", Qt::DirectConnection));
            break;
        }
    }
    assert(doc.selectedNode()->size.x == 160 && doc.selectedNode()->size.y == 60);
}

static void testImageViewResetAndScaleAndOpacity(const core::WorkspacePaths& paths) {
    app::EditorDocument doc;
    assert(doc.session().loadFromString(R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Children><AbstractNodeData Name="Img" ActionTag="2" ctype="ImageViewObjectData" Alpha="255">
        <Size X="200" Y="90" />
        <Scale ScaleX="2" ScaleY="1" />
        <FileData Type="Normal" Path="new.png" Plist="" />
      </AbstractNodeData></Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)"));
    doc.setSelection({0});
    renderer::AssetCache cache(paths);
    app::InspectorPanel panel(paths, &cache);
    panel.setDocument(&doc);

    auto* thumb = panel.findChild<QLabel*>(QStringLiteral("label_resource_thumb"));
    assert(thumb && !thumb->pixmap().isNull());
    assert(thumb->width() == 60 && thumb->height() == 60);
    assert(thumb->alignment() == Qt::AlignCenter);
    assert(thumb->pixmap().width() == 60 && thumb->pixmap().height() < 60);
    auto* previewRow = panel.findChild<QWidget*>(QStringLiteral("resource_thumb_row"));
    auto* previewLayout = previewRow ? qobject_cast<QHBoxLayout*>(previewRow->layout()) : nullptr;
    assert(previewLayout && previewLayout->count() == 3);
    assert(previewLayout->itemAt(1)->widget() == thumb);
    assert(previewLayout->stretch(0) > 0 && previewLayout->stretch(2) > 0);

    // 1. ImageView Reset Size restores the texture's natural 80x30 dimensions.
    auto* btnReset = panel.findChild<QPushButton*>(QStringLiteral("btn_reset_size"));
    assert(btnReset && btnReset->isEnabled());
    btnReset->click();
    QApplication::processEvents();
    const auto* node = doc.selectedNode();
    assert(node && node->size.x == 80 && node->size.y == 30);

    // 2. Scale link proportionally updates the opposite axis.
    auto* btnLink = panel.findChild<QToolButton*>(QStringLiteral("btn_scale_link"));
    auto* spSx = panel.findChild<QDoubleSpinBox*>(QStringLiteral("spin_scale_x"));
    auto* spSy = panel.findChild<QDoubleSpinBox*>(QStringLiteral("spin_scale_y"));
    assert(btnLink && spSx && spSy);
    btnLink->setChecked(true);
    spSx->setValue(4.0);
    assert(std::abs(spSy->value() - 2.0) < 1e-4);
    assert(std::abs(doc.selectedNode()->scale.x - 4.0f) < 1e-4f);
    assert(std::abs(doc.selectedNode()->scale.y - 2.0f) < 1e-4f);
    spSy->setValue(1.0);
    assert(std::abs(spSx->value() - 2.0) < 1e-4);
    assert(std::abs(doc.selectedNode()->scale.x - 2.0f) < 1e-4f);
    assert(std::abs(doc.selectedNode()->scale.y - 1.0f) < 1e-4f);

    // 3. Opacity slider and spinbox stay in sync and update Alpha.
    auto* slider = panel.findChild<QSlider*>(QStringLiteral("slider_opacity"));
    auto* spin = panel.findChild<QSpinBox*>(QStringLiteral("spin_opacity"));
    assert(slider && spin && slider->value() == 255 && spin->value() == 255);
    slider->setValue(128);
    assert(spin->value() == 128);
    assert(doc.selectedNode()->alpha == 128);
    spin->setValue(64);
    assert(slider->value() == 64);
    assert(doc.selectedNode()->alpha == 64);
}

static bool presetSelected(const QPushButton* btn) {
    return btn && btn->styleSheet().contains(QStringLiteral("#3d6cb9"));
}

static void testAnchorPresetSelectionRefreshes(const core::WorkspacePaths& paths) {
    app::EditorDocument doc;
    assert(doc.session().loadFromString(R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Children><AbstractNodeData Name="Img" ActionTag="2" ctype="ImageViewObjectData">
        <Size X="80" Y="30" />
      </AbstractNodeData></Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)"));
    doc.setSelection({0});
    renderer::AssetCache cache(paths);
    app::InspectorPanel panel(paths, &cache);
    panel.setDocument(&doc);

    auto* bottomLeft = panel.findChild<QPushButton*>(QStringLiteral("btn_anchor_preset_2_0"));
    auto* topRight = panel.findChild<QPushButton*>(QStringLiteral("btn_anchor_preset_0_2"));
    assert(bottomLeft && topRight);
    assert(presetSelected(bottomLeft));
    assert(!presetSelected(topRight));

    topRight->click();
    // Property edits refresh the inspector in place. The preset highlight has
    // to follow that path, not only a full rebuild when the file is reopened.
    panel.refreshInspector(false);
    assert(std::fabs(doc.selectedNode()->anchorPoint.x - 1.0f) < 1e-4f);
    assert(std::fabs(doc.selectedNode()->anchorPoint.y - 1.0f) < 1e-4f);
    assert(!presetSelected(bottomLeft));
    assert(presetSelected(topRight));
}

static void testExtendedWidgetInspectors(const core::WorkspacePaths& paths) {
    app::EditorDocument doc;
    assert(doc.session().loadFromString(R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Children>
        <AbstractNodeData Name="Bar" ActionTag="10" ctype="LoadingBarObjectData" ProgressInfo="40" ProgressType="Left_To_Right">
          <Size X="200" Y="20" />
          <ImageFileData Type="Normal" Path="new.png" Plist="" />
        </AbstractNodeData>
        <AbstractNodeData Name="Sld" ActionTag="11" ctype="SliderObjectData" PercentInfo="30" DisplayState="True">
          <Size X="200" Y="20" />
          <BackGroundData Type="Normal" Path="new.png" Plist="" />
        </AbstractNodeData>
        <AbstractNodeData Name="Input" ActionTag="12" ctype="TextFieldObjectData" PasswordEnable="False" MaxLengthEnable="False" MaxLengthText="10">
          <Size X="120" Y="24" />
        </AbstractNodeData>
        <AbstractNodeData Name="Box" ActionTag="13" ctype="PanelObjectData" ComboBoxIndex="1" BackColorAlpha="102">
          <Size X="200" Y="200" />
        </AbstractNodeData>
        <AbstractNodeData Name="Label" ActionTag="14" ctype="TextObjectData" FontSize="20" LabelText="Hello" ShadowEnabled="True" ShadowOffsetX="2" ShadowOffsetY="-2">
          <Size X="100" Y="30" />
          <ShadowColor A="255" R="0" G="0" B="0" />
        </AbstractNodeData>
      </Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)"));

    renderer::AssetCache cache(paths);
    app::InspectorPanel panel(paths, &cache);
    panel.setDocument(&doc);

    // LoadingBar: progress slider, direction combo, reset size.
    doc.setSelection({0});
    panel.refreshInspector(true);
    auto* lbSlider = panel.findChild<QSlider*>(QStringLiteral("slider_progress"));
    auto* lbSpin = panel.findChild<QSpinBox*>(QStringLiteral("spin_progress"));
    auto* lbDir = panel.findChild<QComboBox*>(QStringLiteral("combo_progress_type"));
    auto* lbReset = panel.findChild<QPushButton*>(QStringLiteral("btn_reset_size"));
    assert(lbSlider && lbSpin && lbDir && lbReset);
    lbSlider->setValue(75);
    assert(lbSpin->value() == 75 && doc.selectedNode()->progressInfo == 75);
    lbDir->setCurrentIndex(1);
    assert(doc.selectedNode()->loadingBarDirection == "Right_To_Left");
    lbReset->click();
    QApplication::processEvents();
    assert(doc.selectedNode()->size.x == 80 && doc.selectedNode()->size.y == 30);

    // Slider: percent slider & display state radio.
    doc.setSelection({1});
    panel.refreshInspector(true);
    auto* slSlider = panel.findChild<QSlider*>(QStringLiteral("slider_percent"));
    auto* slSpin = panel.findChild<QSpinBox*>(QStringLiteral("spin_percent"));
    auto* rbDisabled = panel.findChild<QRadioButton*>(QStringLiteral("radio_display_disabled"));
    assert(slSlider && slSpin && rbDisabled);
    slSlider->setValue(85);
    assert(slSpin->value() == 85 && doc.selectedNode()->percentInfo == 85);
    rbDisabled->setChecked(true);
    assert(!doc.selectedNode()->displayState);

    // TextField: password & max length toggles.
    doc.setSelection({2});
    panel.refreshInspector(true);
    auto* chkPwd = panel.findChild<QCheckBox*>(QStringLiteral("chk_tf_password"));
    auto* chkLen = panel.findChild<QCheckBox*>(QStringLiteral("chk_tf_max_length"));
    auto* spLen = panel.findChild<QSpinBox*>(QStringLiteral("spin_tf_max_length"));
    assert(chkPwd && chkLen && spLen);
    chkPwd->setChecked(true);
    chkLen->setChecked(true);
    spLen->setValue(24);
    assert(doc.selectedNode()->passwordEnable);
    assert(doc.selectedNode()->maxLengthEnable);
    assert(doc.selectedNode()->maxLengthText == 24);

    // Panel: background opacity slider sync.
    doc.setSelection({3});
    panel.refreshInspector(true);
    auto* bgSlider = panel.findChild<QSlider*>(QStringLiteral("slider_bg_opacity"));
    auto* bgSpin = panel.findChild<QSpinBox*>(QStringLiteral("spin_bg_opacity"));
    assert(bgSlider && bgSpin && bgSlider->value() == 102 && bgSpin->value() == 102);
    bgSlider->setValue(180);
    assert(bgSpin->value() == 180 && doc.selectedNode()->backColorAlpha == 180);

    // Text: shadow X/Y pixel offset spinboxes read and write the CSD attributes.
    doc.setSelection({4});
    panel.refreshInspector(true);
    auto* shX = panel.findChild<QDoubleSpinBox*>(QStringLiteral("spin_shadow_offset_x"));
    auto* shY = panel.findChild<QDoubleSpinBox*>(QStringLiteral("spin_shadow_offset_y"));
    assert(shX && shY);
    assert(std::fabs(shX->value() - 2.0) < 0.001);
    assert(std::fabs(shY->value() + 2.0) < 0.001);
    shX->setValue(6.5);
    shY->setValue(-4.0);
    assert(std::fabs(doc.selectedNode()->shadowOffset.x - 6.5f) < 0.001f);
    assert(std::fabs(doc.selectedNode()->shadowOffset.y + 4.0f) < 0.001f);

    // 可见性 writes VisibleForFrame and leaves the hierarchy eye's Visible alone.
    auto* chkVis = panel.findChild<QCheckBox*>(QStringLiteral("chk_visible"));
    assert(chkVis && chkVis->isChecked());
    chkVis->setChecked(false);
    assert(doc.selectedNode()->visibleForFrame == false);
    assert(doc.selectedNode()->visible);
    const std::string hidden = doc.session().xmlDocument().source();
    const auto action = hidden.find("ActionTag=\"14\"");
    const auto frame = hidden.find("VisibleForFrame=\"False\"");
    const auto font = hidden.find("FontSize=\"20\"");
    assert(action != std::string::npos && frame != std::string::npos && font != std::string::npos);
    assert(action < frame && frame < font);
    assert(hidden.find("Visible=") == std::string::npos);
    chkVis = panel.findChild<QCheckBox*>(QStringLiteral("chk_visible"));
    assert(chkVis && !chkVis->isChecked());
    chkVis->setChecked(true);
    assert(doc.selectedNode()->visibleForFrame);
    assert(doc.session().xmlDocument().source().find("VisibleForFrame") == std::string::npos);
}

static QByteArray atlasPlist(const QString& frameKey) {
    return QByteArray(
               "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
               "<plist version=\"1.0\"><dict>\n"
               "<key>frames</key><dict>\n"
               "  <key>") +
        frameKey.toUtf8() +
        "</key><dict>\n"
        "    <key>frame</key><string>{{0,0},{80,30}}</string>\n"
        "    <key>offset</key><string>{0,0}</string>\n"
        "    <key>rotated</key><false/>\n"
        "    <key>sourceSize</key><string>{80,30}</string>\n"
        "  </dict>\n"
        "</dict>\n"
        "<key>metadata</key><dict>\n"
        "  <key>format</key><integer>2</integer>\n"
        "  <key>textureFileName</key><string>images.png</string>\n"
        "</dict>\n</dict></plist>\n";
}

static bool writeTextFile(const QString& path, const QByteArray& content) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return file.write(content) == content.size();
}

static QLineEdit* resourceEditFor(app::InspectorPanel& panel, const QString& text) {
    for (auto* edit : panel.findChildren<QLineEdit*>()) {
        if (edit->text() == text) return edit;
    }
    return nullptr;
}

// A file packed by a `.csi` must be written as a MarkedSubImage reference, both when
// typed into the path field and when dropped/browsed, instead of a loose Normal path.
static void testAtlasSourceAutoDetection() {
    QTemporaryDir root;
    assert(root.isValid());
    const QString csdRoot = root.filePath(QStringLiteral("cocosstudio"));
    const QString resRoot = root.filePath(QStringLiteral("res"));
    const QString frameKey = QStringLiteral("atlas/images/frame_a.png");

    QImage source(80, 30, QImage::Format_ARGB32);
    source.fill(Qt::blue);
    assert(QDir().mkpath(csdRoot + QStringLiteral("/atlas/images")));
    assert(source.save(csdRoot + QLatin1Char('/') + frameKey));
    assert(writeTextFile(resRoot + QStringLiteral("/atlas/images.plist"), atlasPlist(frameKey)));
    assert(writeTextFile(
        csdRoot + QStringLiteral("/atlas/images.csi"),
        QByteArray("<PlistInfoProjectFile>\n"
                   "  <Content>\n"
                   "    <ImageFiles>\n"
                   "      <FilePathData Path=\"") +
            frameKey.toUtf8() +
            "\" />\n"
            "    </ImageFiles>\n"
            "  </Content>\n"
            "</PlistInfoProjectFile>\n"));

    // Loose image that is not packed by any .csi stays a Normal reference.
    assert(source.save(csdRoot + QStringLiteral("/loose.png")));

    const core::WorkspacePaths paths(pathFromQString(root.path()));
    assert(!paths.csdRoot().empty() && !paths.csbRoot().empty());

    auto loadSpriteDoc = [](app::EditorDocument& doc) {
        assert(doc.session().loadFromString(R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Children><AbstractNodeData Name="Sprite" ActionTag="1" ctype="SpriteObjectData">
        <Size X="100" Y="100" />
        <FileData Type="Normal" Path="old.png" Plist="" />
      </AbstractNodeData></Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)"));
        doc.session().setNodeSize({0}, 100, 100);
        doc.setSelection({0});
    };

    renderer::AssetCache cache(paths);

    // 1. Typing the packed image's path upgrades the reference to MarkedSubImage.
    {
        app::EditorDocument doc;
        loadSpriteDoc(doc);
        app::InspectorPanel panel(paths, &cache);
        panel.setDocument(&doc);
        QLineEdit* edit = resourceEditFor(panel, QStringLiteral("old.png"));
        assert(edit);
        edit->setText(frameKey);
        assert(QMetaObject::invokeMethod(edit, "editingFinished", Qt::DirectConnection));
        QApplication::processEvents();
        const auto* node = doc.selectedNode();
        assert(node);
        assert(node->fileData.type == "MarkedSubImage");
        assert(node->fileData.path == frameKey.toStdString());
        assert(node->fileData.plist == "atlas/images.plist");
        // The sub-image's source size is adopted like a loose texture.
        assert(node->size.x == 80 && node->size.y == 30);
    }

    // 2. Dropping the packed image's file writes the same atlas reference.
    {
        app::EditorDocument doc;
        loadSpriteDoc(doc);
        app::InspectorPanel panel(paths, &cache);
        panel.setDocument(&doc);
        QLineEdit* edit = resourceEditFor(panel, QStringLiteral("old.png"));
        assert(edit);
        QMimeData mime;
        mime.setData(QString::fromLatin1(app::kResourcePathMimeType),
                     (csdRoot + QLatin1Char('/') + frameKey).toUtf8());
        // Qt only delivers a Drop to a widget that accepted the preceding DragEnter.
        // QPoint is used because the QPointF overload only exists since Qt 6.16.
        QT_IGNORE_DEPRECATIONS(
            QDragEnterEvent enter(QPoint(2, 2), Qt::CopyAction, &mime, Qt::LeftButton,
                                  Qt::NoModifier);)
        QCoreApplication::sendEvent(edit, &enter);
        assert(enter.isAccepted());
        QDropEvent drop(QPointF(2, 2), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(edit, &drop);
        QApplication::processEvents();
        const auto* node = doc.selectedNode();
        assert(node);
        assert(node->fileData.type == "MarkedSubImage");
        assert(node->fileData.path == frameKey.toStdString());
        assert(node->fileData.plist == "atlas/images.plist");
        assert(node->size.x == 80 && node->size.y == 30);
    }

    // 2b. Dragging a frame out of an expanded .plist writes that frame reference.
    {
        app::EditorDocument doc;
        loadSpriteDoc(doc);
        app::InspectorPanel panel(paths, &cache);
        panel.setDocument(&doc);
        QLineEdit* edit = resourceEditFor(panel, QStringLiteral("old.png"));
        assert(edit);
        app::AtlasFrameDragPayload payload;
        payload.plistPath = QStringLiteral("atlas/images.plist");
        payload.frameName = frameKey;
        payload.sourceSize = QSize(80, 30);
        QMimeData mime;
        mime.setData(QString::fromLatin1(app::kAtlasFrameMimeType),
                     app::encodeAtlasFrameDragPayload(payload));
        QT_IGNORE_DEPRECATIONS(
            QDragEnterEvent enter(QPoint(2, 2), Qt::CopyAction, &mime, Qt::LeftButton,
                                  Qt::NoModifier);)
        QCoreApplication::sendEvent(edit, &enter);
        assert(enter.isAccepted());
        QDropEvent drop(QPointF(2, 2), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(edit, &drop);
        QApplication::processEvents();
        const auto* node = doc.selectedNode();
        assert(node);
        assert(node->fileData.type == "MarkedSubImage");
        assert(node->fileData.path == frameKey.toStdString());
        assert(node->fileData.plist == "atlas/images.plist");
    }

    // 3. A loose image typed into an atlas-backed node downgrades to Normal.
    {
        app::EditorDocument doc;
        assert(doc.session().loadFromString(R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Children><AbstractNodeData Name="Sprite" ActionTag="1" ctype="SpriteObjectData">
        <Size X="100" Y="100" />
        <FileData Type="MarkedSubImage" Path="atlas/images/frame_a.png" Plist="atlas/images.plist" />
      </AbstractNodeData></Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)"));
        doc.setSelection({0});
        app::InspectorPanel panel(paths, &cache);
        panel.setDocument(&doc);
        QLineEdit* edit = resourceEditFor(panel, QStringLiteral("atlas/images/frame_a.png"));
        assert(edit);
        edit->setText(QStringLiteral("loose.png"));
        assert(QMetaObject::invokeMethod(edit, "editingFinished", Qt::DirectConnection));
        QApplication::processEvents();
        const auto* node = doc.selectedNode();
        assert(node);
        assert(node->fileData.type == "Normal");
        assert(node->fileData.path == "loose.png");
        assert(node->fileData.plist.empty());
    }

    // 4. Plain focus-out on an unchanged atlas frame keeps the reference intact.
    {
        app::EditorDocument doc;
        assert(doc.session().loadFromString(R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Children><AbstractNodeData Name="Sprite" ActionTag="1" ctype="SpriteObjectData">
        <Size X="80" Y="30" />
        <FileData Type="MarkedSubImage" Path="atlas/images/frame_a.png" Plist="atlas/images.plist" />
      </AbstractNodeData></Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)"));
        doc.setSelection({0});
        app::InspectorPanel panel(paths, &cache);
        panel.setDocument(&doc);
        QLineEdit* edit = resourceEditFor(panel, QStringLiteral("atlas/images/frame_a.png"));
        assert(edit);
        assert(QMetaObject::invokeMethod(edit, "editingFinished", Qt::DirectConnection));
        QApplication::processEvents();
        const auto* node = doc.selectedNode();
        assert(node);
        assert(node->fileData.type == "MarkedSubImage");
        assert(node->fileData.path == "atlas/images/frame_a.png");
        assert(node->fileData.plist == "atlas/images.plist");
    }

    // 5. Dropping the image file on the canvas uses the same atlas detection: the
    //    Sprite's FileData must be a sub-image reference, not a loose path.
    {
        core::ResourceSpec packed;
        assert(app::resourceSpecForImageFile(paths, csdRoot + QLatin1Char('/') + frameKey,
                                             QString(), &packed));
        assert(packed.type == "MarkedSubImage");
        assert(packed.path == frameKey.toStdString());
        assert(packed.plist == "atlas/images.plist");

        core::ResourceSpec loose;
        assert(app::resourceSpecForImageFile(paths, csdRoot + QStringLiteral("/loose.png"),
                                             QString(), &loose));
        assert(loose.type == "Normal");
        assert(loose.path == "loose.png");
        assert(loose.plist.empty());

        // A non-image file is rejected.
        core::ResourceSpec text;
        assert(writeTextFile(csdRoot + QStringLiteral("/notes.txt"), "hello"));
        assert(!app::resourceSpecForImageFile(paths, csdRoot + QStringLiteral("/notes.txt"),
                                              QString(), &text));
    }
}

static void clickThumb(QLabel* thumb) {
    const QPoint pos(thumb->width() / 2, thumb->height() / 2);
    const QPoint global = thumb->mapToGlobal(pos);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(pos), QPointF(global), Qt::LeftButton,
                      Qt::LeftButton, Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(pos), QPointF(global), Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(thumb, &press);
    QApplication::sendEvent(thumb, &release);
}

static void testResourceThumbLocate(const core::WorkspacePaths& paths, const QString& imageFile) {
    QString located;
    auto connectLocate = [&](app::InspectorPanel& panel) {
        located.clear();
        QObject::connect(&panel, &app::InspectorPanel::locateResourceRequested, &panel,
                         [&](const QString& path) { located = path; });
    };

    {
        app::EditorDocument doc;
        assert(doc.session().loadFromString(R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Children><AbstractNodeData Name="Img" ActionTag="2" ctype="ImageViewObjectData">
        <Size X="80" Y="30" />
        <FileData Type="Normal" Path="new.png" Plist="" />
      </AbstractNodeData></Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)"));
        doc.setSelection({0});
        renderer::AssetCache cache(paths);
        app::InspectorPanel panel(paths, &cache);
        panel.setDocument(&doc);
        connectLocate(panel);
        auto* thumb = panel.findChild<QLabel*>(QStringLiteral("label_resource_thumb"));
        assert(thumb && thumb->cursor().shape() == Qt::PointingHandCursor);
        clickThumb(thumb);
        assert(QFileInfo(located).canonicalFilePath() ==
               QFileInfo(imageFile).canonicalFilePath());
    }

    {
        app::EditorDocument doc;
        assert(doc.session().loadFromString(R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Children><AbstractNodeData Name="Sprite" ActionTag="1" ctype="SpriteObjectData">
        <Size X="80" Y="30" />
        <FileData Type="MarkedSubImage" Path="new.png" Plist="atlas/images.plist" />
      </AbstractNodeData></Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)"));
        doc.setSelection({0});
        const QString plistFile = QFileInfo(imageFile).dir().filePath(QStringLiteral("atlas/images.plist"));
        assert(writeTextFile(plistFile, atlasPlist(QStringLiteral("new.png"))));
        renderer::AssetCache cache(paths);
        app::InspectorPanel panel(paths, &cache);
        panel.setDocument(&doc);
        connectLocate(panel);
        auto* thumb = panel.findChild<QLabel*>(QStringLiteral("label_resource_thumb"));
        assert(thumb);
        clickThumb(thumb);
        assert(QFileInfo(located).canonicalFilePath() ==
               QFileInfo(plistFile).canonicalFilePath());
        assert(!located.endsWith(QStringLiteral("new.png")));
    }
}

static void sendWheel(QWidget* widget, int angleY) {
    QWheelEvent wheel(QPointF(4, 4), widget->mapToGlobal(QPoint(4, 4)), QPoint(), QPoint(0, angleY),
                      Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(widget, &wheel);
}

static void testWheelDoesNotEditUntilFocused(const core::WorkspacePaths& paths) {
    app::EditorDocument doc;
    assert(doc.session().loadFromString(R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Children><AbstractNodeData Name="Img" ActionTag="2" ctype="ImageViewObjectData" Alpha="128">
        <Size X="80" Y="30" />
      </AbstractNodeData></Children>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)"));
    doc.setSelection({0});
    renderer::AssetCache cache(paths);
    app::InspectorPanel panel(paths, &cache);
    panel.setDocument(&doc);
    assert(panel.findChild<QLabel*>(QStringLiteral("label_resource_thumb")) == nullptr);
    panel.resize(320, 640);
    panel.show();
    QApplication::processEvents();

    auto* spin = panel.findChild<QSpinBox*>(QStringLiteral("spin_opacity"));
    auto* slider = panel.findChild<QSlider*>(QStringLiteral("slider_opacity"));
    assert(spin && slider);
    auto* spinEdit = spin->findChild<QLineEdit*>();
    assert(spinEdit);
    assert(!spin->hasFocus());
    // 光标在数字框文字上时，滚轮事件进的是内部输入框，不应改值。
    sendWheel(spinEdit, -120);
    sendWheel(spin, -120);
    assert(spin->value() == 128);
    assert(doc.selectedNode()->alpha == 128);
    sendWheel(slider, -120);
    assert(slider->value() == 128);
    assert(doc.selectedNode()->alpha == 128);

    spin->setFocus();
    QApplication::processEvents();
    assert(spin->hasFocus());
    sendWheel(spinEdit, -120);
    assert(spin->value() == 127);
    assert(doc.selectedNode()->alpha == 127);
}

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QTemporaryDir workspace;
    QTemporaryDir outside;
    assert(workspace.isValid() && outside.isValid());
    core::WorkspacePaths paths(pathFromQString(workspace.path()));
    paths.setCsdRoot(pathFromQString(workspace.path()));
    QImage image(80, 30, QImage::Format_ARGB32);
    image.fill(Qt::red);
    assert(image.save(workspace.filePath("new.png")));
    assert(image.save(outside.filePath("external.png")));
    replaceImage(paths, QStringLiteral("new.png"), 100, 100);
    replaceImage(paths, QStringLiteral("new.png"), 0, 0);
    replaceImage(paths, outside.filePath("external.png"), 100, 100);
    testImageViewResetAndScaleAndOpacity(paths);
    testResourceThumbLocate(paths, workspace.filePath("new.png"));
    testAnchorPresetSelectionRefreshes(paths);
    testExtendedWidgetInspectors(paths);
    testWheelDoesNotEditUntilFocused(paths);
    testAtlasSourceAutoDetection();
    return 0;
}
