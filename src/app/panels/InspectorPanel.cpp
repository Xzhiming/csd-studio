#include "app/panels/InspectorPanel.h"
#include "app/PathUtils.h"

#include <QAbstractSpinBox>
#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QCoreApplication>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFocusEvent>
#include <QFontMetricsF>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QIcon>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSettings>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStyleOption>
#include <QWheelEvent>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <algorithm>
#include <cmath>
#include <vector>
#include <functional>
#include <memory>
#include <utility>

#include "app/DragDrop.h"
#include "app/Scale9EditorDialog.h"
#include "app/atlas/AtlasSourceIndex.h"
#include "app/atlas/PlistFramePickerDialog.h"
#include "core/scene/BlendFactors.h"
#include "renderer/AssetCache.h"
#include "renderer/SpineSystem.h"

namespace csdstudio::app {

namespace {

QDoubleSpinBox* makeFloatSpin(double minVal, double maxVal, double step, int decimals, double val, QWidget* parent) {
    auto* sb = new QDoubleSpinBox(parent);
    sb->setRange(minVal, maxVal);
    sb->setSingleStep(step);
    sb->setDecimals(decimals);
    sb->setValue(val);
    sb->setKeyboardTracking(false);
    sb->setMinimumWidth(48);
    return sb;
}

constexpr double kAnchorPresets[3][3][2] = {{{0.0, 1.0}, {0.5, 1.0}, {1.0, 1.0}},
                                           {{0.0, 0.5}, {0.5, 0.5}, {1.0, 0.5}},
                                           {{0.0, 0.0}, {0.5, 0.0}, {1.0, 0.0}}};

void applyAnchorPresetStyle(QPushButton* btn, bool isCurrent, bool isCenter) {
    if (isCurrent) {
        btn->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: #3d6cb9; color: #fff; "
            "border: 1px solid #5f8dd4; border-radius: 3px; font-weight: bold; }"));
    } else if (isCenter) {
        btn->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: #2f323b; color: #8b919d; "
            "border: 1px solid #4a4d57; border-radius: 3px; }"));
    } else {
        btn->setStyleSheet(QStringLiteral(
            "QPushButton { background-color: #26282e; color: #6b7078; "
            "border: 1px solid #45484f; border-radius: 3px; }"));
    }
}

// The nine preset buttons are built once. A later anchor edit only runs the
// in-place inspector refresh, so the highlight has to be reapplied here.
void syncAnchorPresetButtons(QWidget* container, double ax, double ay) {
    if (!container) return;
    const auto buttons = container->findChildren<QPushButton*>();
    for (QPushButton* btn : buttons) {
        const QVariant rowProp = btn->property("anchorRow");
        const QVariant colProp = btn->property("anchorCol");
        if (!rowProp.isValid() || !colProp.isValid()) continue;
        const int row = rowProp.toInt();
        const int col = colProp.toInt();
        if (row < 0 || row > 2 || col < 0 || col > 2) continue;
        const bool isCurrent = std::fabs(ax - kAnchorPresets[row][col][0]) < 1e-4 &&
                               std::fabs(ay - kAnchorPresets[row][col][1]) < 1e-4;
        applyAnchorPresetStyle(btn, isCurrent, row == 1 && col == 1);
    }
}

QString formatSizeNumber(double value) {
    QString text = QString::number(value, 'f', 2);
    if (text.contains(QLatin1Char('.'))) {
        while (text.endsWith(QLatin1Char('0'))) text.chop(1);
        if (text.endsWith(QLatin1Char('.'))) text.chop(1);
    }
    return text;
}

// Scales a selected image so it fits inside a `side` × `side` box.
QPixmap resourceThumbnail(const QImage& image, int side) {
    return QPixmap::fromImage(image).scaled(
        side, side, Qt::KeepAspectRatio, Qt::SmoothTransformation);
}

QSpinBox* makeIntSpin(int minVal, int maxVal, int val, QWidget* parent) {
    auto* sb = new QSpinBox(parent);
    sb->setRange(minVal, maxVal);
    sb->setValue(val);
    sb->setKeyboardTracking(false);
    sb->setMinimumWidth(48);
    return sb;
}

// Editable colour row: a hex text field (type `#RRGGBB` and commit) plus a swatch
// button that opens the system colour picker. Both paths fire `colorCommitted`.
class ColorEditWidget : public QWidget {
public:
    explicit ColorEditWidget(const csdstudio::core::ColorRGBA& c, QWidget* parent = nullptr)
        : QWidget(parent) {
        auto* lay = new QHBoxLayout(this);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->setSpacing(5);

        hexEdit_ = new QLineEdit(this);
        hexEdit_->setFixedWidth(84);
        hexEdit_->setAlignment(Qt::AlignCenter);
        hexEdit_->setToolTip(QStringLiteral("直接输入十六进制色值，如 #FF0000 或 FF8000，回车生效"));
        hexEdit_->setStyleSheet(QStringLiteral(
            "QLineEdit { background-color: #2a2c31; border: 1px solid #4a4d57; border-radius: 3px; "
            "color: #e6e8ec; font-family: Menlo; font-size: 11px; padding: 1px 4px; }"));
        connect(hexEdit_, &QLineEdit::editingFinished, this, [this]() { commitHexText(); });

        swatch_ = new QPushButton(this);
        swatch_->setFixedSize(24, 20);
        swatch_->setCursor(Qt::PointingHandCursor);
        swatch_->setToolTip(QStringLiteral("点击打开取色器"));
        connect(swatch_, &QPushButton::clicked, this, [this]() {
            if (!hexEdit_ || !swatch_) return;
            // Use Qt's own dialog rather than the platform picker: the macOS native
            // panel has no numeric R/G/B fields, and artists often need to type a
            // value copied from a design document.
            QColorDialog dialog(QColor(current_.r, current_.g, current_.b), this);
            dialog.setWindowTitle(QStringLiteral("选择颜色"));
            dialog.setOption(QColorDialog::DontUseNativeDialog, true);
            dialog.setOption(QColorDialog::ShowAlphaChannel, false);
            if (dialog.exec() != QDialog::Accepted) return;
            const QColor picked = dialog.selectedColor();
            if (!picked.isValid()) return;
            setColor({static_cast<uint8_t>(picked.red()),
                      static_cast<uint8_t>(picked.green()),
                      static_cast<uint8_t>(picked.blue()),
                      current_.a});
        });

        lay->addWidget(hexEdit_, 1);
        lay->addWidget(swatch_);
        setColor(c);
    }

    // Fired once when the user commits a colour, either by typing hex or picking.
    std::function<void(const csdstudio::core::ColorRGBA&)> colorCommitted;

    // Switches the shown colour without firing colorCommitted (used by rebuilds).
    void showColorOnly(const csdstudio::core::ColorRGBA& c) {
        current_ = c;
        hexEdit_->setText(colorHexText(c));
        swatch_->setStyleSheet(swatchStyle(c));
    }

private:
    void setColor(const csdstudio::core::ColorRGBA& c) {
        current_ = c;
        hexEdit_->setText(colorHexText(c));
        swatch_->setStyleSheet(swatchStyle(c));
        if (colorCommitted) colorCommitted(c);
    }

    void commitHexText() {
        if (!hexEdit_) return;
        QString digits = hexEdit_->text().trimmed();
        if (digits.startsWith(QLatin1Char('#'))) digits = digits.mid(1);
        if (digits.size() != 6) {
            hexEdit_->setText(colorHexText(current_)); // invalid input -> revert
            return;
        }
        bool ok = false;
        const bool hasSixDigits = std::all_of(digits.cbegin(), digits.cend(), [](QChar ch) {
            return ch.isDigit() || (ch >= QLatin1Char('a') && ch <= QLatin1Char('f')) ||
                   (ch >= QLatin1Char('A') && ch <= QLatin1Char('F'));
        });
        const uint value = hasSixDigits ? digits.toUInt(&ok, 16) : 0;
        if (!ok) {
            hexEdit_->setText(colorHexText(current_));
            return;
        }
        setColor({static_cast<uint8_t>((value >> 16) & 0xFF),
                  static_cast<uint8_t>((value >> 8) & 0xFF),
                  static_cast<uint8_t>(value & 0xFF),
                  current_.a});
    }

    static QString colorHexText(const csdstudio::core::ColorRGBA& c) {
        return QStringLiteral("#%1%2%3")
            .arg(c.r, 2, 16, QLatin1Char('0'))
            .arg(c.g, 2, 16, QLatin1Char('0'))
            .arg(c.b, 2, 16, QLatin1Char('0'))
            .toUpper();
    }

    static QString swatchStyle(const csdstudio::core::ColorRGBA& c) {
        const QColor qc(c.r, c.g, c.b);
        const int luma = (c.r * 299 + c.g * 587 + c.b * 114) / 1000;
        const QString fg = luma > 140 ? QStringLiteral("#111") : QStringLiteral("#fff");
        return QStringLiteral(
                   "QPushButton { background-color: %1; color: %2; border: 1px solid #555; "
                   "border-radius: 3px; }")
            .arg(qc.name(QColor::HexRgb), fg);
    }

    QLineEdit* hexEdit_ = nullptr;
    QPushButton* swatch_ = nullptr;
    csdstudio::core::ColorRGBA current_{255, 255, 255, 255};
};

QGroupBox* makeSectionBox(const QString& title, QFormLayout*& outForm, QWidget* parent) {
    auto* box = new QGroupBox(title, parent);
    outForm = new QFormLayout(box);
    outForm->setContentsMargins(8, 10, 8, 8);
    outForm->setHorizontalSpacing(8);
    outForm->setVerticalSpacing(5);
    outForm->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    outForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    return box;
}

bool resourceFilterAccepts(const QString& filter, const QString& path) {
    const QFileInfo info(path);
    if (!info.isFile()) return false;
    const QString suffix = info.suffix().toLower();
    if (suffix.isEmpty()) return false;

    static const QRegularExpression wildcard(QStringLiteral("\\*\\.([A-Za-z0-9_]+)"));
    bool constrained = false;
    auto matches = wildcard.globalMatch(filter);
    while (matches.hasNext()) {
        constrained = true;
        if (matches.next().captured(1).toLower() == suffix) return true;
    }
    return !constrained;
}

// Only image files can be packed into an atlas; fonts, CSDs and particle plists
// share the same resource row helper but must never be rewritten to sub-images.
bool isImageResourcePath(const std::string& path) {
    const QString suffix = QFileInfo(QString::fromStdString(path)).suffix().toLower();
    return suffix == QLatin1String("png") || suffix == QLatin1String("jpg") ||
           suffix == QLatin1String("jpeg");
}

// QLineEdit subclass that accepts a local file dragged from the resource tree (or Finder)
// and maps it to the resource reference field it belongs to. A frame dragged out of an
// expanded atlas `.plist` arrives as a ready-made sub-image reference.
class ResourceDropLineEdit : public QLineEdit {
public:
    explicit ResourceDropLineEdit(QWidget* parent = nullptr) : QLineEdit(parent) {
        setAcceptDrops(true);
    }

    std::function<bool(const QString&)> acceptsPath;
    std::function<void(const QString&)> applyPath;
    // Set only for image fields that can hold atlas sub-images.
    std::function<void(const AtlasFrameDragPayload&)> applyAtlasFrame;

protected:
    bool canAccept(const QMimeData* mime) const {
        if (applyAtlasFrame) {
            AtlasFrameDragPayload payload;
            if (decodeAtlasFrameDragPayload(mime, &payload)) return true;
        }
        const QString path = localResourcePathFromMime(mime);
        return !path.isEmpty() && acceptsPath && acceptsPath(path);
    }

    void dragEnterEvent(QDragEnterEvent* event) override {
        if (!canAccept(event->mimeData())) {
            event->ignore();
            return;
        }
        event->setDropAction(Qt::CopyAction);
        event->accept();
    }

    void dragMoveEvent(QDragMoveEvent* event) override {
        if (!canAccept(event->mimeData())) {
            event->ignore();
            return;
        }
        event->setDropAction(Qt::CopyAction);
        event->accept();
    }

    void dropEvent(QDropEvent* event) override {
        if (!canAccept(event->mimeData())) {
            event->ignore();
            return;
        }
        AtlasFrameDragPayload payload;
        if (applyAtlasFrame && decodeAtlasFrameDragPayload(event->mimeData(), &payload)) {
            event->setDropAction(Qt::CopyAction);
            event->accept();
            applyAtlasFrame(payload);
            return;
        }
        if (!applyPath) {
            event->ignore();
            return;
        }
        const QString path = localResourcePathFromMime(event->mimeData());
        event->setDropAction(Qt::CopyAction);
        event->accept();
        applyPath(path);
    }
};

QIcon makeChainLinkIcon(bool linked) {
    QPixmap pm(32, 24);
    pm.fill(Qt::transparent);
    pm.setDevicePixelRatio(2.0);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    const QColor col = linked ? QColor(235, 242, 255) : QColor(150, 155, 165);
    p.setPen(QPen(col, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(QRectF(1.5, 3.5, 6.0, 5.0), 2.0, 2.0);
    p.drawRoundedRect(QRectF(8.5, 3.5, 6.0, 5.0), 2.0, 2.0);
    if (linked) {
        p.drawLine(QPointF(5.5, 6.0), QPointF(10.5, 6.0));
    } else {
        p.setPen(QPen(QColor(46, 49, 56), 2.2));
        p.drawLine(QPointF(7.2, 2.0), QPointF(8.8, 10.0));
    }
    return QIcon(pm);
}

QToolButton* makeScaleLinkButton(bool checked, QWidget* parent) {
    auto* btn = new QToolButton(parent);
    btn->setObjectName(QStringLiteral("btn_scale_link"));
    btn->setCheckable(true);
    btn->setChecked(checked);
    btn->setFixedSize(24, 22);
    btn->setIconSize(QSize(16, 12));
    btn->setIcon(makeChainLinkIcon(checked));
    btn->setToolTip(QStringLiteral("等比缩放锁定（开启后修改 X 或 Y 会按比例同步另一轴）"));
    btn->setStyleSheet(QStringLiteral(
        "QToolButton { background: #2b2e36; border: 1px solid #454952; border-radius: 3px; padding: 0; }"
        "QToolButton:hover { border-color: #6b7280; }"
        "QToolButton:checked { background: #3b6fd8; border-color: #5b8ef0; }"));
    QObject::connect(btn, &QToolButton::toggled, btn, [btn](bool on) {
        btn->setIcon(makeChainLinkIcon(on));
    });
    return btn;
}

QSlider* makeProgressSlider(int minVal, int maxVal, int value, QWidget* parent) {
    auto* slider = new QSlider(Qt::Horizontal, parent);
    slider->setRange(minVal, maxVal);
    slider->setValue(std::clamp(value, minVal, maxVal));
    slider->setFixedHeight(20);
    slider->setStyleSheet(QStringLiteral(
        "QSlider::groove:horizontal { height: 4px; background: #262930; border-radius: 2px; }"
        "QSlider::sub-page:horizontal { background: #3b82f6; border-radius: 2px; }"
        "QSlider::handle:horizontal { background: #4a4f5c; border: 1px solid #788092;"
        "  width: 10px; height: 12px; margin: -5px 0; border-radius: 2px; }"
        "QSlider::handle:horizontal:hover { background: #5e6576; border-color: #9aa4b8; }"));
    return slider;
}

QSlider* makeOpacitySlider(int value, QWidget* parent) {
    return makeProgressSlider(0, 255, value, parent);
}

} // namespace

InspectorPanel::InspectorPanel(const csdstudio::core::WorkspacePaths& paths,
                               csdstudio::renderer::AssetCache* assetCache,
                               QWidget* parent)
    : QWidget(parent), paths_(paths), assetCache_(assetCache) {
    auto* rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(0, 0, 0, 0);

    scrollArea_ = new QScrollArea(this);
    scrollArea_->setWidgetResizable(true);
    scrollArea_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scrollArea_->setFrameShape(QFrame::NoFrame);
    rootLayout->addWidget(scrollArea_, 1);

    refreshInspector(true);
}

void InspectorPanel::setDocument(EditorDocument* doc) {
    doc_ = doc;
    hasBuiltPath_ = false;
    refreshInspector(true);
}

void InspectorPanel::scheduleInspectorRebuild() {
    QTimer::singleShot(0, this, [this]() { refreshInspector(true); });
}

bool InspectorPanel::syncNodeSizeToTexture(const std::vector<int>& scenePath,
                                           const std::string& xmlTag,
                                           const csdstudio::core::ResourceSpec& spec) {
    if (!doc_ || !assetCache_ || spec.path.empty()) return false;
    const csdstudio::core::SceneNode* node = doc_->session().nodeAt(scenePath);
    if (!node) return false;
    const bool matchesPrimaryTexture =
        ((node->ctype == "SpriteObjectData" || node->ctype == "ImageViewObjectData") &&
         xmlTag == "FileData") ||
        (node->ctype == "ButtonObjectData" && xmlTag == "NormalFileData") ||
        (node->ctype == "CheckBoxObjectData" && xmlTag == "NormalBackFileData") ||
        (node->ctype == "SliderObjectData" && xmlTag == "BackGroundData") ||
        (node->ctype == "LoadingBarObjectData" && xmlTag == "ImageFileData");
    if (!matchesPrimaryTexture) {
        return false;
    }
    // getSpriteImage handles loose files and plist sub-frames (returning the
    // sourceSize-sized reconstruction) and follows regenerated assets.
    const QImage texture = assetCache_->getSpriteImage(spec);
    if (texture.isNull()) return false;

    const float width = static_cast<float>(texture.width());
    const float height = static_cast<float>(texture.height());
    if (std::abs(node->size.x - width) < 0.01f &&
        std::abs(node->size.y - height) < 0.01f) {
        return false;
    }

    // Capture nine-patch data before the mutation invalidates the node pointer.
    const bool syncScale9 = node->scale9Enabled && node->scale9Width > 0.0f &&
                            node->scale9Height > 0.0f;
    const int leftEdge = node->leftEdge;
    const int rightEdge = node->rightEdge;
    const int topEdge = node->topEdge;
    const int bottomEdge = node->bottomEdge;

    if (!doc_->session().setNodeSize(scenePath, width, height)) return false;
    if (syncScale9) {
        const int middleWidth = std::max(0, texture.width() - leftEdge - rightEdge);
        const int middleHeight = std::max(0, texture.height() - topEdge - bottomEdge);
        doc_->session().setNodeAttr(scenePath, "Scale9Width", std::to_string(middleWidth));
        doc_->session().setNodeAttr(scenePath, "Scale9Height", std::to_string(middleHeight));
    }
    return true;
}

void InspectorPanel::openScale9Editor(const std::vector<int>& scenePath) {
    if (!doc_) return;
    const csdstudio::core::SceneNode* node = doc_->session().nodeAt(scenePath);
    if (!node) return;

    const csdstudio::core::ResourceSpec* spec = nullptr;
    if (node->ctype == "ButtonObjectData") {
        if (!node->normalFileData.path.empty()) {
            spec = &node->normalFileData;
        } else if (!node->pressedFileData.path.empty()) {
            spec = &node->pressedFileData;
        }
    } else {
        spec = &node->fileData;
    }

    QImage image;
    if (assetCache_ && spec && !spec->path.empty()) {
        image = assetCache_->getSpriteImage(*spec);
    }
    if (image.isNull()) {
        QMessageBox::information(
            this, QStringLiteral("九宫格编辑器"),
            QStringLiteral("当前节点没有可用的图片资源。\n请先设置图片/背景，再编辑九宫格边距。"));
        return;
    }

    const int textureWidth = image.width();
    const int textureHeight = image.height();

    // The renderer and CSB exporter both read the center rect (Scale9OriginX/Y +
    // Scale9Width/Height) first, so derive the four visible insets from it when
    // present; otherwise fall back to the individual edge attributes.
    int left = node->leftEdge;
    int right = node->rightEdge;
    int top = node->topEdge;
    int bottom = node->bottomEdge;
    if (node->scale9Width > 0.0f && node->scale9Height > 0.0f) {
        left = static_cast<int>(std::lround(node->scale9OriginX > 0.0f
                                                ? node->scale9OriginX
                                                : node->leftEdge));
        top = static_cast<int>(std::lround(node->scale9OriginY > 0.0f
                                               ? node->scale9OriginY
                                               : node->topEdge));
        left = std::clamp(left, 0, textureWidth);
        top = std::clamp(top, 0, textureHeight);
        right = std::clamp(textureWidth - left -
                               static_cast<int>(std::lround(node->scale9Width)),
                           0, textureWidth - left);
        bottom = std::clamp(textureHeight - top -
                                static_cast<int>(std::lround(node->scale9Height)),
                            0, textureHeight - top);
    } else {
        left = std::clamp(left, 0, textureWidth);
        right = std::clamp(right, 0, textureWidth - left);
        top = std::clamp(top, 0, textureHeight);
        bottom = std::clamp(bottom, 0, textureHeight - top);
    }

    const QString resourceLabel = spec ? QString::fromStdString(spec->path) : QString();
    Scale9EditorDialog dialog(image, node->scale9Enabled, left, right, top, bottom,
                              QSizeF(node->size.x, node->size.y), resourceLabel, this);
    if (dialog.exec() != QDialog::Accepted) return;

    const std::string mergeKey = "scale9-editor";
    const std::string editLabel = "编辑九宫格";
    auto setAttr = [&](const char* name, const std::string& value) {
        doc_->session().setNodeAttr(scenePath, name, value, editLabel, mergeKey);
    };

    setAttr("Scale9Enable",
            csdstudio::core::CsdEditorSession::formatBool(dialog.scale9Enabled()));
    if (dialog.scale9Enabled()) {
        const int l = dialog.leftEdge();
        const int r = dialog.rightEdge();
        const int t = dialog.topEdge();
        const int b = dialog.bottomEdge();
        setAttr("LeftEage", std::to_string(l));
        setAttr("Scale9OriginX", std::to_string(l));
        setAttr("RightEage", std::to_string(r));
        setAttr("TopEage", std::to_string(t));
        setAttr("Scale9OriginY", std::to_string(t));
        setAttr("BottomEage", std::to_string(b));
        setAttr("Scale9Width", std::to_string(std::max(0, textureWidth - l - r)));
        setAttr("Scale9Height", std::to_string(std::max(0, textureHeight - t - b)));
    }
    // Coalesce the attribute writes above into a single Ctrl+Z step.
    doc_->session().sealMergeGroup();

    emit propertyEdited();
    scheduleInspectorRebuild();
}

void InspectorPanel::refreshInspector(bool forceRebuild) {
    if (!doc_ || !doc_->hasSelection() || !doc_->selectedNode()) {
        hasBuiltPath_ = false;
        auto* emptyWidget = new QWidget();
        auto* v = new QVBoxLayout(emptyWidget);
        auto* lbl = new QLabel(QStringLiteral("在左侧「对象结构」或中央画布点击单个节点\n在此查看与修改其属性"), emptyWidget);
        lbl->setAlignment(Qt::AlignCenter);
        lbl->setStyleSheet(QStringLiteral("color: #8b919d; padding: 24px;"));
        v->addWidget(lbl, 1);
        scrollArea_->setWidget(emptyWidget);
        formContainer_ = emptyWidget;
        return;
    }

    const auto* node = doc_->selectedNode();
    // Fast in-place update for live canvas drag / resize / inspector typing on the same selected node
    if (!forceRebuild && hasBuiltPath_ && builtScenePath_ == node->scenePath &&
        builtCtype_ == node->ctype && formContainer_ &&
        doc_->selectionPaths().size() <= 1) {
        auto syncDouble = [&](const QString& objName, double val) {
            if (auto* sb = formContainer_->findChild<QDoubleSpinBox*>(objName)) {
                if (!sb->hasFocus() && std::fabs(sb->value() - val) > 1e-4) {
                    const QSignalBlocker blocker(sb);
                    sb->setValue(val);
                }
            }
        };
        // In percent mode the same spin boxes hold percentages; convert so a
        // canvas drag doesn't overwrite them with raw pixel values.
        const csdstudio::core::SceneNode* parent = doc_->session().parentOf(node->scenePath);
        const double parentW = parent ? static_cast<double>(parent->size.x) : 0.0;
        const double parentH = parent ? static_cast<double>(parent->size.y) : 0.0;
        const double posX = (posUnitMode_ == 1 && parentW > 0.0)
                                ? node->position.x / parentW * 100.0
                                : node->position.x;
        const double posY = (posUnitMode_ == 1 && parentH > 0.0)
                                ? node->position.y / parentH * 100.0
                                : node->position.y;
        const double sizeW = (sizeUnitMode_ == 1 && parentW > 0.0)
                                 ? node->size.x / parentW * 100.0
                                 : node->size.x;
        const double sizeH = (sizeUnitMode_ == 1 && parentH > 0.0)
                                 ? node->size.y / parentH * 100.0
                                 : node->size.y;
        syncDouble(QStringLiteral("spin_pos_x"), posX);
        syncDouble(QStringLiteral("spin_pos_y"), posY);
        syncDouble(QStringLiteral("spin_size_w"), sizeW);
        syncDouble(QStringLiteral("spin_size_h"), sizeH);
        auto syncSizeLabel = [&](const QString& objName, double val) {
            if (auto* label = formContainer_->findChild<QLabel*>(objName)) {
                const QString text = formatSizeNumber(val);
                if (label->text() != text) label->setText(text);
            }
        };
        syncSizeLabel(QStringLiteral("label_size_w"), node->size.x);
        syncSizeLabel(QStringLiteral("label_size_h"), node->size.y);
        syncDouble(QStringLiteral("spin_margin_l"), node->leftMargin);
        syncDouble(QStringLiteral("spin_margin_r"), node->rightMargin);
        syncDouble(QStringLiteral("spin_margin_t"), node->topMargin);
        syncDouble(QStringLiteral("spin_margin_b"), node->bottomMargin);
        // The canvas rotation knob writes RotationSkew directly; keep the
        // inspector fields in sync instead of showing the pre-drag angle.
        syncDouble(QStringLiteral("spin_skew_x"), node->rotationSkew.x);
        syncDouble(QStringLiteral("spin_skew_y"), node->rotationSkew.y);
        syncDouble(QStringLiteral("spin_scale_x"), node->scale.x);
        syncDouble(QStringLiteral("spin_scale_y"), node->scale.y);
        syncDouble(QStringLiteral("spin_anchor_x"), node->anchorPoint.x);
        syncDouble(QStringLiteral("spin_anchor_y"), node->anchorPoint.y);
        syncAnchorPresetButtons(formContainer_, node->anchorPoint.x, node->anchorPoint.y);
        return;
    }

    const int savedScroll = scrollArea_->verticalScrollBar() ? scrollArea_->verticalScrollBar()->value() : 0;
    rebuildForm(*node);
    if (scrollArea_->verticalScrollBar()) {
        scrollArea_->verticalScrollBar()->setValue(savedScroll);
    }
}

void InspectorPanel::rebuildForm(const csdstudio::core::SceneNode& node) {
    hasBuiltPath_ = true;
    builtScenePath_ = node.scenePath;
    builtCtype_ = node.ctype;
    const std::vector<int> path = node.scenePath;
    const std::string ct = node.ctype;

    auto* container = new QWidget();
    auto* mainLayout = new QVBoxLayout(container);
    mainLayout->setContentsMargins(6, 6, 6, 12);
    mainLayout->setSpacing(8);

    // Header: type, then the editable name. Cocos Studio puts 名称 above 位置与尺寸.
    auto* nameEdit = new QLineEdit(QString::fromStdString(node.name), container);
    nameEdit->setPlaceholderText(QStringLiteral("名称"));
    connect(nameEdit, &QLineEdit::editingFinished, this, [this, path, nameEdit]() {
        if (!doc_) return;
        if (doc_->session().setNodeAttr(path, "Name", nameEdit->text().toStdString(), "Rename Node")) {
            emit propertyEdited();
        }
    });

    auto* headerFrame = new QFrame(container);
    headerFrame->setStyleSheet(QStringLiteral("background: #2f323b; border: 1px solid #414552; border-radius: 4px;"));
    auto* headerLayout = new QHBoxLayout(headerFrame);
    headerLayout->setContentsMargins(8, 6, 8, 6);
    auto* typeTag = new QLabel(QString::fromStdString(node.shortTypeName()), headerFrame);
    typeTag->setStyleSheet(QStringLiteral("background: #3d6cb9; color: #fff; font-weight: bold; padding: 2px 6px; border-radius: 3px; border: none;"));
    auto* nameCaption = new QLabel(QStringLiteral("名称"), headerFrame);
    nameCaption->setStyleSheet(QStringLiteral("border: none; color: #b7bcc6;"));
    headerLayout->addWidget(typeTag);
    headerLayout->addWidget(nameCaption);
    headerLayout->addWidget(nameEdit, 1);
    const size_t selectedCount = doc_ ? doc_->selectionPaths().size() : 1;
    if (selectedCount > 1) {
        auto* multiTag = new QLabel(QStringLiteral("已选中 %1 个节点").arg(selectedCount), headerFrame);
        multiTag->setStyleSheet(QStringLiteral("color: #9fb4d4; border: none;"));
        headerLayout->addWidget(multiTag);
    }
    mainLayout->addWidget(headerFrame);

    // Multi-selection: expose batch edits for the common transform/visibility fields.
    // Every change is applied to all selected nodes as one undo step.
    if (selectedCount > 1 && doc_) {
        const std::vector<std::vector<int>> selection = doc_->selectionPaths();
        const size_t batchCount = selectedCount;

        auto* batchBox = new QGroupBox(QStringLiteral("批量编辑 (Batch)"), container);
        auto* batchLayout = new QVBoxLayout(batchBox);
        batchLayout->setContentsMargins(8, 8, 8, 8);
        batchLayout->setSpacing(6);
        auto* info = new QLabel(
            QStringLiteral("修改会应用到全部 %1 个选中节点；数值以主选中节点为基准。")
                .arg(batchCount),
            batchBox);
        info->setWordWrap(true);
        info->setStyleSheet(QStringLiteral("color: #8b919d; font-size: 11px; border: none;"));
        batchLayout->addWidget(info);

        auto makeRow = [batchBox](const QString& label) {
            auto* row = new QWidget(batchBox);
            auto* layout = new QHBoxLayout(row);
            layout->setContentsMargins(0, 0, 0, 0);
            layout->setSpacing(4);
            layout->addWidget(new QLabel(label, row));
            return std::make_pair(row, layout);
        };

        auto posPair = makeRow(QStringLiteral("位置 X/Y"));
        auto* posX = makeFloatSpin(-99999, 99999, 1, 2, node.position.x, posPair.first);
        auto* posY = makeFloatSpin(-99999, 99999, 1, 2, node.position.y, posPair.first);
        auto applyPosition = [this, selection, posX, posY]() {
            if (doc_ && doc_->session().setNodesPosition(
                           selection, static_cast<float>(posX->value()),
                           static_cast<float>(posY->value()), "batch-position")) {
                emit propertyEdited();
            }
        };
        connect(posX, &QDoubleSpinBox::valueChanged, this, [applyPosition](double) { applyPosition(); });
        connect(posY, &QDoubleSpinBox::valueChanged, this, [applyPosition](double) { applyPosition(); });
        posPair.second->addWidget(posX, 1);
        posPair.second->addWidget(posY, 1);
        batchLayout->addWidget(posPair.first);

        auto sizePair = makeRow(QStringLiteral("尺寸 W/H"));
        auto* sizeW = makeFloatSpin(0, 99999, 1, 2, node.size.x, sizePair.first);
        auto* sizeH = makeFloatSpin(0, 99999, 1, 2, node.size.y, sizePair.first);
        auto applySize = [this, selection, sizeW, sizeH]() {
            if (doc_ && doc_->session().setNodesSize(
                           selection, static_cast<float>(sizeW->value()),
                           static_cast<float>(sizeH->value()), "batch-size")) {
                emit propertyEdited();
            }
        };
        connect(sizeW, &QDoubleSpinBox::valueChanged, this, [applySize](double) { applySize(); });
        connect(sizeH, &QDoubleSpinBox::valueChanged, this, [applySize](double) { applySize(); });
        sizePair.second->addWidget(sizeW, 1);
        sizePair.second->addWidget(sizeH, 1);
        batchLayout->addWidget(sizePair.first);

        auto rotPair = makeRow(QStringLiteral("旋转 X/Y"));
        auto* rotX = makeFloatSpin(-3600, 3600, 1, 2, node.rotationSkew.x, rotPair.first);
        auto* rotY = makeFloatSpin(-3600, 3600, 1, 2, node.rotationSkew.y, rotPair.first);
        auto applyRotation = [this, selection, rotX, rotY]() {
            if (doc_ && doc_->session().setNodesRotationSkew(
                           selection, static_cast<float>(rotX->value()),
                           static_cast<float>(rotY->value()), "batch-rotation")) {
                emit propertyEdited();
            }
        };
        connect(rotX, &QDoubleSpinBox::valueChanged, this, [applyRotation](double) { applyRotation(); });
        connect(rotY, &QDoubleSpinBox::valueChanged, this, [applyRotation](double) { applyRotation(); });
        rotPair.second->addWidget(rotX, 1);
        rotPair.second->addWidget(rotY, 1);
        batchLayout->addWidget(rotPair.first);

        auto scalePair = makeRow(QStringLiteral("缩放 X/Y"));
        auto* scaleX = makeFloatSpin(0.01, 100, 0.1, 3, node.scale.x, scalePair.first);
        auto* scaleY = makeFloatSpin(0.01, 100, 0.1, 3, node.scale.y, scalePair.first);
        auto* btnBatchScaleLink = makeScaleLinkButton(scaleLinked_, scalePair.first);
        auto batchLastScale = std::make_shared<std::pair<double, double>>(scaleX->value(), scaleY->value());
        connect(btnBatchScaleLink, &QToolButton::toggled, this, [this](bool on) { scaleLinked_ = on; });
        auto applyScale = [this, selection, scaleX, scaleY, batchLastScale]() {
            batchLastScale->first = scaleX->value();
            batchLastScale->second = scaleY->value();
            if (doc_ && doc_->session().setNodesScale(
                           selection, static_cast<float>(scaleX->value()),
                           static_cast<float>(scaleY->value()), "batch-scale")) {
                emit propertyEdited();
            }
        };
        connect(scaleX, &QDoubleSpinBox::valueChanged, this,
                [this, scaleY, batchLastScale, applyScale](double newX) {
                    if (scaleLinked_) {
                        const double oldX = batchLastScale->first;
                        const double oldY = batchLastScale->second;
                        const double newY = std::abs(oldX) > 1e-6 ? oldY * (newX / oldX) : newX;
                        const QSignalBlocker b(scaleY);
                        scaleY->setValue(std::clamp(newY, scaleY->minimum(), scaleY->maximum()));
                    }
                    applyScale();
                });
        connect(scaleY, &QDoubleSpinBox::valueChanged, this,
                [this, scaleX, batchLastScale, applyScale](double newY) {
                    if (scaleLinked_) {
                        const double oldX = batchLastScale->first;
                        const double oldY = batchLastScale->second;
                        const double newX = std::abs(oldY) > 1e-6 ? oldX * (newY / oldY) : newY;
                        const QSignalBlocker b(scaleX);
                        scaleX->setValue(std::clamp(newX, scaleX->minimum(), scaleX->maximum()));
                    }
                    applyScale();
                });
        scalePair.second->addWidget(scaleX, 1);
        scalePair.second->addWidget(btnBatchScaleLink);
        scalePair.second->addWidget(scaleY, 1);
        batchLayout->addWidget(scalePair.first);

        auto* alphaRow = new QWidget(batchBox);
        auto* alphaLayout = new QHBoxLayout(alphaRow);
        alphaLayout->setContentsMargins(0, 0, 0, 0);
        alphaLayout->setSpacing(4);
        alphaLayout->addWidget(new QLabel(QStringLiteral("不透明度"), alphaRow));
        auto* alphaSlider = makeOpacitySlider(node.alpha, alphaRow);
        auto* alphaSpin = makeIntSpin(0, 255, node.alpha, alphaRow);
        alphaSpin->setFixedWidth(54);
        auto applyBatchAlpha = [this, selection](int v) {
            if (doc_ && doc_->session().setNodesAttr(
                           selection, "Alpha", std::to_string(v), "Change Alpha", "batch-alpha")) {
                emit propertyEdited();
            }
        };
        connect(alphaSlider, &QSlider::valueChanged, this, [alphaSpin, applyBatchAlpha](int v) {
            {
                const QSignalBlocker b(alphaSpin);
                alphaSpin->setValue(v);
            }
            applyBatchAlpha(v);
        });
        connect(alphaSpin, &QSpinBox::valueChanged, this, [alphaSlider, applyBatchAlpha](int v) {
            {
                const QSignalBlocker b(alphaSlider);
                alphaSlider->setValue(v);
            }
            applyBatchAlpha(v);
        });
        alphaLayout->addWidget(alphaSlider, 1);
        alphaLayout->addWidget(alphaSpin);
        batchLayout->addWidget(alphaRow);

        auto* flagsRow = new QWidget(batchBox);
        auto* flagsLayout = new QHBoxLayout(flagsRow);
        flagsLayout->setContentsMargins(0, 0, 0, 0);
        flagsLayout->setSpacing(10);
        auto* visCheck = new QCheckBox(QStringLiteral("可见"), flagsRow);
        visCheck->setObjectName(QStringLiteral("chk_batch_visible"));
        visCheck->setChecked(node.visibleForFrame);
        connect(visCheck, &QCheckBox::toggled, this, [this, selection](bool value) {
            if (doc_ && doc_->session().setNodesAttr(
                           selection, "VisibleForFrame",
                           csdstudio::core::CsdEditorSession::formatBool(value),
                           "Toggle Visible", "batch-vis")) {
                emit propertyEdited();
            }
        });
        flagsLayout->addWidget(visCheck);
        flagsLayout->addStretch(1);
        batchLayout->addWidget(flagsRow);

        mainLayout->addWidget(batchBox);
        mainLayout->addStretch(1);
        installInputEventFilter(container);
        scrollArea_->setWidget(container);
        formContainer_ = container;
        return;
    }

    // 常规 is filled as fields are built, then inserted under 位置与尺寸.
    // Cocos Studio order: 可见性, 交互性, 逻辑标签, 缩放, 旋转, 倾斜, 不透明度, 颜色, 翻转.
    QFormLayout* genForm = nullptr;
    auto* genBox = makeSectionBox(QStringLiteral("常规"), genForm, container);
    QWidget* flipRow = nullptr;
    ColorEditWidget* sharedColorEdit = nullptr;

    auto* tagRow = new QWidget(genBox);
    auto* tagLayout = new QHBoxLayout(tagRow);
    tagLayout->setContentsMargins(0, 0, 0, 0);
    tagLayout->setSpacing(4);
    auto* tagSpin = makeIntSpin(-999999, 9999999, node.tag, tagRow);
    connect(tagSpin, &QSpinBox::valueChanged, this, [this, path](int v) {
        if (doc_ && doc_->session().setNodeAttr(path, "Tag", std::to_string(v), "Change Tag", "spin-tag")) {
            emit propertyEdited();
        }
    });
    tagLayout->addWidget(tagSpin, 1);

    const bool showTouch = !node.isSceneRoot && ct != "SingleNodeObjectData" &&
                           ct != "SpriteObjectData" && ct != "ParticleObjectData";
    const bool showFlip = ct == "SpriteObjectData" || ct == "ImageViewObjectData" ||
                          ct == "ButtonObjectData";
    const bool showOpacity = !node.isSceneRoot && ct != "ParticleObjectData";
    // Text color lives in 特性 → 字体风格, matching the original panels.
    const bool showGeneralColor = showOpacity && ct != "TextObjectData" && ct != "TextFieldObjectData";

    if (!node.isSceneRoot) {
        auto* chkVis = new QCheckBox(QStringLiteral("显示"), genBox);
        chkVis->setObjectName(QStringLiteral("chk_visible"));
        chkVis->setChecked(node.visibleForFrame);
        connect(chkVis, &QCheckBox::toggled, this, [this, path](bool checked) {
            if (doc_ && doc_->session().setNodeAttr(
                    path, "VisibleForFrame",
                    csdstudio::core::CsdEditorSession::formatBool(checked),
                    "Toggle Visible")) {
                emit propertyEdited();
            }
        });
        genForm->addRow(QStringLiteral("可见性"), chkVis);

        if (showTouch) {
            auto* chkTouch = new QCheckBox(QStringLiteral("可交互"), genBox);
            chkTouch->setChecked(node.touchEnabled);
            connect(chkTouch, &QCheckBox::toggled, this, [this, path](bool checked) {
                if (doc_ && doc_->session().setNodeTouchEnabled(path, checked)) {
                    emit propertyEdited();
                }
            });
            genForm->addRow(QStringLiteral("交互性"), chkTouch);
        }
    }

    genForm->addRow(QStringLiteral("逻辑标签"), tagRow);

    auto* userDataEdit = new QLineEdit(QString::fromStdString(node.userData), genBox);
    userDataEdit->setPlaceholderText(QStringLiteral("自定义数据 UserData"));
    connect(userDataEdit, &QLineEdit::editingFinished, this, [this, path, userDataEdit]() {
        if (!doc_) return;
        const std::string val = userDataEdit->text().toStdString();
        bool changed = val.empty() ? doc_->session().removeNodeAttr(path, "UserData")
                                   : doc_->session().setNodeAttr(path, "UserData", val);
        if (changed) emit propertyEdited();
    });
    // ==================== 位置与尺寸 ====================
    QFormLayout* xfForm = nullptr;
    auto* xfBox = makeSectionBox(QStringLiteral("位置与尺寸"), xfForm, container);
    QWidget* posRow = nullptr;
    QWidget* szWrapper = nullptr;

    // Built-in helper for rebuilding the Transform form after a unit toggle.
    auto rebuildTransformForm = [this]() { scheduleInspectorRebuild(); };
    // 坐标和尺寸共用同一套列宽，只读的 W/H 才能和上面的 X/Y 左右对齐。
    constexpr int kUnitWidth = 46;
    const int kAxisWidth = static_cast<int>(std::ceil(
                               QFontMetricsF(xfBox->font()).horizontalAdvance(QStringLiteral("W")))) +
                           2;
    auto makeAxisLabel = [kAxisWidth](const QString& text, QWidget* parent) {
        auto* label = new QLabel(text, parent);
        label->setFixedWidth(kAxisWidth);
        label->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        return label;
    };
    // Unit selector (px / %) for a Transform row; keeps the panel mode in sync.
    auto makeUnitCombo = [](int mode, QWidget* parent) {
        auto* combo = new QComboBox(parent);
        combo->addItem(QStringLiteral("px"));
        combo->addItem(QStringLiteral("%"));
        combo->setCurrentIndex(mode == 0 ? 0 : 1);
        combo->setFixedWidth(kUnitWidth);
        combo->setToolTip(QStringLiteral("像素 / 相对父容器的百分比"));
        return combo;
    };

    // Position X / Y
    if (!node.isSceneRoot) {
        const bool posPercent = posUnitMode_ == 1;
        double posXValue = node.position.x;
        double posYValue = node.position.y;
        if (posPercent) {
            // Show the true relative position computed from the current pixel value, so the
            // reported % is always correct even when <PrePosition> hasn't been synced yet.
            if (const auto* parent = doc_->session().parentOf(path)) {
                if (parent->size.x > 0.0f) posXValue = node.position.x / parent->size.x * 100.0;
                if (parent->size.y > 0.0f) posYValue = node.position.y / parent->size.y * 100.0;
            }
        }

        posRow = new QWidget(xfBox);
        auto* posLayout = new QHBoxLayout(posRow);
        posLayout->setContentsMargins(0, 0, 0, 0);
        posLayout->setSpacing(4);
        auto* spPosX = makeFloatSpin(-99999.0, 99999.0, 1.0, 2, posXValue, posRow);
        spPosX->setObjectName(QStringLiteral("spin_pos_x"));
        auto* spPosY = makeFloatSpin(-99999.0, 99999.0, 1.0, 2, posYValue, posRow);
        spPosY->setObjectName(QStringLiteral("spin_pos_y"));
        if (posPercent) {
            spPosX->setDecimals(2);
            spPosY->setDecimals(2);
            spPosX->setSuffix(QStringLiteral(" %"));
            spPosY->setSuffix(QStringLiteral(" %"));
        }

        auto applyPos = [this, path, spPosX, spPosY, posPercent]() {
            if (!doc_) return;
            double x = spPosX->value();
            double y = spPosY->value();
            if (posPercent) {
                if (const auto* parent = doc_->session().parentOf(path)) {
                    x = x / 100.0 * parent->size.x;
                    y = y / 100.0 * parent->size.y;
                } else {
                    return;
                }
                bool ok = doc_->session().setNodePosition(path,
                                                          static_cast<float>(x),
                                                          static_cast<float>(y),
                                                          "insp-pos-percent");
                if (ok) {
                    // Flip the LayoutComponent percent flags on the same undo step.
                    doc_->session().setNodeAttr(path, "PositionPercentXEnabled", "True",
                                                "", "insp-pos-percent");
                    doc_->session().setNodeAttr(path, "PositionPercentYEnabled", "True",
                                                "", "insp-pos-percent");
                    doc_->session().setNodeAttr(path, "PositionPercentXEnable", "True",
                                                "", "insp-pos-percent");
                    doc_->session().setNodeAttr(path, "PositionPercentYEnable", "True",
                                                "", "insp-pos-percent");
                    emit propertyEdited();
                }
            } else {
                if (doc_->session().setNodePosition(path,
                                                    static_cast<float>(x),
                                                    static_cast<float>(y),
                                                    "insp-pos")) {
                    emit propertyEdited();
                }
            }
        };
        connect(spPosX, &QDoubleSpinBox::valueChanged, this, [applyPos](double) { applyPos(); });
        connect(spPosY, &QDoubleSpinBox::valueChanged, this, [applyPos](double) { applyPos(); });

        auto* unitPos = makeUnitCombo(posUnitMode_, posRow);
        connect(unitPos, qOverload<int>(&QComboBox::currentIndexChanged), this,
                [this, rebuildTransformForm](int idx) {
                    posUnitMode_ = idx == 0 ? 0 : 1;
                    rebuildTransformForm();
                });

        posLayout->addWidget(makeAxisLabel(QStringLiteral("X"), posRow));
        posLayout->addWidget(spPosX, 1);
        posLayout->addWidget(makeAxisLabel(QStringLiteral("Y"), posRow));
        posLayout->addWidget(spPosY, 1);
        posLayout->addWidget(unitPos);
    }

    // Size W / H
    {
        const bool isSprite = (ct == "SpriteObjectData");
        const bool isTextBMFont = (ct == "TextBMFontObjectData");
        const bool isTextAtlas = (ct == "TextAtlasObjectData");
        const bool isReadOnlySize = isSprite || isTextBMFont || isTextAtlas;
        const bool isTextLikeReset = (ct == "TextObjectData" || ct == "TextFieldObjectData");
        const bool isTextureReset = (ct == "ImageViewObjectData" || ct == "ButtonObjectData" ||
                                     ct == "CheckBoxObjectData" || ct == "SliderObjectData" ||
                                     ct == "LoadingBarObjectData");
        const bool sizePercent = !isReadOnlySize && sizeUnitMode_ == 1;
        double sizeWValue = node.size.x;
        double sizeHValue = node.size.y;
        if (isSprite && assetCache_ && !node.fileData.path.empty()) {
            const QImage tex = assetCache_->getSpriteImage(node.fileData);
            if (!tex.isNull()) {
                sizeWValue = tex.width();
                sizeHValue = tex.height();
            }
        } else if (isTextBMFont && assetCache_ && !node.bmFontFileData.path.empty()) {
            if (const auto* bm = assetCache_->getBmFont(node.bmFontFileData)) {
                const QString text = QString::fromStdString(node.labelText);
                double maxW = 0.0;
                double curW = 0.0;
                int lines = 1;
                for (const QChar ch : text) {
                    if (ch == QLatin1Char('\n')) {
                        maxW = std::max(maxW, curW);
                        curW = 0.0;
                        ++lines;
                        continue;
                    }
                    auto it = bm->glyphs.find(ch.unicode());
                    if (it != bm->glyphs.end()) {
                        curW += it->second.xadvance;
                    }
                }
                maxW = std::max(maxW, curW);
                if (maxW > 0.0 && bm->lineHeight > 0) {
                    sizeWValue = maxW;
                    sizeHValue = static_cast<double>(lines * bm->lineHeight);
                }
            }
        } else if (isTextAtlas && node.charWidth > 0 && node.charHeight > 0) {
            const QString text = QString::fromStdString(node.labelText);
            if (!text.isEmpty()) {
                sizeWValue = static_cast<double>(text.size() * node.charWidth);
                sizeHValue = static_cast<double>(node.charHeight);
            }
        } else if (sizePercent) {
            if (const auto* parent = doc_->session().parentOf(path)) {
                if (parent->size.x > 0.0f) sizeWValue = node.size.x / parent->size.x * 100.0;
                if (parent->size.y > 0.0f) sizeHValue = node.size.y / parent->size.y * 100.0;
            }
        }

        szWrapper = new QWidget(xfBox);
        auto* szVLayout = new QVBoxLayout(szWrapper);
        szVLayout->setContentsMargins(0, 0, 0, 0);
        szVLayout->setSpacing(4);

        auto* szRow = new QWidget(szWrapper);
        auto* szLayout = new QHBoxLayout(szRow);
        szLayout->setContentsMargins(0, 0, 0, 0);
        szLayout->setSpacing(4);

        if (isReadOnlySize) {
            const QString tip = isSprite
                                    ? QStringLiteral("Sprite 尺寸自动与当前贴图原始尺寸保持一致")
                                    : QStringLiteral("该控件尺寸由字体与文本内容自动计算");
            const QString gray = QStringLiteral("color: #8b919d; background: transparent; border: none;");
            int spinTextInset = 0;
            {
                QDoubleSpinBox probe(szRow);
                probe.ensurePolished();
                QStyleOptionSpinBox opt;
                opt.initFrom(&probe);
                const QRect edit = probe.style()->subControlRect(
                    QStyle::CC_SpinBox, &opt, QStyle::SC_SpinBoxEditField, &probe);
                spinTextInset = std::max(0, edit.x());
                if (auto* line = probe.findChild<QLineEdit*>()) {
                    QStyleOptionFrame frame;
                    frame.initFrom(line);
                    const QRect contents =
                        line->style()->subElementRect(QStyle::SE_LineEditContents, &frame, line);
                    spinTextInset += std::max(0, contents.x());
                }
            }
            auto addGrayNumber = [&](const QString& caption, const QString& objectName, double value) {
                auto* cap = makeAxisLabel(caption, szRow);
                cap->setStyleSheet(gray);
                auto* number = new QLabel(formatSizeNumber(value), szRow);
                number->setObjectName(objectName);
                number->setStyleSheet(gray);
                number->setIndent(spinTextInset);
                number->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
                number->setToolTip(tip);
                szLayout->addWidget(cap);
                szLayout->addWidget(number, 1);
            };
            addGrayNumber(QStringLiteral("W"), QStringLiteral("label_size_w"), sizeWValue);
            addGrayNumber(QStringLiteral("H"), QStringLiteral("label_size_h"), sizeHValue);
            auto* unitGap = new QWidget(szRow);
            unitGap->setFixedWidth(kUnitWidth);
            szLayout->addWidget(unitGap);
        } else {
            auto* spW = makeFloatSpin(0.0, 99999.0, 1.0, 2, sizeWValue, szRow);
            spW->setObjectName(QStringLiteral("spin_size_w"));
            auto* spH = makeFloatSpin(0.0, 99999.0, 1.0, 2, sizeHValue, szRow);
            spH->setObjectName(QStringLiteral("spin_size_h"));
            if (sizePercent) {
                spW->setDecimals(2);
                spH->setDecimals(2);
                spW->setSuffix(QStringLiteral(" %"));
                spH->setSuffix(QStringLiteral(" %"));
            }

            auto applySz = [this, path, spW, spH, sizePercent]() {
                if (!doc_) return;
                double w = spW->value();
                double h = spH->value();
                if (sizePercent) {
                    if (const auto* parent = doc_->session().parentOf(path)) {
                        w = w / 100.0 * parent->size.x;
                        h = h / 100.0 * parent->size.y;
                    } else {
                        return;
                    }
                    bool ok = doc_->session().setNodeSize(path,
                                                          static_cast<float>(w),
                                                          static_cast<float>(h),
                                                          "insp-size-percent");
                    if (ok) {
                        doc_->session().setNodeAttr(path, "PercentWidthEnabled", "True",
                                                    "", "insp-size-percent");
                        doc_->session().setNodeAttr(path, "PercentHeightEnabled", "True",
                                                    "", "insp-size-percent");
                        doc_->session().setNodeAttr(path, "PercentWidthEnable", "True",
                                                    "", "insp-size-percent");
                        doc_->session().setNodeAttr(path, "PercentHeightEnable", "True",
                                                    "", "insp-size-percent");
                        emit propertyEdited();
                    }
                } else {
                    if (doc_->session().setNodeSize(path,
                                                    static_cast<float>(w),
                                                    static_cast<float>(h),
                                                    "insp-size")) {
                        emit propertyEdited();
                    }
                }
            };
            connect(spW, &QDoubleSpinBox::valueChanged, this, [applySz](double) { applySz(); });
            connect(spH, &QDoubleSpinBox::valueChanged, this, [applySz](double) { applySz(); });

            auto* unitSz = makeUnitCombo(sizeUnitMode_, szRow);
            connect(unitSz, qOverload<int>(&QComboBox::currentIndexChanged), this,
                    [this, rebuildTransformForm](int idx) {
                        sizeUnitMode_ = idx == 0 ? 0 : 1;
                        rebuildTransformForm();
                    });

            szLayout->addWidget(makeAxisLabel(QStringLiteral("W"), szRow));
            szLayout->addWidget(spW, 1);
            szLayout->addWidget(makeAxisLabel(QStringLiteral("H"), szRow));
            szLayout->addWidget(spH, 1);
            szLayout->addWidget(unitSz);
        }
        szVLayout->addWidget(szRow);

        if (isTextureReset || isTextLikeReset) {
            auto* resetRow = new QWidget(szWrapper);
            auto* resetLayout = new QHBoxLayout(resetRow);
            resetLayout->setContentsMargins(0, 0, 0, 0);
            resetLayout->setSpacing(4);
            auto* btnResetSize = new QPushButton(QStringLiteral("重置尺寸"), resetRow);
            btnResetSize->setObjectName(QStringLiteral("btn_reset_size"));
            if (isTextureReset) {
                auto primaryTextureOf = [](const csdstudio::core::SceneNode& n)
                    -> std::pair<std::string, const csdstudio::core::ResourceSpec*> {
                    if (n.ctype == "ImageViewObjectData") return {"FileData", &n.fileData};
                    if (n.ctype == "ButtonObjectData") return {"NormalFileData", &n.normalFileData};
                    if (n.ctype == "CheckBoxObjectData") return {"NormalBackFileData", &n.normalBackFileData};
                    if (n.ctype == "SliderObjectData") return {"BackGroundData", &n.barFileData};
                    if (n.ctype == "LoadingBarObjectData") return {"ImageFileData", &n.imageFileData};
                    return {"", nullptr};
                };
                const auto [tag, specPtr] = primaryTextureOf(node);
                const bool hasTexture = assetCache_ && specPtr && !specPtr->path.empty() &&
                                        !assetCache_->getSpriteImage(*specPtr).isNull();
                btnResetSize->setEnabled(hasTexture);
                btnResetSize->setToolTip(hasTexture
                                             ? QStringLiteral("将尺寸重置为当前贴图的原始像素尺寸")
                                             : QStringLiteral("当前未设置有效贴图资源"));
                connect(btnResetSize, &QPushButton::clicked, this, [this, path, primaryTextureOf]() {
                    if (!doc_) return;
                    const auto* cur = doc_->session().nodeAt(path);
                    if (!cur) return;
                    const auto [curTag, curSpec] = primaryTextureOf(*cur);
                    if (curSpec && syncNodeSizeToTexture(path, curTag, *curSpec)) {
                        emit propertyEdited();
                        scheduleInspectorRebuild();
                    }
                });
            } else {
                btnResetSize->setToolTip(QStringLiteral("将尺寸重置为当前文字的自然宽高"));
                connect(btnResetSize, &QPushButton::clicked, this, [this, path]() {
                    if (!doc_ || !assetCache_) return;
                    const auto* cur = doc_->session().nodeAt(path);
                    if (!cur) return;
                    QString sample = QString::fromStdString(cur->labelText);
                    if (sample.isEmpty() && cur->ctype == "TextFieldObjectData") {
                        sample = QString::fromStdString(cur->placeHolderText);
                    }
                    const QFont font = assetCache_->getFont(cur->fontResource, cur->fontName, cur->fontSize);
                    const QFontMetricsF fm(font);
                    const QStringList lines = sample.split(QLatin1Char('\n'));
                    double w = 0.0;
                    for (const QString& ln : lines) {
                        w = std::max(w, static_cast<double>(fm.horizontalAdvance(ln)));
                    }
                    const double h = std::max(1, static_cast<int>(lines.size())) *
                                     std::max(1.0, static_cast<double>(fm.height()));
                    const float targetW = static_cast<float>(std::ceil(std::max(w, 10.0)));
                    const float targetH = static_cast<float>(std::ceil(h));
                    if (doc_->session().setNodeSize(path, targetW, targetH, "insp-reset-size")) {
                        emit propertyEdited();
                        scheduleInspectorRebuild();
                    }
                });
            }
            resetLayout->addWidget(btnResetSize);
            resetLayout->addStretch(1);
            szVLayout->addWidget(resetRow);
        }
    }

    if (!node.isSceneRoot) {
        // AnchorPoint X / Y
        auto* ancRow = new QWidget(xfBox);
        auto* ancLayout = new QHBoxLayout(ancRow);
        ancLayout->setContentsMargins(0, 0, 0, 0);
        ancLayout->setSpacing(4);
        auto* spAx = makeFloatSpin(-5.0, 5.0, 0.05, 4, node.anchorPoint.x, ancRow);
        spAx->setObjectName(QStringLiteral("spin_anchor_x"));
        auto* spAy = makeFloatSpin(-5.0, 5.0, 0.05, 4, node.anchorPoint.y, ancRow);
        spAy->setObjectName(QStringLiteral("spin_anchor_y"));
        auto applyAnc = [this, path, spAx, spAy]() {
            if (doc_ && doc_->session().setNodeAnchor(path,
                                                      static_cast<float>(spAx->value()),
                                                      static_cast<float>(spAy->value()),
                                                      "insp-anc")) {
                emit propertyEdited();
            }
        };
        connect(spAx, &QDoubleSpinBox::valueChanged, this, [applyAnc](double) { applyAnc(); });
        connect(spAy, &QDoubleSpinBox::valueChanged, this, [applyAnc](double) { applyAnc(); });
        auto* btnCenterAnc = new QPushButton(QStringLiteral("居中"), ancRow);
        btnCenterAnc->setFixedWidth(40);
        connect(btnCenterAnc, &QPushButton::clicked, this, [spAx, spAy, applyAnc]() {
            const QSignalBlocker b1(spAx), b2(spAy);
            spAx->setValue(0.5);
            spAy->setValue(0.5);
            applyAnc();
        });
        ancLayout->addWidget(new QLabel(QStringLiteral("X"), ancRow));
        ancLayout->addWidget(spAx, 1);
        ancLayout->addWidget(new QLabel(QStringLiteral("Y"), ancRow));
        ancLayout->addWidget(spAy, 1);
        ancLayout->addWidget(btnCenterAnc);

        // 锚点九宫格预设：三行三列对应「上中下 × 左中右」。
        // CSD 坐标系 Y 轴向上，因此 y=1 为节点顶部（视觉上方），y=0 为底部。
        auto* ancGridRow = new QWidget(xfBox);
        auto* ancGridLayout = new QVBoxLayout(ancGridRow);
        ancGridLayout->setContentsMargins(0, 0, 0, 0);
        ancGridLayout->setSpacing(2);
        auto* ancGrid = new QGridLayout;
        ancGrid->setContentsMargins(0, 0, 0, 0);
        ancGrid->setSpacing(2);
        for (int row = 0; row < 3; ++row) {
            for (int col = 0; col < 3; ++col) {
                const double ax = kAnchorPresets[row][col][0];
                const double ay = kAnchorPresets[row][col][1];
                const QString tip = QString::fromUtf8(
                    row == 0 ? "上" : (row == 1 ? "中" : "下"));
                const QString side = QString::fromUtf8(
                    col == 0 ? "左" : (col == 1 ? "中" : "右"));
                auto* btn = new QPushButton(QStringLiteral("·"), ancGridRow);
                btn->setObjectName(QStringLiteral("btn_anchor_preset_%1_%2").arg(row).arg(col));
                btn->setFixedSize(22, 20);
                btn->setToolTip(QStringLiteral("锚点 %1%2").arg(side, tip));
                btn->setProperty("anchorRow", row);
                btn->setProperty("anchorCol", col);
                const bool isCurrent =
                    std::fabs(node.anchorPoint.x - ax) < 1e-4 &&
                    std::fabs(node.anchorPoint.y - ay) < 1e-4;
                applyAnchorPresetStyle(btn, isCurrent, row == 1 && col == 1);
                connect(btn, &QPushButton::clicked, this,
                        [spAx, spAy, applyAnc, ax, ay]() {
                            {
                                const QSignalBlocker b1(spAx), b2(spAy);
                                spAx->setValue(ax);
                                spAy->setValue(ay);
                            }
                            applyAnc();
                        });
                ancGrid->addWidget(btn, row, col);
            }
        }
        ancGridLayout->addLayout(ancGrid);
        xfForm->addRow(QStringLiteral("锚点预设"), ancGridRow);
        xfForm->addRow(QStringLiteral("锚点"), ancRow);
        if (posRow) xfForm->addRow(QStringLiteral("坐标"), posRow);
        if (szWrapper) xfForm->addRow(QStringLiteral("尺寸"), szWrapper);

        // Scale X / Y
        auto* scRow = new QWidget(xfBox);
        auto* scLayout = new QHBoxLayout(scRow);
        scLayout->setContentsMargins(0, 0, 0, 0);
        scLayout->setSpacing(4);
        auto* spSx = makeFloatSpin(-100.0, 100.0, 0.05, 4, node.scale.x, scRow);
        spSx->setObjectName(QStringLiteral("spin_scale_x"));
        auto* spSy = makeFloatSpin(-100.0, 100.0, 0.05, 4, node.scale.y, scRow);
        spSy->setObjectName(QStringLiteral("spin_scale_y"));
        auto* btnScaleLink = makeScaleLinkButton(scaleLinked_, scRow);
        auto lastScale = std::make_shared<std::pair<double, double>>(spSx->value(), spSy->value());
        connect(btnScaleLink, &QToolButton::toggled, this, [this](bool on) { scaleLinked_ = on; });
        auto applyScale = [this, path, spSx, spSy, lastScale]() {
            lastScale->first = spSx->value();
            lastScale->second = spSy->value();
            if (doc_ && doc_->session().setNodeScale(path,
                                                     static_cast<float>(spSx->value()),
                                                     static_cast<float>(spSy->value()),
                                                     "insp-scale")) {
                emit propertyEdited();
            }
        };
        connect(spSx, &QDoubleSpinBox::valueChanged, this,
                [this, spSy, lastScale, applyScale](double newX) {
                    if (scaleLinked_) {
                        const double oldX = lastScale->first;
                        const double oldY = lastScale->second;
                        const double newY = std::abs(oldX) > 1e-6 ? oldY * (newX / oldX) : newX;
                        const QSignalBlocker b(spSy);
                        spSy->setValue(std::clamp(newY, spSy->minimum(), spSy->maximum()));
                    }
                    applyScale();
                });
        connect(spSy, &QDoubleSpinBox::valueChanged, this,
                [this, spSx, lastScale, applyScale](double newY) {
                    if (scaleLinked_) {
                        const double oldX = lastScale->first;
                        const double oldY = lastScale->second;
                        const double newX = std::abs(oldY) > 1e-6 ? oldX * (newY / oldY) : newY;
                        const QSignalBlocker b(spSx);
                        spSx->setValue(std::clamp(newX, spSx->minimum(), spSx->maximum()));
                    }
                    applyScale();
                });
        scLayout->addWidget(new QLabel(QStringLiteral("X"), scRow));
        scLayout->addWidget(spSx, 1);
        scLayout->addWidget(btnScaleLink);
        scLayout->addWidget(new QLabel(QStringLiteral("Y"), scRow));
        scLayout->addWidget(spSy, 1);

        // Rotation (synchronized RotationSkewX == RotationSkewY to prevent native assertion!)
        auto* rotRow = new QWidget(xfBox);
        auto* rotLayout = new QHBoxLayout(rotRow);
        rotLayout->setContentsMargins(0, 0, 0, 0);
        rotLayout->setSpacing(6);
        auto* spRot = makeFloatSpin(-3600.0, 3600.0, 1.0, 2, node.rotationSkew.x, rotRow);
        spRot->setToolTip(QStringLiteral(
            "同时写入 RotationSkewX / RotationSkewY（常规 2D 旋转）；需要分别设置倾斜请用下方 Skew X/Y"));
        rotLayout->addWidget(spRot, 1);

        // FlipX / FlipY stay on their own row, shown only for Sprite / Image / Button.
        flipRow = new QWidget(xfBox);
        auto* flipLayout = new QHBoxLayout(flipRow);
        flipLayout->setContentsMargins(0, 0, 0, 0);
        flipLayout->setSpacing(10);
        auto* chkFx = new QCheckBox(QStringLiteral("水平翻转"), flipRow);
        chkFx->setChecked(node.flipX);
        connect(chkFx, &QCheckBox::toggled, this, [this, path](bool c) {
            if (doc_ && doc_->session().setNodeAttr(path, "FlipX", csdstudio::core::CsdEditorSession::formatBool(c))) {
                emit propertyEdited();
            }
        });
        auto* chkFy = new QCheckBox(QStringLiteral("垂直翻转"), flipRow);
        chkFy->setChecked(node.flipY);
        connect(chkFy, &QCheckBox::toggled, this, [this, path](bool c) {
            if (doc_ && doc_->session().setNodeAttr(path, "FlipY", csdstudio::core::CsdEditorSession::formatBool(c))) {
                emit propertyEdited();
            }
        });
        flipLayout->addWidget(chkFx);
        flipLayout->addWidget(chkFy);
        flipLayout->addStretch(1);
        if (!showFlip) flipRow->hide();

        // Skew X / Y (RotationSkewX / RotationSkewY). Legitimately editable as a skew pair, and
        // legacy/imported CSDs often carry mismatched values that trip the native
        // CCNode::getRotation() assertion — expose both so they can be inspected and aligned.
        auto* skewRow = new QWidget(xfBox);
        auto* skewLayout = new QHBoxLayout(skewRow);
        skewLayout->setContentsMargins(0, 0, 0, 0);
        skewLayout->setSpacing(4);
        auto* spSkewX = makeFloatSpin(-3600.0, 3600.0, 1.0, 4, node.rotationSkew.x, skewRow);
        spSkewX->setObjectName(QStringLiteral("spin_skew_x"));
        spSkewX->setToolTip(QStringLiteral("RotationSkewX"));
        auto* spSkewY = makeFloatSpin(-3600.0, 3600.0, 1.0, 4, node.rotationSkew.y, skewRow);
        spSkewY->setObjectName(QStringLiteral("spin_skew_y"));
        spSkewY->setToolTip(QStringLiteral("RotationSkewY"));
        skewLayout->addWidget(new QLabel(QStringLiteral("X"), skewRow));
        skewLayout->addWidget(spSkewX, 1);
        skewLayout->addWidget(new QLabel(QStringLiteral("Y"), skewRow));
        skewLayout->addWidget(spSkewY, 1);

        auto* skewLabel = new QLabel(xfBox);
        // Compare the raw session values so tiny residuals still raise the hint;
        // falling back to the spins keeps this working before a document is bound.
        auto updateSkewIndicator = [this, path, skewLabel, spSkewX, spSkewY]() {
            float rx = static_cast<float>(spSkewX->value());
            float ry = static_cast<float>(spSkewY->value());
            if (doc_) {
                if (const auto* skewNode = doc_->session().nodeAt(path)) {
                    rx = skewNode->rotationSkew.x;
                    ry = skewNode->rotationSkew.y;
                }
            }
            const bool mismatch = rx != ry;
            skewLabel->setText(mismatch ? QStringLiteral("倾斜 ⚠")
                                        : QStringLiteral("倾斜"));
            skewLabel->setToolTip(
                mismatch
                    ? QStringLiteral("RotationSkewX 与 RotationSkewY 不一致：native 下 "
                                     "CCNode::getRotation() 可能断言，建议把 X/Y 调整为一致")
                    : QStringLiteral("对应 CSD 的 RotationSkewX / RotationSkewY"));
        };
        updateSkewIndicator();

        auto applySkew = [this, path, spSkewX, spSkewY, updateSkewIndicator]() {
            if (doc_ && doc_->session().setNodeRotationSkew(path,
                                                            static_cast<float>(spSkewX->value()),
                                                            static_cast<float>(spSkewY->value()),
                                                            "insp-skew")) {
                emit propertyEdited();
            }
            updateSkewIndicator();
        };
        connect(spSkewX, &QDoubleSpinBox::valueChanged, this,
                [spRot, applySkew](double v) {
                    { QSignalBlocker blocker(spRot); spRot->setValue(v); }
                    applySkew();
                });
        connect(spSkewY, &QDoubleSpinBox::valueChanged, this,
                [applySkew](double) { applySkew(); });
        connect(spRot, &QDoubleSpinBox::valueChanged, this,
                [this, path, spSkewX, spSkewY, updateSkewIndicator](double deg) {
                    const float f = static_cast<float>(deg);
                    {
                        QSignalBlocker bx(spSkewX);
                        QSignalBlocker by(spSkewY);
                        spSkewX->setValue(deg);
                        spSkewY->setValue(deg);
                    }
                    if (doc_ && doc_->session().setNodeRotationSkew(path, f, f, "insp-rot")) {
                        emit propertyEdited();
                    }
                    updateSkewIndicator();
                });

        genForm->addRow(QStringLiteral("缩放"), scRow);
        genForm->addRow(QStringLiteral("旋转"), rotRow);
        genForm->addRow(skewLabel, skewRow);

        // Margins (L / R / T / B) — 3×3 边缘示意图：上=Top、下=Bottom、左=Left、右=Right，
        // 中心格子显示节点轮廓，直观对应四条边缘的吸附边距。
        auto* mgRow = new QWidget(xfBox);
        auto* mgGrid = new QGridLayout(mgRow);
        mgGrid->setContentsMargins(0, 0, 0, 0);
        mgGrid->setHorizontalSpacing(3);
        mgGrid->setVerticalSpacing(3);
        auto* spML = makeFloatSpin(-99999, 99999, 1.0, 1, node.leftMargin, mgRow);
        spML->setObjectName(QStringLiteral("spin_margin_l"));
        spML->setToolTip(QStringLiteral("LeftMargin (左边缘)"));
        auto* spMR = makeFloatSpin(-99999, 99999, 1.0, 1, node.rightMargin, mgRow);
        spMR->setObjectName(QStringLiteral("spin_margin_r"));
        spMR->setToolTip(QStringLiteral("RightMargin (右边缘)"));
        auto* spMT = makeFloatSpin(-99999, 99999, 1.0, 1, node.topMargin, mgRow);
        spMT->setObjectName(QStringLiteral("spin_margin_t"));
        spMT->setToolTip(QStringLiteral("TopMargin (上边缘)"));
        auto* spMB = makeFloatSpin(-99999, 99999, 1.0, 1, node.bottomMargin, mgRow);
        spMB->setObjectName(QStringLiteral("spin_margin_b"));
        spMB->setToolTip(QStringLiteral("BottomMargin (下边缘)"));

        // 边距是布局约束：改边距即移动节点（Position / 其余边距 / PrePosition 同步写回）。
        connect(spML, &QDoubleSpinBox::valueChanged, this, [this, path](double v) {
            if (doc_ && doc_->session().setNodeMargin(path, "LeftMargin", static_cast<float>(v), "insp-ml")) emit propertyEdited();
        });
        connect(spMR, &QDoubleSpinBox::valueChanged, this, [this, path](double v) {
            if (doc_ && doc_->session().setNodeMargin(path, "RightMargin", static_cast<float>(v), "insp-mr")) emit propertyEdited();
        });
        connect(spMT, &QDoubleSpinBox::valueChanged, this, [this, path](double v) {
            if (doc_ && doc_->session().setNodeMargin(path, "TopMargin", static_cast<float>(v), "insp-mt")) emit propertyEdited();
        });
        connect(spMB, &QDoubleSpinBox::valueChanged, this, [this, path](double v) {
            if (doc_ && doc_->session().setNodeMargin(path, "BottomMargin", static_cast<float>(v), "insp-mb")) emit propertyEdited();
        });
        auto* mgCenter = new QLabel(QStringLiteral("边缘吸附"), mgRow);
        mgCenter->setAlignment(Qt::AlignCenter);
        mgCenter->setStyleSheet(QStringLiteral(
            "QLabel { color: #6f7682; font-size: 10px; border: 1px dashed #4a4d57; "
            "border-radius: 4px; padding: 8px 4px; }"));
        mgGrid->addWidget(spMT, 0, 1);
        mgGrid->addWidget(spML, 1, 0);
        mgGrid->addWidget(mgCenter, 1, 1);
        mgGrid->addWidget(spMR, 1, 2);
        mgGrid->addWidget(spMB, 2, 1);
        xfForm->addRow(QStringLiteral("边距 (L/R/T/B)"), mgRow);

        // 适配 (Stretch / Edge)：设计分辨率变化时节点如何拉伸 / 贴边。
        auto* adaptRow = new QWidget(xfBox);
        auto* adaptLayout = new QGridLayout(adaptRow);
        adaptLayout->setContentsMargins(0, 0, 0, 0);
        adaptLayout->setHorizontalSpacing(4);
        adaptLayout->setVerticalSpacing(3);

        auto* chkStretchW = new QCheckBox(QStringLiteral("拉伸宽"), adaptRow);
        chkStretchW->setChecked(node.stretchWidthEnabled);
        chkStretchW->setToolTip(QStringLiteral("StretchWidthEnable：宽度随父容器等比例拉伸"));
        auto* chkStretchH = new QCheckBox(QStringLiteral("拉伸高"), adaptRow);
        chkStretchH->setChecked(node.stretchHeightEnabled);
        chkStretchH->setToolTip(QStringLiteral("StretchHeightEnable：高度随父容器等比例拉伸"));

        // File values are the Cocos Studio 3.10 enum names. BottomEdge is the
        // bottom pin; BothEdge pins both sides. The label is only for display.
        auto* edgeH = new QComboBox(adaptRow);
        edgeH->addItem(QStringLiteral("不贴边"), QString());
        edgeH->addItem(QStringLiteral("左边缘 (LeftEdge)"), QStringLiteral("LeftEdge"));
        edgeH->addItem(QStringLiteral("右边缘 (RightEdge)"), QStringLiteral("RightEdge"));
        edgeH->addItem(QStringLiteral("左右边缘 (BothEdge)"), QStringLiteral("BothEdge"));
        edgeH->setToolTip(QStringLiteral("HorizontalEdge：LeftEdge / RightEdge / BothEdge"));
        const auto selectEdge = [](QComboBox* combo, const std::string& value) {
            const QString text = QString::fromStdString(value);
            int idx = text.isEmpty() ? 0 : combo->findData(text);
            if (idx < 0 && !text.isEmpty()) {
                combo->addItem(text, text);
                idx = combo->count() - 1;
            }
            combo->setCurrentIndex(std::max(0, idx));
        };
        selectEdge(edgeH, node.horizontalEdge);

        auto* edgeV = new QComboBox(adaptRow);
        edgeV->addItem(QStringLiteral("不贴边"), QString());
        edgeV->addItem(QStringLiteral("下边缘 (BottomEdge)"), QStringLiteral("BottomEdge"));
        edgeV->addItem(QStringLiteral("上边缘 (TopEdge)"), QStringLiteral("TopEdge"));
        edgeV->addItem(QStringLiteral("上下边缘 (BothEdge)"), QStringLiteral("BothEdge"));
        edgeV->setToolTip(QStringLiteral("VerticalEdge：BottomEdge / TopEdge / BothEdge"));
        selectEdge(edgeV, node.verticalEdge);

        connect(chkStretchW, &QCheckBox::toggled, this, [this, path](bool on) {
            if (!doc_) return;
            const bool changed = on
                ? doc_->session().setNodeAttr(path, "StretchWidthEnable",
                      csdstudio::core::CsdEditorSession::formatBool(true), "", "insp-stretch-w")
                : doc_->session().removeNodeAttr(path, "StretchWidthEnable");
            if (changed) emit propertyEdited();
        });
        connect(chkStretchH, &QCheckBox::toggled, this, [this, path](bool on) {
            if (!doc_) return;
            const bool changed = on
                ? doc_->session().setNodeAttr(path, "StretchHeightEnable",
                      csdstudio::core::CsdEditorSession::formatBool(true), "", "insp-stretch-h")
                : doc_->session().removeNodeAttr(path, "StretchHeightEnable");
            if (changed) emit propertyEdited();
        });
        connect(edgeH, qOverload<int>(&QComboBox::currentIndexChanged), this,
                [this, path, edgeH](int) {
                    const QString text = edgeH->currentData().toString();
                    if (!doc_) return;
                    const bool changed = text.isEmpty()
                        ? doc_->session().removeNodeAttr(path, "HorizontalEdge")
                        : doc_->session().setNodeAttr(path, "HorizontalEdge",
                              text.toStdString(), "", "insp-edge-h");
                    if (changed) emit propertyEdited();
                });
        connect(edgeV, qOverload<int>(&QComboBox::currentIndexChanged), this,
                [this, path, edgeV](int) {
                    const QString text = edgeV->currentData().toString();
                    if (!doc_) return;
                    const bool changed = text.isEmpty()
                        ? doc_->session().removeNodeAttr(path, "VerticalEdge")
                        : doc_->session().setNodeAttr(path, "VerticalEdge",
                              text.toStdString(), "", "insp-edge-v");
                    if (changed) emit propertyEdited();
                });

        adaptLayout->addWidget(chkStretchW, 0, 0);
        adaptLayout->addWidget(chkStretchH, 0, 1);
        adaptLayout->addWidget(new QLabel(QStringLiteral("横"), adaptRow), 1, 0);
        adaptLayout->addWidget(edgeH, 1, 1);
        adaptLayout->addWidget(new QLabel(QStringLiteral("纵"), adaptRow), 2, 0);
        adaptLayout->addWidget(edgeV, 2, 1);
        xfForm->addRow(QStringLiteral("适配 (拉伸/贴边)"), adaptRow);
    }
    if (node.isSceneRoot && szWrapper) {
        xfForm->addRow(QStringLiteral("尺寸"), szWrapper);
    }
    mainLayout->addWidget(xfBox);

    // 不透明度和颜色属于常规。文本 / 输入框的颜色放到特性里的字体风格。
    if (showOpacity) {
        auto* opRow = new QWidget(genBox);
        auto* opLayout = new QHBoxLayout(opRow);
        opLayout->setContentsMargins(0, 0, 0, 0);
        opLayout->setSpacing(6);

        auto* opacitySlider = makeOpacitySlider(node.alpha, opRow);
        opacitySlider->setObjectName(QStringLiteral("slider_opacity"));
        auto* spAlpha = makeIntSpin(0, 255, node.alpha, opRow);
        spAlpha->setObjectName(QStringLiteral("spin_opacity"));
        spAlpha->setFixedWidth(58);
        auto applyAlpha = [this, path](int a) {
            if (doc_ && doc_->session().setNodeAttr(path, "Alpha", std::to_string(a), "Change Alpha", "insp-alpha")) {
                emit propertyEdited();
            }
        };
        connect(opacitySlider, &QSlider::valueChanged, this, [spAlpha, applyAlpha](int a) {
            {
                const QSignalBlocker b(spAlpha);
                spAlpha->setValue(a);
            }
            applyAlpha(a);
        });
        connect(spAlpha, &QSpinBox::valueChanged, this, [opacitySlider, applyAlpha](int a) {
            {
                const QSignalBlocker b(opacitySlider);
                opacitySlider->setValue(a);
            }
            applyAlpha(a);
        });

        opLayout->addWidget(opacitySlider, 1);
        opLayout->addWidget(spAlpha);
        genForm->addRow(QStringLiteral("不透明度"), opRow);

        sharedColorEdit = new ColorEditWidget(node.color, genBox);
        sharedColorEdit->colorCommitted = [this, path](const csdstudio::core::ColorRGBA& next) {
            if (doc_ && doc_->session().setNodeColor(path, "CColor", next, true)) {
                emit propertyEdited();
                scheduleInspectorRebuild();
            }
        };
        if (showGeneralColor) {
            genForm->addRow(QStringLiteral("颜色"), sharedColorEdit);
        }
    }
    if (showFlip && flipRow) {
        genForm->addRow(QStringLiteral("翻转"), flipRow);
    }
    mainLayout->addWidget(genBox);

    // Helper lambda to add a ResourceSpec picker row
    auto addResourcePickerRow = [this, path](QFormLayout* form,
                                             const QString& label,
                                             const std::string& xmlTag,
                                             const csdstudio::core::ResourceSpec& spec,
                                             const QString& fileFilter,
                                             QWidget* parent,
                                             bool allowAtlasPicker = false,
                                             bool allowClear = false) {
        auto* row = new QWidget(parent);
        auto* h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(4);

        auto* edit = new ResourceDropLineEdit(row);
        edit->setText(QString::fromStdString(spec.path));
        edit->setPlaceholderText(QStringLiteral("相对路径（可从左侧资源树拖入）..."));
        edit->setToolTip((spec.plist.empty()
                              ? QString::fromStdString(spec.path)
                              : QStringLiteral("Path: %1\nPlist: %2")
                                    .arg(QString::fromStdString(spec.path), QString::fromStdString(spec.plist))) +
                         QStringLiteral("\n可直接从左侧资源目录拖入文件")
                         + (allowAtlasPicker
                                ? QStringLiteral("\n被图集引用的源图会自动写成 MarkedSubImage")
                                : QString()));
        connect(edit, &QLineEdit::editingFinished, this, [this, path, xmlTag, spec, edit]() {
            if (!doc_) return;
            const QString typed = edit->text().trimmed();
            csdstudio::core::ResourceSpec next = spec;
            next.path = typed.toStdString();
            if (next.type == "Default" && !next.path.empty()) next.type = "Normal";
            // Typing the path of an image that is packed into an atlas upgrades a loose
            // reference to a sub-image one, so it is exported with the atlas like a
            // dropped/browsed file. Replacing an atlas frame with an unpacked image
            // downgrades it back to a loose reference. Only runs when the text actually
            // changed, so plain focus-out keeps the node's existing type/plist.
            const bool pathTextChanged = typed != QString::fromStdString(spec.path);
            if (pathTextChanged && !typed.isEmpty() && isImageResourcePath(next.path)) {
                AtlasSourceMatch match;
                if (findAtlasSourceMatch(paths_, typed, QString::fromStdString(spec.plist),
                                         &match)) {
                    next.type = (spec.type == "PlistSubImage") ? "PlistSubImage"
                                                               : "MarkedSubImage";
                    next.path = match.frameKey.toStdString();
                    next.plist = match.plistRelative.toStdString();
                } else if (!spec.plist.empty() && spec.type != "PlistSubImage" &&
                           !paths_.resolveAsset(next.path).empty()) {
                    next.type = "Normal";
                    next.plist.clear();
                }
            }
            const bool pathEdited = next.path != spec.path || next.type != spec.type;
            const bool changed = doc_->session().setNodeResource(path, xmlTag, next);
            // Only adopt the texture size when the user actually edited the path;
            // plain focus-out must not reset a deliberately scaled node.
            const bool resized =
                pathEdited && syncNodeSizeToTexture(path, xmlTag, next);
            if (changed || resized) {
                emit propertyEdited();
                scheduleInspectorRebuild();
            }
        });

        auto applyChosenResource = [this, path, xmlTag, spec, edit](const QString& chosen) {
            if (!doc_ || chosen.isEmpty()) return;
            csdstudio::core::ResourceSpec next = spec;
            next.path = paths_.toRelativeAssetPath(pathFromQString(chosen));
            next.type = "Normal";
            next.plist.clear();
            // A file that a `.csi` packs into an atlas must stay a sub-image reference;
            // writing a loose path here makes the runtime (and the CSB exporter) look for
            // an unpacked copy that is not published.
            AtlasSourceMatch match;
            if (isImageResourcePath(next.path) &&
                findAtlasSourceMatch(paths_, chosen, QString::fromStdString(spec.plist),
                                     &match)) {
                next.type = (spec.type == "PlistSubImage") ? "PlistSubImage"
                                                           : "MarkedSubImage";
                next.path = match.frameKey.toStdString();
                next.plist = match.plistRelative.toStdString();
            }
            const bool changed = doc_->session().setNodeResource(path, xmlTag, next);
            const bool resized = syncNodeSizeToTexture(path, xmlTag, next);
            edit->setText(QString::fromStdString(next.path));
            // Always notify: re-dropping the same path after the underlying file
            // was regenerated must still repaint the canvas with the new pixels.
            emit propertyEdited();
            if (changed || resized) {
                scheduleInspectorRebuild();
            }
        };

        edit->acceptsPath = [fileFilter](const QString& filePath) {
            return resourceFilterAccepts(fileFilter, filePath);
        };
        edit->applyPath = applyChosenResource;
        if (allowAtlasPicker) {
            // A frame dragged from an expanded atlas .plist already names the plist and
            // the exact frame key, so it needs no source-file lookup.
            edit->applyAtlasFrame = [this, path, xmlTag, spec, edit](
                                        const AtlasFrameDragPayload& payload) {
                if (!doc_ || payload.frameName.isEmpty() || payload.plistPath.isEmpty()) return;
                csdstudio::core::ResourceSpec next = spec;
                next.type = (spec.type == "PlistSubImage") ? "PlistSubImage"
                                                           : "MarkedSubImage";
                next.path = payload.frameName.toStdString();
                next.plist = payload.plistPath.toStdString();
                const bool changed = doc_->session().setNodeResource(path, xmlTag, next);
                const bool resized = syncNodeSizeToTexture(path, xmlTag, next);
                edit->setText(payload.frameName);
                emit propertyEdited();
                if (changed || resized) {
                    scheduleInspectorRebuild();
                }
            };
        }

        auto* btnBrowse = new QPushButton(QStringLiteral("…"), row);
        btnBrowse->setFixedWidth(26);
        connect(btnBrowse, &QPushButton::clicked, this, [this, fileFilter, applyChosenResource]() {
            if (!doc_) return;
            const QString chosen = QFileDialog::getOpenFileName(
                this,
                QStringLiteral("选择资源文件"),
                pathToQString(paths_.csdRoot()),
                fileFilter);
            if (chosen.isEmpty()) return;
            applyChosenResource(chosen);
        });

        QImage previewImage;
        if (assetCache_ && !spec.path.empty() && spec.type != "Default" &&
            fileFilter.contains(QStringLiteral("*.png"), Qt::CaseInsensitive)) {
            previewImage = assetCache_->getSpriteImage(spec);
        }
        h->addWidget(edit, 1);
        if (allowAtlasPicker) {
            auto* btnAtlas = new QPushButton(QStringLiteral("图集"), row);
            btnAtlas->setToolTip(QStringLiteral("从图集 plist 中选择子图（MarkedSubImage）"));
            connect(btnAtlas, &QPushButton::clicked, this,
                    [this, path, xmlTag, spec, edit]() {
                        if (!doc_) return;
                        PlistFramePickerDialog picker(paths_,
                                                      QString::fromStdString(spec.plist),
                                                      QString::fromStdString(spec.path),
                                                      this);
                        if (picker.exec() != QDialog::Accepted) return;
                        const QString frame = picker.frameName();
                        const QString plist = picker.plistRelativePath();
                        if (frame.isEmpty() || plist.isEmpty()) return;
                        csdstudio::core::ResourceSpec next = spec;
                        next.type = (spec.type == "PlistSubImage") ? "PlistSubImage"
                                                                   : "MarkedSubImage";
                        next.path = frame.toStdString();
                        next.plist = plist.toStdString();
                        const bool changed = doc_->session().setNodeResource(path, xmlTag, next);
                        const bool resized = syncNodeSizeToTexture(path, xmlTag, next);
                        edit->setText(frame);
                        // Repaint even when the selection is unchanged so a regenerated
                        // atlas shows its new pixels immediately.
                        emit propertyEdited();
                        if (changed || resized) {
                            scheduleInspectorRebuild();
                        }
                    });
            h->addWidget(btnAtlas);
        }
        if (allowClear) {
            auto* btnClear = new QPushButton(QStringLiteral("重置"), row);
            btnClear->setEnabled(!spec.path.empty());
            btnClear->setToolTip(QStringLiteral("清除当前自定义资源，恢复默认"));
            connect(btnClear, &QPushButton::clicked, this, [this, path, xmlTag]() {
                if (!doc_) return;
                csdstudio::core::ResourceSpec empty;
                empty.type = "Default";
                if (doc_->session().setNodeResource(path, xmlTag, empty)) {
                    emit propertyEdited();
                    scheduleInspectorRebuild();
                }
            });
            h->addWidget(btnClear);
        }
        h->addWidget(btnBrowse);
        form->addRow(label, row);
        // 已选中的图片单独占一行显示较大预览；未选或无法解码时不占位。
        if (!previewImage.isNull()) {
            constexpr int kPreview = 60;
            const QPixmap pixmap = resourceThumbnail(previewImage, kPreview);
            auto* thumb = new QLabel(parent);
            thumb->setObjectName(QStringLiteral("label_resource_thumb"));
            thumb->setFixedSize(kPreview, kPreview);
            thumb->setAlignment(Qt::AlignCenter);
            thumb->setPixmap(pixmap);
            thumb->setToolTip(QStringLiteral("%1 × %2")
                                  .arg(previewImage.width())
                                  .arg(previewImage.height()));
            thumb->setStyleSheet(QStringLiteral(
                "QLabel { background: transparent; border: none; }"));
            auto* previewRow = new QWidget(parent);
            previewRow->setObjectName(QStringLiteral("resource_thumb_row"));
            previewRow->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            auto* previewLayout = new QHBoxLayout(previewRow);
            previewLayout->setContentsMargins(0, 0, 0, 0);
            previewLayout->addStretch(1);
            previewLayout->addWidget(thumb);
            previewLayout->addStretch(1);
            form->addRow(previewRow);
        }
    };

    auto addDisplayStateRow = [this, path](QFormLayout* form, QWidget* parent, bool displayState) {
        auto* row = new QWidget(parent);
        auto* h = new QHBoxLayout(row);
        h->setContentsMargins(0, 0, 0, 0);
        h->setSpacing(12);
        auto* rbNormal = new QRadioButton(QStringLiteral("正常 (Normal)"), row);
        rbNormal->setObjectName(QStringLiteral("radio_display_normal"));
        auto* rbDisabled = new QRadioButton(QStringLiteral("禁用 (Disabled)"), row);
        rbDisabled->setObjectName(QStringLiteral("radio_display_disabled"));
        rbNormal->setChecked(displayState);
        rbDisabled->setChecked(!displayState);
        connect(rbNormal, &QRadioButton::toggled, this, [this, path](bool checked) {
            if (!doc_) return;
            if (doc_->session().setNodeAttr(
                    path, "DisplayState",
                    csdstudio::core::CsdEditorSession::formatBool(checked),
                    "Toggle DisplayState")) {
                emit propertyEdited();
            }
        });
        h->addWidget(rbNormal);
        h->addWidget(rbDisabled);
        h->addStretch(1);
        form->addRow(QStringLiteral("显示状态 (Display State)"), row);
    };

    auto addBlendFuncRows = [this, path](QFormLayout* form, QWidget* parent, int blendSrc, int blendDst) {
        auto makeBlendCombo = [parent](int current) {
            auto* combo = new QComboBox(parent);
            int selIndex = -1;
            for (const auto& factor : csdstudio::core::kBlendFactors) {
                combo->addItem(QStringLiteral("%1 (%2)")
                                   .arg(QString::fromLatin1(factor.name))
                                   .arg(factor.value),
                               factor.value);
                if (factor.value == current) selIndex = combo->count() - 1;
            }
            if (selIndex < 0) {
                combo->addItem(QStringLiteral("自定义 (%1)").arg(current), current);
                selIndex = combo->count() - 1;
            }
            combo->setCurrentIndex(selIndex);
            combo->setToolTip(QStringLiteral(
                "对应 CSD <BlendFunc>，Src 与 Dst 共用引擎的 GL_* 因子枚举；"
                "画布按所选组合立即预览（非标准组合为近似效果）"));
            return combo;
        };

        auto* blendSrcCombo = makeBlendCombo(blendSrc);
        auto* blendDstCombo = makeBlendCombo(blendDst);

        connect(blendSrcCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
                [this, path, blendSrcCombo](int) {
                    if (!doc_) return;
                    const int value = blendSrcCombo->currentData().toInt();
                    if (doc_->session().setNodeChildAttr(
                            path, "BlendFunc", "Src", std::to_string(value),
                            "Change BlendFunc Src", "blend-src")) {
                        emit propertyEdited();
                    }
                });
        connect(blendDstCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
                [this, path, blendDstCombo](int) {
                    if (!doc_) return;
                    const int value = blendDstCombo->currentData().toInt();
                    if (doc_->session().setNodeChildAttr(
                            path, "BlendFunc", "Dst", std::to_string(value),
                            "Change BlendFunc Dst", "blend-dst")) {
                        emit propertyEdited();
                    }
                });

        form->addRow(QStringLiteral("Blend Src"), blendSrcCombo);
        form->addRow(QStringLiteral("Blend Dst"), blendDstCombo);

        auto* blendPresetRow = new QWidget(parent);
        auto* blendPresetLayout = new QHBoxLayout(blendPresetRow);
        blendPresetLayout->setContentsMargins(0, 0, 0, 0);
        blendPresetLayout->setSpacing(6);
        auto applyBlendPreset = [this, path, blendSrcCombo, blendDstCombo](int src, int dst) {
            if (!doc_) return;
            const bool ok1 = doc_->session().setNodeChildAttr(
                path, "BlendFunc", "Src", std::to_string(src), "Change BlendFunc", "blend-preset");
            const bool ok2 = doc_->session().setNodeChildAttr(
                path, "BlendFunc", "Dst", std::to_string(dst), "Change BlendFunc", "blend-preset");
            if (ok1 || ok2) {
                const QSignalBlocker b1(blendSrcCombo), b2(blendDstCombo);
                const int iSrc = blendSrcCombo->findData(src);
                const int iDst = blendDstCombo->findData(dst);
                if (iSrc >= 0) blendSrcCombo->setCurrentIndex(iSrc);
                if (iDst >= 0) blendDstCombo->setCurrentIndex(iDst);
                emit propertyEdited();
            }
        };
        auto* btnNormal = new QPushButton(QStringLiteral("NORMAL"), blendPresetRow);
        btnNormal->setToolTip(QStringLiteral("GL_ONE / GL_ONE_MINUS_SRC_ALPHA"));
        connect(btnNormal, &QPushButton::clicked, this, [applyBlendPreset]() {
            applyBlendPreset(1, 771);
        });
        auto* btnAdditive = new QPushButton(QStringLiteral("ADDITIVE"), blendPresetRow);
        btnAdditive->setToolTip(QStringLiteral("GL_SRC_ALPHA / GL_ONE"));
        connect(btnAdditive, &QPushButton::clicked, this, [applyBlendPreset]() {
            applyBlendPreset(770, 1);
        });
        blendPresetLayout->addWidget(btnNormal, 1);
        blendPresetLayout->addWidget(btnAdditive, 1);
        form->addRow(QString(), blendPresetRow);
    };

    // ==================== 4. 九宫格 (Scale9) ====================
    const bool supportsScale9 = (ct == "ImageViewObjectData" || ct == "ButtonObjectData" ||
                                 ct == "PanelObjectData" || ct == "ScrollViewObjectData" ||
                                 ct == "ListViewObjectData" || ct == "PageViewObjectData");
    if (supportsScale9) {
        QFormLayout* s9Form = nullptr;
        auto* s9Box = makeSectionBox(QStringLiteral("九宫格"), s9Form, container);
        auto* chkS9 = new QCheckBox(QStringLiteral("启用九宫格拉伸 (Scale9Enable)"), s9Box);
        chkS9->setChecked(node.scale9Enabled);
        connect(chkS9, &QCheckBox::toggled, this, [this, path](bool c) {
            if (doc_ && doc_->session().setNodeAttr(path, "Scale9Enable", csdstudio::core::CsdEditorSession::formatBool(c))) {
                emit propertyEdited();
                scheduleInspectorRebuild();
            }
        });
        s9Form->addRow(chkS9);

        auto* btnScale9Editor = new QPushButton(QStringLiteral("九宫格编辑器（像素级）…"), s9Box);
        btnScale9Editor->setToolTip(
            QStringLiteral("在可缩放的源图上拖动四条边距参考线，并实时预览拉伸效果"));
        connect(btnScale9Editor, &QPushButton::clicked, this,
                [this, path]() { openScale9Editor(path); });
        s9Form->addRow(btnScale9Editor);

        if (node.scale9Enabled) {
            auto* edgeRow = new QWidget(s9Box);
            auto* eh = new QHBoxLayout(edgeRow);
            eh->setContentsMargins(0, 0, 0, 0);
            eh->setSpacing(3);
            auto* spL = makeIntSpin(0, 4096, node.leftEdge, edgeRow);
            auto* spR = makeIntSpin(0, 4096, node.rightEdge, edgeRow);
            auto* spT = makeIntSpin(0, 4096, node.topEdge, edgeRow);
            auto* spB = makeIntSpin(0, 4096, node.bottomEdge, edgeRow);
            connect(spL, &QSpinBox::valueChanged, this, [this, path](int v) {
                if (doc_) {
                    doc_->session().setNodeAttr(path, "LeftEage", std::to_string(v), "", "s9-l");
                    doc_->session().setNodeAttr(path, "Scale9OriginX", std::to_string(v), "", "s9-l");
                    emit propertyEdited();
                }
            });
            connect(spR, &QSpinBox::valueChanged, this, [this, path](int v) {
                if (doc_ && doc_->session().setNodeAttr(path, "RightEage", std::to_string(v), "", "s9-r")) emit propertyEdited();
            });
            connect(spT, &QSpinBox::valueChanged, this, [this, path](int v) {
                if (doc_) {
                    doc_->session().setNodeAttr(path, "TopEage", std::to_string(v), "", "s9-t");
                    doc_->session().setNodeAttr(path, "Scale9OriginY", std::to_string(v), "", "s9-t");
                    emit propertyEdited();
                }
            });
            connect(spB, &QSpinBox::valueChanged, this, [this, path](int v) {
                if (doc_ && doc_->session().setNodeAttr(path, "BottomEage", std::to_string(v), "", "s9-b")) emit propertyEdited();
            });
            eh->addWidget(spL, 1);
            eh->addWidget(spR, 1);
            eh->addWidget(spT, 1);
            eh->addWidget(spB, 1);
            s9Form->addRow(QStringLiteral("边距 L/R/T/B"), edgeRow);
        }
        mainLayout->addWidget(s9Box);
    }

    // ==================== 5. 控件专属特性 (Widget Specific) ====================
    const QString imgFilter = QStringLiteral("Images (*.png *.jpg *.jpeg)");
    const QString fontFilter = QStringLiteral("Fonts (*.ttf *.otf)");

    if (csdstudio::core::isSpineNode(node)) {
        QFormLayout* spForm = nullptr;
        auto* spBox = makeSectionBox(QStringLiteral("Spine 骨骼动画 (Spine)"), spForm, container);

        const auto* skeleton = (!node.fileData.path.empty() && assetCache_)
                                   ? assetCache_->getSpineSkeleton(node.fileData.path)
                                   : nullptr;

        auto* fileRow = new QWidget(spBox);
        auto* fileLayout = new QHBoxLayout(fileRow);
        fileLayout->setContentsMargins(0, 0, 0, 0);
        fileLayout->setSpacing(4);

        auto* fileEdit = new ResourceDropLineEdit(fileRow);
        fileEdit->setText(QString::fromStdString(node.fileData.path));
        fileEdit->setPlaceholderText(QStringLiteral("Spine 3.x .json（同目录需有同名 .atlas）"));
        fileEdit->setToolTip(QStringLiteral("从资源树拖入 Spine 3.x 导出的 .json；图集与贴图需在 json 同目录同名"));

        const QString originalPath = QString::fromStdString(node.fileData.path);
        auto applySpinePath = [this, path, fileEdit, originalPath](const QString& relPath) {
            if (!doc_) return;
            csdstudio::core::ResourceSpec next;
            next.type = relPath.isEmpty() ? "Default" : "Normal";
            next.path = relPath.toStdString();
            const bool changed = doc_->session().setNodeResource(path, "FileData", next);
            // Adopt the skeleton size only for a real path change; focus-out on an
            // unchanged field must not reset a deliberately scaled node.
            bool resized = false;
            if (!relPath.isEmpty() && relPath != originalPath && assetCache_) {
                if (const auto* loaded = assetCache_->getSpineSkeleton(next.path)) {
                    if (loaded->width > 1.0 && loaded->height > 1.0) {
                        doc_->session().setNodeSize(path, static_cast<float>(loaded->width),
                                                    static_cast<float>(loaded->height));
                        resized = true;
                    }
                }
            }
            fileEdit->setText(relPath);
            // Always repaint: re-dropping the same path after the art changed must reload.
            emit propertyEdited();
            if (changed || resized) scheduleInspectorRebuild();
        };

        connect(fileEdit, &QLineEdit::editingFinished, this, [applySpinePath, fileEdit]() {
            applySpinePath(fileEdit->text().trimmed());
        });
        fileEdit->acceptsPath = [](const QString& filePath) {
            return filePath.endsWith(QLatin1String(".json"), Qt::CaseInsensitive);
        };
        fileEdit->applyPath = [this, applySpinePath](const QString& chosen) {
            if (chosen.isEmpty()) return;
            applySpinePath(QString::fromStdString(paths_.toRelativeAssetPath(pathFromQString(chosen))));
        };

        auto* btnBrowse = new QPushButton(QStringLiteral("…"), fileRow);
        btnBrowse->setFixedWidth(26);
        connect(btnBrowse, &QPushButton::clicked, this, [this, applySpinePath, originalPath]() {
            if (!doc_) return;
            // The native macOS panel spends its first open enumerating the start
            // folder; pointing it at a big tree like res/ makes that noticeably
            // slower. Prefer, in order: the skeleton's own folder, the folder used
            // last time, then res/ and finally the cocosstudio source tree.
            static const char* const kLastSpineDirKey = "ui/lastSpineSkeletonDir";
            QString startDir;
            if (!originalPath.isEmpty()) {
                const auto resolved = paths_.resolveAsset(originalPath.toStdString());
                if (!resolved.empty()) {
                    const QString dir = pathToQString(resolved.parent_path());
                    if (QFileInfo(dir).isDir()) startDir = dir;
                }
            }
            if (startDir.isEmpty()) {
                const QString lastDir =
                    QSettings().value(QLatin1String(kLastSpineDirKey)).toString();
                if (!lastDir.isEmpty() && QFileInfo(lastDir).isDir()) startDir = lastDir;
            }
            if (startDir.isEmpty()) startDir = pathToQString(paths_.csbRoot());
            if (startDir.isEmpty() || !QFileInfo(startDir).isDir()) {
                startDir = pathToQString(paths_.csdRoot());
            }
            // Also offer "all files": Spine exports occasionally use unusual names,
            // and a wrongly greyed-out entry is worse than a clear load error.
            const QString chosen = QFileDialog::getOpenFileName(
                this, QStringLiteral("选择 Spine 骨架 JSON"), startDir,
                QStringLiteral("Spine 骨架 (*.json);;所有文件 (*)"));
            if (chosen.isEmpty()) return;
            QSettings().setValue(QLatin1String(kLastSpineDirKey),
                                 QFileInfo(chosen).absolutePath());
            applySpinePath(QString::fromStdString(paths_.toRelativeAssetPath(pathFromQString(chosen))));
        });
        fileLayout->addWidget(fileEdit, 1);
        fileLayout->addWidget(btnBrowse);
        spForm->addRow(QStringLiteral("骨架文件 (.json)"), fileRow);

        if (!node.fileData.path.empty() && !skeleton) {
            auto* errorLabel = new QLabel(
                assetCache_ ? assetCache_->spineLoadError(node.fileData.path)
                            : QStringLiteral("无法读取骨架（仅支持 Spine 3.x JSON + 同名 .atlas）"),
                spBox);
            errorLabel->setWordWrap(true);
            errorLabel->setStyleSheet(QStringLiteral("color: #e06c75; font-size: 11px;"));
            spForm->addRow(QStringLiteral("加载状态"), errorLabel);
        } else if (skeleton) {
            QString skinName = QString::fromStdString(node.spineSkin);
            if (skinName.isEmpty() || !skeleton->skins.contains(skinName)) {
                skinName = skeleton->skins.contains(QStringLiteral("default"))
                               ? QStringLiteral("default")
                               : (skeleton->skinNames.isEmpty() ? QString()
                                                                : skeleton->skinNames.first());
            }

            QString animationName = QString::fromStdString(node.spineAnimation);
            if (animationName.isEmpty() || !skeleton->animation(animationName)) {
                animationName = skeleton->firstAnimation();
            }

            const auto* currentAnimation = skeleton->animation(animationName);
            auto* infoLabel = new QLabel(spBox);
            infoLabel->setWordWrap(true);
            infoLabel->setStyleSheet(QStringLiteral("color: #9aa0ab; font-size: 11px;"));
            infoLabel->setText(QStringLiteral("Spine %1 · 骨骼 %2 · 插槽 %3 · 皮肤 %4 · 动画 %5")
                                   .arg(skeleton->version.isEmpty() ? QStringLiteral("3.x")
                                                                    : skeleton->version)
                                   .arg(skeleton->bones.size())
                                   .arg(skeleton->slotList.size())
                                   .arg(skeleton->skinNames.size())
                                   .arg(skeleton->animationNames.size()));
            spForm->addRow(QStringLiteral("骨架信息"), infoLabel);

            auto* animCombo = new QComboBox(spBox);
            QStringList animationsWithEvents;
            {
                const QSignalBlocker blocker(animCombo);
                for (const QString& name : skeleton->animationNames) {
                    const auto* candidate = skeleton->animation(name);
                    const int eventCount = candidate ? candidate->events.size() : 0;
                    if (eventCount > 0) {
                        animationsWithEvents << QStringLiteral("%1 (%2)").arg(name).arg(eventCount);
                    }
                    // The visible text carries the event count; UserRole keeps the
                    // real animation name written to SpineAnimation.
                    animCombo->addItem(
                        eventCount > 0
                            ? QStringLiteral("%1  ·  %2 事件").arg(name).arg(eventCount)
                            : name,
                        name);
                }
                const int index = animCombo->findData(animationName);
                if (index >= 0) animCombo->setCurrentIndex(index);
            }
            animCombo->setEnabled(!skeleton->animationNames.isEmpty());
            connect(animCombo, &QComboBox::currentIndexChanged, this,
                    [this, path, animCombo](int index) {
                        const QString name = animCombo->itemData(index).toString();
                        if (doc_ && !name.isEmpty() &&
                            doc_->session().setNodeAttr(path, "SpineAnimation",
                                                        name.toStdString(),
                                                        "Change Spine Animation")) {
                            emit propertyEdited();
                            // Duration, events and the bake button all depend on the
                            // selected animation, so the form must be rebuilt.
                            scheduleInspectorRebuild();
                        }
                    });
            spForm->addRow(QStringLiteral("动画"), animCombo);

            auto* skinCombo = new QComboBox(spBox);
            {
                const QSignalBlocker blocker(skinCombo);
                if (skeleton->skins.contains(QStringLiteral("default"))) {
                    skinCombo->addItem(QStringLiteral("default"));
                }
                for (const QString& name : skeleton->skinNames) {
                    if (name == QLatin1String("default")) continue;
                    skinCombo->addItem(name);
                }
                if (!skinName.isEmpty()) skinCombo->setCurrentText(skinName);
            }
            skinCombo->setEnabled(skinCombo->count() > 1);
            connect(skinCombo, &QComboBox::currentTextChanged, this,
                    [this, path](const QString& name) {
                        if (doc_ && !name.isEmpty() &&
                            doc_->session().setNodeAttr(path, "SpineSkin", name.toStdString(),
                                                        "Change Spine Skin")) {
                            emit propertyEdited();
                            scheduleInspectorRebuild();
                        }
                    });
            spForm->addRow(QStringLiteral("皮肤 (Skin)"), skinCombo);

            auto* loopRow = new QWidget(spBox);
            auto* loopLayout = new QHBoxLayout(loopRow);
            loopLayout->setContentsMargins(0, 0, 0, 0);
            loopLayout->setSpacing(8);
            auto* loopCheck = new QCheckBox(QStringLiteral("循环播放"), loopRow);
            loopCheck->setChecked(node.spineLoop);
            loopLayout->addWidget(loopCheck);
            auto* replayButton = new QPushButton(QStringLiteral("重播"), loopRow);
            replayButton->setToolTip(QStringLiteral("从第 0 秒重新播放（单播时可用来预览）"));
            loopLayout->addWidget(replayButton);
            loopLayout->addStretch(1);
            connect(loopCheck, &QCheckBox::toggled, this, [this, path](bool checked) {
                if (doc_ && doc_->session().setNodeAttr(
                               path, "SpineLoop",
                               csdstudio::core::CsdEditorSession::formatBool(checked),
                               "Toggle SpineLoop")) {
                    emit propertyEdited();
                }
            });
            connect(replayButton, &QPushButton::clicked, this, [this, path]() {
                emit replaySpineRequested(path);
            });
            spForm->addRow(QStringLiteral("播放"), loopRow);

            if (currentAnimation) {
                auto* durationLabel = new QLabel(
                    QStringLiteral("当前动画时长 %1 s · 画布独立播放，不写入时间轴")
                        .arg(QString::number(currentAnimation->duration, 'f', 2)),
                    spBox);
                durationLabel->setWordWrap(true);
                durationLabel->setStyleSheet(QStringLiteral("color: #8b919d; font-size: 11px;"));
                spForm->addRow(QStringLiteral("时长"), durationLabel);

                if (currentAnimation->events.isEmpty()) {
                    QString hint = QStringLiteral("该动画没有事件");
                    if (!animationsWithEvents.isEmpty()) {
                        hint += QStringLiteral("；%1 含事件，请切换上方「动画」")
                                    .arg(animationsWithEvents.join(QStringLiteral("、")));
                    }
                    auto* noEventsLabel = new QLabel(hint, spBox);
                    noEventsLabel->setWordWrap(true);
                    noEventsLabel->setStyleSheet(QStringLiteral(
                        "color: #d7a55a; font-size: 11px;"));
                    spForm->addRow(QStringLiteral("事件 (Events)"), noEventsLabel);
                } else {
                    auto* eventTree = new QTreeWidget(spBox);
                    eventTree->setColumnCount(3);
                    eventTree->setHeaderLabels(
                        {QStringLiteral("时间 (s)"), QStringLiteral("事件"),
                         QStringLiteral("参数")});
                    eventTree->setRootIsDecorated(false);
                    eventTree->setUniformRowHeights(true);
                    eventTree->setAlternatingRowColors(true);
                    eventTree->setMinimumHeight(90);
                    eventTree->setMaximumHeight(180);
                    eventTree->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
                    eventTree->header()->setSectionResizeMode(1, QHeaderView::Stretch);
                    eventTree->header()->setSectionResizeMode(2, QHeaderView::Stretch);
                    for (const auto& event : currentAnimation->events) {
                        QStringList details;
                        if (event.intValue != 0) {
                            details << QStringLiteral("Int %1").arg(event.intValue);
                        }
                        if (std::abs(event.floatValue) > 1e-9) {
                            details << QStringLiteral("Float %1")
                                           .arg(QString::number(event.floatValue, 'g', 6));
                        }
                        if (!event.stringValue.isEmpty()) {
                            details << QStringLiteral("String %1").arg(event.stringValue);
                        }
                        if (std::abs(event.volume - 1.0) > 1e-9) {
                            details << QStringLiteral("Volume %1")
                                           .arg(QString::number(event.volume, 'g', 4));
                        }
                        auto* item = new QTreeWidgetItem(eventTree);
                        item->setText(0, QString::number(event.time, 'f', 2));
                        item->setText(1, event.name);
                        item->setText(2, details.isEmpty() ? QStringLiteral("—")
                                                           : details.join(QStringLiteral(" · ")));
                    }
                    eventTree->setToolTip(
                        QStringLiteral("Spine 动画中的事件关键帧（只读，仅供预览参考）"));
                    spForm->addRow(
                        QStringLiteral("事件 (Events · %1)").arg(currentAnimation->events.size()),
                        eventTree);

                    const long actionTag = node.actionTag;
                    const auto events = currentAnimation->events;
                    auto* bakeButton = new QPushButton(QStringLiteral("事件写入时间轴"), spBox);
                    bakeButton->setToolTip(
                        QStringLiteral("把动画「%1」的事件按 60 fps 写入节点的 FrameEvent 轨道"
                                       "（覆盖该节点原有的事件轨道）。\n"
                                       "事件名不是 \"event\" 时写入名称；String 参数作为事件值，"
                                       "两者都有时写成 name:string。\n"
                                       "csd2csb 会导出为 CSB EventFrame；Int/Float/Volume 不写入。")
                            .arg(animationName));
                    connect(bakeButton, &QPushButton::clicked, this,
                            [this, actionTag, events, animationName]() {
                                if (!doc_) return;
                                std::vector<std::pair<int, std::string>> frames;
                                frames.reserve(events.size());
                                for (const auto& event : events) {
                                    int frame = static_cast<int>(std::llround(event.time * 60.0));
                                    if (frame < 0) frame = 0;
                                    // Keep simultaneous events as separate markers.
                                    while (std::any_of(frames.begin(), frames.end(),
                                                       [frame](const auto& entry) {
                                                           return entry.first == frame;
                                                       })) {
                                        ++frame;
                                    }
                                    const QString name = event.name.trimmed();
                                    const QString text = event.stringValue.trimmed();
                                    QString value;
                                    if (name.isEmpty() ||
                                        name.compare(QStringLiteral("event"),
                                                     Qt::CaseInsensitive) == 0) {
                                        value = text.isEmpty() ? QStringLiteral("event") : text;
                                    } else {
                                        value = text.isEmpty()
                                                    ? name
                                                    : name + QLatin1Char(':') + text;
                                    }
                                    frames.emplace_back(frame, value.toStdString());
                                }
                                if (!doc_->session().setAnimationEventFrames(
                                        actionTag, frames, "Bake Spine Events")) {
                                    QMessageBox::warning(
                                        this, QStringLiteral("Spine 事件"),
                                        QStringLiteral("写入失败：节点没有可用的 ActionTag 或轨道。"));
                                    return;
                                }
                                emit propertyEdited();
                                QMessageBox::information(
                                    this, QStringLiteral("Spine 事件"),
                                    QStringLiteral("已将动画「%1」的 %2 个事件写入 FrameEvent 轨道。"
                                                   "\n\n时间轴会显示「事件」轨道；csd2csb 导出为 "
                                                   "CSB EventFrame。Int/Float/Volume 参数不写入。")
                                        .arg(animationName)
                                        .arg(static_cast<int>(frames.size())));
                            });
                    spForm->addRow(bakeButton);
                }
            }

            auto* slotTree = new QTreeWidget(spBox);
            slotTree->setColumnCount(3);
            slotTree->setHeaderLabels({QStringLiteral("插槽"), QStringLiteral("骨骼"),
                                       QStringLiteral("附件")});
            slotTree->setRootIsDecorated(false);
            slotTree->setUniformRowHeights(true);
            slotTree->setAlternatingRowColors(true);
            slotTree->setMinimumHeight(130);
            slotTree->setMaximumHeight(220);
            slotTree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
            slotTree->header()->setSectionResizeMode(1, QHeaderView::Stretch);
            slotTree->header()->setSectionResizeMode(2, QHeaderView::Stretch);
            for (const auto& slot : skeleton->slotList) {
                QString attachmentName = slot.attachment;
                if (const auto* att = skeleton->attachment(skinName, slot.name, attachmentName)) {
                    attachmentName = att->name;
                } else {
                    attachmentName.clear();
                }
                auto* item = new QTreeWidgetItem(slotTree);
                item->setText(0, slot.name);
                item->setText(1, slot.boneName);
                item->setText(2, attachmentName.isEmpty() ? QStringLiteral("—") : attachmentName);
            }
            slotTree->setToolTip(QStringLiteral("当前皮肤下的插槽、所属骨骼与附件名（只读）"));
            spForm->addRow(QStringLiteral("插槽 / 皮肤"), slotTree);
        }

        mainLayout->addWidget(spBox);
    } else if (ct == "SpriteObjectData" || ct == "ImageViewObjectData") {
        const bool isSprite = (ct == "SpriteObjectData");
        QFormLayout* spForm = nullptr;
        // 只展示当前控件自己的属性；Sprite / ImageView 各自成组，不再合并成
        // 一个 "(Sprite / ImageView)" 分组把另一类型的设置混进来。
        auto* spBox = makeSectionBox(QStringLiteral("特性"), spForm, container);
        addResourcePickerRow(spForm, QStringLiteral("图片资源"), "FileData", node.fileData, imgFilter, spBox, true);
        if (!node.fileData.plist.empty()) {
            auto* plistLbl = new QLabel(QString::fromStdString(node.fileData.plist), spBox);
            plistLbl->setStyleSheet(QStringLiteral("color: #8b919d; font-size: 11px;"));
            spForm->addRow(QStringLiteral("所属图集"), plistLbl);
        }
        // 混合模式是 Sprite 专属（ImageView 没有 BlendFunc）：Src / Dst 是两个独立的
        // GL 枚举（与引擎同一套参数）。写入 CSD 后视口会立即按所选因子做近似合成，
        // 导出 CSB 后由 cocos2d-x 精确执行。
        if (isSprite) {
            addBlendFuncRows(spForm, spBox, node.blendSrc, node.blendDst);
        }
        mainLayout->addWidget(spBox);
    } else if (ct == "ButtonObjectData") {
        QFormLayout* btnForm = nullptr;
        auto* btnBox = makeSectionBox(QStringLiteral("特性"), btnForm, container);
        addResourcePickerRow(btnForm, QStringLiteral("正常态图片"), "NormalFileData", node.normalFileData, imgFilter, btnBox, true);
        addResourcePickerRow(btnForm, QStringLiteral("按下态图片"), "PressedFileData", node.pressedFileData, imgFilter, btnBox, true);
        addResourcePickerRow(btnForm, QStringLiteral("禁用态图片"), "DisabledFileData", node.disabledFileData, imgFilter, btnBox, true);
        addDisplayStateRow(btnForm, btnBox, node.displayState);

        auto* txtEdit = new QLineEdit(QString::fromStdString(node.buttonText), btnBox);
        connect(txtEdit, &QLineEdit::editingFinished, this, [this, path, txtEdit]() {
            if (doc_ && doc_->session().setNodeAttr(path, "ButtonText", txtEdit->text().toStdString())) emit propertyEdited();
        });
        btnForm->addRow(QStringLiteral("按钮文字"), txtEdit);

        auto* fsRow = new QWidget(btnBox);
        auto* fsh = new QHBoxLayout(fsRow);
        fsh->setContentsMargins(0, 0, 0, 0);
        auto* spFs = makeIntSpin(4, 200, node.fontSize, fsRow);
        connect(spFs, &QSpinBox::valueChanged, this, [this, path](int v) {
            if (doc_ && doc_->session().setNodeAttr(path, "FontSize", std::to_string(v), "", "btn-fs")) emit propertyEdited();
        });
        auto* txtColorEdit = new ColorEditWidget(node.textColor, fsRow);
        txtColorEdit->colorCommitted = [this, path](const csdstudio::core::ColorRGBA& next) {
            if (doc_ && doc_->session().setNodeColor(path, "TextColor", next, false)) {
                emit propertyEdited();
                scheduleInspectorRebuild();
            }
        };
        fsh->addWidget(txtColorEdit, 1);
        fsh->addWidget(spFs, 1);
        btnForm->addRow(QStringLiteral("字体风格"), fsRow);
        addResourcePickerRow(btnForm, QStringLiteral("导入字体"), "FontResource", node.fontResource, fontFilter, btnBox, false, true);
        mainLayout->addWidget(btnBox);
    } else if (ct == "TextObjectData") {
        QFormLayout* txForm = nullptr;
        auto* txBox = makeSectionBox(QStringLiteral("特性"), txForm, container);

        auto* textEdit = new QPlainTextEdit(QString::fromStdString(node.labelText), txBox);
        textEdit->setFixedHeight(58);
        connect(textEdit, &QPlainTextEdit::textChanged, this, [this, path, textEdit]() {
            if (doc_ && doc_->session().setNodeAttr(path, "LabelText", textEdit->toPlainText().toStdString(), "Edit LabelText", "txt-body")) {
                emit propertyEdited();
            }
        });

        auto* spFs = makeIntSpin(4, 250, node.fontSize, txBox);
        connect(spFs, &QSpinBox::valueChanged, this, [this, path](int v) {
            if (doc_ && doc_->session().setNodeAttr(path, "FontSize", std::to_string(v), "", "txt-fs")) emit propertyEdited();
        });

        auto* cbH = new QComboBox(txBox);
        cbH->addItem(QStringLiteral("左对齐"), QStringLiteral("HT_Left"));
        cbH->addItem(QStringLiteral("水平居中"), QStringLiteral("HT_Center"));
        cbH->addItem(QStringLiteral("右对齐"), QStringLiteral("HT_Right"));
        cbH->setCurrentIndex(std::max(0, cbH->findData(QString::fromStdString(node.hAlign))));
        connect(cbH, &QComboBox::currentIndexChanged, this, [this, path, cbH](int) {
            if (doc_ && doc_->session().setNodeAttr(path, "HorizontalAlignmentType", cbH->currentData().toString().toStdString())) {
                emit propertyEdited();
            }
        });

        auto* cbV = new QComboBox(txBox);
        cbV->addItem(QStringLiteral("顶对齐"), QStringLiteral("VT_Top"));
        cbV->addItem(QStringLiteral("垂直居中"), QStringLiteral("VT_Center"));
        cbV->addItem(QStringLiteral("底对齐"), QStringLiteral("VT_Bottom"));
        cbV->setCurrentIndex(std::max(0, cbV->findData(QString::fromStdString(node.vAlign))));
        connect(cbV, &QComboBox::currentIndexChanged, this, [this, path, cbV](int) {
            if (doc_ && doc_->session().setNodeAttr(path, "VerticalAlignmentType", cbV->currentData().toString().toStdString())) {
                emit propertyEdited();
            }
        });
        auto* chkCustomSz = new QCheckBox(QStringLiteral("自定义尺寸"), txBox);
        chkCustomSz->setChecked(node.isCustomSize);
        chkCustomSz->setToolTip(QStringLiteral("IsCustomSize：按尺寸换行"));
        connect(chkCustomSz, &QCheckBox::toggled, this, [this, path](bool c) {
            if (doc_ && doc_->session().setNodeAttr(path, "IsCustomSize", csdstudio::core::CsdEditorSession::formatBool(c))) emit propertyEdited();
        });

        // Outline & Shadow
        auto* outRow = new QWidget(txBox);
        auto* oh = new QHBoxLayout(outRow);
        oh->setContentsMargins(0, 0, 0, 0);
        auto* chkOut = new QCheckBox(QStringLiteral("描边"), outRow);
        chkOut->setChecked(node.outlineEnabled);
        connect(chkOut, &QCheckBox::toggled, this, [this, path](bool c) {
            if (doc_ && doc_->session().setNodeAttr(path, "OutlineEnabled", csdstudio::core::CsdEditorSession::formatBool(c))) {
                emit propertyEdited();
            }
        });
        auto* spOutSz = makeIntSpin(1, 32, node.outlineSize, outRow);
        connect(spOutSz, &QSpinBox::valueChanged, this, [this, path](int v) {
            if (doc_ && doc_->session().setNodeAttr(path, "OutlineSize", std::to_string(v), "", "out-sz")) emit propertyEdited();
        });
        auto* outColorEdit = new ColorEditWidget(node.outlineColor, outRow);
        outColorEdit->colorCommitted = [this, path](const csdstudio::core::ColorRGBA& next) {
            if (doc_ && doc_->session().setNodeColor(path, "OutlineColor", next, false)) {
                emit propertyEdited();
                scheduleInspectorRebuild();
            }
        };
        oh->addWidget(chkOut);
        oh->addWidget(new QLabel(QStringLiteral("宽度"), outRow));
        oh->addWidget(spOutSz);
        oh->addWidget(outColorEdit, 1);

        auto* shRow = new QWidget(txBox);
        auto* shh = new QHBoxLayout(shRow);
        shh->setContentsMargins(0, 0, 0, 0);
        auto* chkSh = new QCheckBox(QStringLiteral("阴影"), shRow);
        chkSh->setChecked(node.shadowEnabled);
        connect(chkSh, &QCheckBox::toggled, this, [this, path](bool c) {
            if (doc_ && doc_->session().setNodeAttr(path, "ShadowEnabled", csdstudio::core::CsdEditorSession::formatBool(c))) emit propertyEdited();
        });
        auto* shadowColorEdit = new ColorEditWidget(node.shadowColor, shRow);
        shadowColorEdit->colorCommitted = [this, path](const csdstudio::core::ColorRGBA& next) {
            if (doc_ && doc_->session().setNodeColor(path, "ShadowColor", next, false)) {
                emit propertyEdited();
                scheduleInspectorRebuild();
            }
        };
        auto* spShX = makeFloatSpin(-999.0, 999.0, 0.5, 1, node.shadowOffset.x, shRow);
        auto* spShY = makeFloatSpin(-999.0, 999.0, 0.5, 1, node.shadowOffset.y, shRow);
        spShX->setToolTip(QStringLiteral("ShadowOffsetX"));
        spShY->setToolTip(QStringLiteral("ShadowOffsetY"));
        connect(spShX, &QDoubleSpinBox::valueChanged, this, [this, path](double v) {
            if (doc_ && doc_->session().setNodeAttr(path, "ShadowOffsetX",
                                                    QString::number(v, 'f', 2).toStdString(),
                                                    "Change ShadowOffsetX", "sh-x")) {
                emit propertyEdited();
            }
        });
        connect(spShY, &QDoubleSpinBox::valueChanged, this, [this, path](double v) {
            if (doc_ && doc_->session().setNodeAttr(path, "ShadowOffsetY",
                                                    QString::number(v, 'f', 2).toStdString(),
                                                    "Change ShadowOffsetY", "sh-y")) {
                emit propertyEdited();
            }
        });
        shh->addWidget(chkSh);
        shh->addWidget(shadowColorEdit, 1);
        shh->addWidget(new QLabel(QStringLiteral("偏移"), shRow));
        shh->addWidget(spShX);
        shh->addWidget(spShY);

        // 原版特性顺序：自定义尺寸、文本、水平/垂直对齐、字体风格、导入字体、阴影、描边。
        txForm->addRow(chkCustomSz);
        txForm->addRow(QStringLiteral("文本"), textEdit);
        txForm->addRow(QStringLiteral("水平对齐"), cbH);
        txForm->addRow(QStringLiteral("垂直对齐"), cbV);
        if (sharedColorEdit) txForm->addRow(QStringLiteral("字体颜色"), sharedColorEdit);
        txForm->addRow(QStringLiteral("字号"), spFs);
        addResourcePickerRow(txForm, QStringLiteral("导入字体"), "FontResource", node.fontResource, fontFilter, txBox, false, true);
        txForm->addRow(QStringLiteral("阴影"), shRow);
        txForm->addRow(QStringLiteral("描边"), outRow);

        auto* shOffRow = new QWidget(txBox);
        auto* shOffLayout = new QHBoxLayout(shOffRow);
        shOffLayout->setContentsMargins(0, 0, 0, 0);
        shOffLayout->setSpacing(4);
        auto* spShOffX = makeFloatSpin(-9999.0, 9999.0, 1.0, 2, node.shadowOffset.x, shOffRow);
        spShOffX->setObjectName(QStringLiteral("spin_shadow_offset_x"));
        spShOffX->setToolTip(QStringLiteral("阴影水平偏移（像素）"));
        auto* spShOffY = makeFloatSpin(-9999.0, 9999.0, 1.0, 2, node.shadowOffset.y, shOffRow);
        spShOffY->setObjectName(QStringLiteral("spin_shadow_offset_y"));
        spShOffY->setToolTip(QStringLiteral("阴影垂直偏移（像素，向上为正）"));
        connect(spShOffX, &QDoubleSpinBox::valueChanged, this, [this, path](double v) {
            if (doc_ && doc_->session().setNodeAttr(
                           path, "ShadowOffsetX",
                           csdstudio::core::CsdEditorSession::formatFloat4(static_cast<float>(v)),
                           "Change ShadowOffsetX", "shadow-off-x")) {
                emit propertyEdited();
            }
        });
        connect(spShOffY, &QDoubleSpinBox::valueChanged, this, [this, path](double v) {
            if (doc_ && doc_->session().setNodeAttr(
                           path, "ShadowOffsetY",
                           csdstudio::core::CsdEditorSession::formatFloat4(static_cast<float>(v)),
                           "Change ShadowOffsetY", "shadow-off-y")) {
                emit propertyEdited();
            }
        });
        shOffLayout->addWidget(new QLabel(QStringLiteral("X"), shOffRow));
        shOffLayout->addWidget(spShOffX, 1);
        shOffLayout->addWidget(new QLabel(QStringLiteral("Y"), shOffRow));
        shOffLayout->addWidget(spShOffY, 1);
        txForm->addRow(QStringLiteral("阴影偏移 (像素)"), shOffRow);

        mainLayout->addWidget(txBox);
    } else if (ct == "TextBMFontObjectData") {
        QFormLayout* bmForm = nullptr;
        auto* bmBox = makeSectionBox(QStringLiteral("特性"), bmForm, container);
        auto* txtEdit = new QLineEdit(QString::fromStdString(node.labelText), bmBox);
        connect(txtEdit, &QLineEdit::editingFinished, this, [this, path, txtEdit]() {
            if (doc_ && doc_->session().setNodeAttr(path, "LabelText", txtEdit->text().toStdString())) emit propertyEdited();
        });
        addResourcePickerRow(bmForm, QStringLiteral("字体资源"), "LabelBMFontFile_CNB",
                             node.bmFontFileData, QStringLiteral("BMFont (*.fnt)"), bmBox);
        bmForm->addRow(QStringLiteral("文本"), txtEdit);
        mainLayout->addWidget(bmBox);
    } else if (ct == "TextFieldObjectData") {
        QFormLayout* tfForm = nullptr;
        auto* tfBox = makeSectionBox(QStringLiteral("特性"), tfForm, container);
        auto* phEdit = new QLineEdit(QString::fromStdString(node.placeHolderText), tfBox);
        connect(phEdit, &QLineEdit::editingFinished, this, [this, path, phEdit]() {
            if (doc_ && doc_->session().setNodeAttr(path, "PlaceHolderText", phEdit->text().toStdString())) emit propertyEdited();
        });
        tfForm->addRow(QStringLiteral("占位文本"), phEdit);
        auto* txtEdit = new QLineEdit(QString::fromStdString(node.labelText), tfBox);
        connect(txtEdit, &QLineEdit::editingFinished, this, [this, path, txtEdit]() {
            if (doc_ && doc_->session().setNodeAttr(path, "LabelText", txtEdit->text().toStdString())) emit propertyEdited();
        });
        tfForm->addRow(QStringLiteral("文本"), txtEdit);
        auto* spFs = makeIntSpin(4, 200, node.fontSize, tfBox);
        connect(spFs, &QSpinBox::valueChanged, this, [this, path](int v) {
            if (doc_ && doc_->session().setNodeAttr(path, "FontSize", std::to_string(v), "", "tf-fs")) emit propertyEdited();
        });
        if (sharedColorEdit) tfForm->addRow(QStringLiteral("字体颜色"), sharedColorEdit);
        tfForm->addRow(QStringLiteral("字号"), spFs);
        addResourcePickerRow(tfForm, QStringLiteral("导入字体"), "FontResource", node.fontResource, fontFilter, tfBox, false, true);

        auto* pwdRow = new QWidget(tfBox);
        auto* pwdH = new QHBoxLayout(pwdRow);
        pwdH->setContentsMargins(0, 0, 0, 0);
        pwdH->setSpacing(6);
        auto* chkPwd = new QCheckBox(QStringLiteral("启用"), pwdRow);
        chkPwd->setObjectName(QStringLiteral("chk_tf_password"));
        chkPwd->setChecked(node.passwordEnable);
        auto* pwdCharEdit = new QLineEdit(QString::fromStdString(node.passwordStyleText.empty() ? "*" : node.passwordStyleText), pwdRow);
        pwdCharEdit->setObjectName(QStringLiteral("edit_tf_password_char"));
        pwdCharEdit->setMaxLength(1);
        pwdCharEdit->setEnabled(node.passwordEnable);
        connect(chkPwd, &QCheckBox::toggled, this, [this, path, pwdCharEdit](bool checked) {
            pwdCharEdit->setEnabled(checked);
            if (doc_ && doc_->session().setNodeAttr(
                           path, "PasswordEnable",
                           csdstudio::core::CsdEditorSession::formatBool(checked),
                           "Toggle PasswordEnable")) {
                emit propertyEdited();
            }
        });
        connect(pwdCharEdit, &QLineEdit::editingFinished, this, [this, path, pwdCharEdit]() {
            const std::string mask = pwdCharEdit->text().isEmpty() ? "*" : pwdCharEdit->text().toStdString();
            if (doc_ && doc_->session().setNodeAttr(path, "PasswordStyleText", mask, "Change PasswordStyleText")) {
                emit propertyEdited();
            }
        });
        pwdH->addWidget(chkPwd);
        pwdH->addWidget(pwdCharEdit, 1);
        tfForm->addRow(QStringLiteral("显示密文"), pwdRow);

        auto* lenRow = new QWidget(tfBox);
        auto* lenH = new QHBoxLayout(lenRow);
        lenH->setContentsMargins(0, 0, 0, 0);
        lenH->setSpacing(6);
        auto* chkLen = new QCheckBox(QStringLiteral("启用"), lenRow);
        chkLen->setObjectName(QStringLiteral("chk_tf_max_length"));
        chkLen->setChecked(node.maxLengthEnable);
        auto* spMaxLen = makeIntSpin(1, 9999, std::max(1, node.maxLengthText), lenRow);
        spMaxLen->setObjectName(QStringLiteral("spin_tf_max_length"));
        spMaxLen->setEnabled(node.maxLengthEnable);
        connect(chkLen, &QCheckBox::toggled, this, [this, path, spMaxLen](bool checked) {
            spMaxLen->setEnabled(checked);
            if (doc_ && doc_->session().setNodeAttr(
                           path, "MaxLengthEnable",
                           csdstudio::core::CsdEditorSession::formatBool(checked),
                           "Toggle MaxLengthEnable")) {
                emit propertyEdited();
            }
        });
        connect(spMaxLen, &QSpinBox::valueChanged, this, [this, path](int v) {
            if (doc_ && doc_->session().setNodeAttr(path, "MaxLengthText", std::to_string(v),
                                                    "Change MaxLengthText", "tf-maxlen")) {
                emit propertyEdited();
            }
        });
        lenH->addWidget(chkLen);
        lenH->addWidget(spMaxLen, 1);
        tfForm->addRow(QStringLiteral("长度限制"), lenRow);

        mainLayout->addWidget(tfBox);
    } else if (ct == "LoadingBarObjectData") {
        QFormLayout* lbForm = nullptr;
        auto* lbBox = makeSectionBox(QStringLiteral("特性"), lbForm, container);
        addResourcePickerRow(lbForm, QStringLiteral("背景样式"), "ImageFileData", node.imageFileData, imgFilter, lbBox, true);

        auto* progRow = new QWidget(lbBox);
        auto* progH = new QHBoxLayout(progRow);
        progH->setContentsMargins(0, 0, 0, 0);
        progH->setSpacing(6);
        auto* progSlider = makeProgressSlider(0, 100, node.progressInfo, progRow);
        progSlider->setObjectName(QStringLiteral("slider_progress"));
        auto* spProg = makeIntSpin(0, 100, node.progressInfo, progRow);
        spProg->setObjectName(QStringLiteral("spin_progress"));
        spProg->setSuffix(QStringLiteral(" %"));
        spProg->setFixedWidth(64);
        auto applyProg = [this, path](int v) {
            if (doc_ && doc_->session().setNodeAttr(path, "ProgressInfo", std::to_string(v), "", "lb-prog")) {
                emit propertyEdited();
            }
        };
        connect(progSlider, &QSlider::valueChanged, this, [spProg, applyProg](int v) {
            { const QSignalBlocker b(spProg); spProg->setValue(v); }
            applyProg(v);
        });
        connect(spProg, &QSpinBox::valueChanged, this, [progSlider, applyProg](int v) {
            { const QSignalBlocker b(progSlider); progSlider->setValue(v); }
            applyProg(v);
        });
        progH->addWidget(progSlider, 1);
        progH->addWidget(spProg);
        lbForm->addRow(QStringLiteral("进度"), progRow);

        auto* cbProgDir = new QComboBox(lbBox);
        cbProgDir->setObjectName(QStringLiteral("combo_progress_type"));
        cbProgDir->addItem(QStringLiteral("从左到右 (Left to Right)"), QStringLiteral("Left_To_Right"));
        cbProgDir->addItem(QStringLiteral("从右到左 (Right to Left)"), QStringLiteral("Right_To_Left"));
        const int dirIdx = cbProgDir->findData(QString::fromStdString(node.loadingBarDirection));
        cbProgDir->setCurrentIndex(std::max(0, dirIdx));
        connect(cbProgDir, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, path, cbProgDir](int) {
            if (doc_ && doc_->session().setNodeAttr(
                           path, "ProgressType",
                           cbProgDir->currentData().toString().toStdString(),
                           "Change ProgressType")) {
                emit propertyEdited();
            }
        });
        lbForm->addRow(QStringLiteral("类型"), cbProgDir);

        mainLayout->addWidget(lbBox);
    } else if (ct == "CheckBoxObjectData") {
        QFormLayout* cbForm = nullptr;
        auto* cbBox = makeSectionBox(QStringLiteral("特性"), cbForm, container);
        addResourcePickerRow(cbForm, QStringLiteral("正常态背景"), "NormalBackFileData",
                             node.normalBackFileData, imgFilter, cbBox, true);
        addResourcePickerRow(cbForm, QStringLiteral("按下态背景"), "PressedBackFileData",
                             node.pressedBackFileData, imgFilter, cbBox, true);
        addResourcePickerRow(cbForm, QStringLiteral("禁用态背景"), "DisableBackFileData",
                             node.disableBackFileData, imgFilter, cbBox, true);
        addResourcePickerRow(cbForm, QStringLiteral("选中态前景"), "NodeNormalFileData",
                             node.nodeNormalFileData, imgFilter, cbBox, true);
        addResourcePickerRow(cbForm, QStringLiteral("禁用态前景"), "NodeDisableFileData",
                             node.nodeDisableFileData, imgFilter, cbBox, true);
        addDisplayStateRow(cbForm, cbBox, node.displayState);

        auto* chkChecked = new QCheckBox(QStringLiteral("默认选中 (CheckedState)"), cbBox);
        chkChecked->setChecked(node.checkedState);
        connect(chkChecked, &QCheckBox::toggled, this, [this, path](bool checked) {
            if (doc_ && doc_->session().setNodeAttr(
                           path, "CheckedState",
                           csdstudio::core::CsdEditorSession::formatBool(checked),
                           "Toggle CheckedState")) {
                emit propertyEdited();
            }
        });
        cbForm->addRow(chkChecked);
        mainLayout->addWidget(cbBox);
    } else if (ct == "SliderObjectData") {
        QFormLayout* slForm = nullptr;
        auto* slBox = makeSectionBox(QStringLiteral("特性"), slForm, container);
        addResourcePickerRow(slForm, QStringLiteral("背景条"), "BackGroundData",
                             node.barFileData, imgFilter, slBox, true);
        addResourcePickerRow(slForm, QStringLiteral("进度条"), "ProgressBarData",
                             node.progressBarData, imgFilter, slBox, true);
        addResourcePickerRow(slForm, QStringLiteral("滑块常态"), "BallNormalData",
                             node.ballNormalData, imgFilter, slBox, true);
        addResourcePickerRow(slForm, QStringLiteral("滑块按下态"), "BallPressedData",
                             node.ballPressedData, imgFilter, slBox, true);
        addResourcePickerRow(slForm, QStringLiteral("滑块禁用态"), "BallDisabledData",
                             node.ballDisabledData, imgFilter, slBox, true);
        addDisplayStateRow(slForm, slBox, node.displayState);

        auto* pctRow = new QWidget(slBox);
        auto* pctH = new QHBoxLayout(pctRow);
        pctH->setContentsMargins(0, 0, 0, 0);
        pctH->setSpacing(6);
        auto* pctSlider = makeProgressSlider(0, 100, node.percentInfo, pctRow);
        pctSlider->setObjectName(QStringLiteral("slider_percent"));
        auto* spPercent = makeIntSpin(0, 100, node.percentInfo, pctRow);
        spPercent->setObjectName(QStringLiteral("spin_percent"));
        spPercent->setSuffix(QStringLiteral(" %"));
        spPercent->setFixedWidth(64);
        auto applyPct = [this, path](int v) {
            if (doc_ && doc_->session().setNodeAttr(path, "PercentInfo", std::to_string(v),
                                                    "Change PercentInfo", "sl-percent")) {
                emit propertyEdited();
            }
        };
        connect(pctSlider, &QSlider::valueChanged, this, [spPercent, applyPct](int v) {
            { const QSignalBlocker b(spPercent); spPercent->setValue(v); }
            applyPct(v);
        });
        connect(spPercent, &QSpinBox::valueChanged, this, [pctSlider, applyPct](int v) {
            { const QSignalBlocker b(pctSlider); pctSlider->setValue(v); }
            applyPct(v);
        });
        pctH->addWidget(pctSlider, 1);
        pctH->addWidget(spPercent);
        slForm->addRow(QStringLiteral("滑动进度"), pctRow);
        mainLayout->addWidget(slBox);
    } else if (ct == "PanelObjectData" || ct == "ScrollViewObjectData" ||
               ct == "ListViewObjectData" || ct == "PageViewObjectData") {
        QFormLayout* pnForm = nullptr;
        const QString sectionTitle = QStringLiteral("特性");
        auto* pnBox = makeSectionBox(sectionTitle, pnForm, container);

        auto* chkClip = new QCheckBox(QStringLiteral("裁切"), pnBox);
        chkClip->setToolTip(QStringLiteral("ClipAble：裁剪超出边界的内容"));
        chkClip->setChecked(node.clipAble);
        connect(chkClip, &QCheckBox::toggled, this, [this, path](bool c) {
            if (doc_ && doc_->session().setNodeAttr(path, "ClipAble", csdstudio::core::CsdEditorSession::formatBool(c))) emit propertyEdited();
        });
        pnForm->addRow(chkClip);
        const int insertAfterClip = pnForm->rowCount();

        auto* cbBgType = new QComboBox(pnBox);
        cbBgType->addItem(QStringLiteral("无背景色"), 0);
        cbBgType->addItem(QStringLiteral("单色填充"), 1);
        cbBgType->addItem(QStringLiteral("线性渐变"), 2);
        cbBgType->setCurrentIndex(std::clamp(node.comboBoxIndex, 0, 2));
        connect(cbBgType, &QComboBox::currentIndexChanged, this, [this, path, cbBgType](int) {
            if (doc_ && doc_->session().setNodeAttr(path, "ComboBoxIndex", std::to_string(cbBgType->currentData().toInt()))) {
                emit propertyEdited();
                scheduleInspectorRebuild();
            }
        });
        pnForm->addRow(QStringLiteral("背景填充"), cbBgType);

        if (node.comboBoxIndex == 1) {
            auto* bgColorEdit = new ColorEditWidget(node.singleColor, pnBox);
            bgColorEdit->colorCommitted = [this, path](const csdstudio::core::ColorRGBA& next) {
                if (doc_ && doc_->session().setNodeColor(path, "SingleColor", next, false)) {
                    emit propertyEdited();
                    scheduleInspectorRebuild();
                }
            };
            pnForm->addRow(QStringLiteral("背景颜色 (Color)"), bgColorEdit);
        } else if (node.comboBoxIndex == 2) {
            auto* firstColorEdit = new ColorEditWidget(node.firstColor, pnBox);
            firstColorEdit->colorCommitted = [this, path](const csdstudio::core::ColorRGBA& next) {
                if (doc_ && doc_->session().setNodeColor(path, "FirstColor", next, false)) {
                    emit propertyEdited();
                    scheduleInspectorRebuild();
                }
            };
            pnForm->addRow(QStringLiteral("起始颜色 (First)"), firstColorEdit);

            auto* endColorEdit = new ColorEditWidget(node.endColor, pnBox);
            endColorEdit->colorCommitted = [this, path](const csdstudio::core::ColorRGBA& next) {
                if (doc_ && doc_->session().setNodeColor(path, "EndColor", next, false)) {
                    emit propertyEdited();
                    scheduleInspectorRebuild();
                }
            };
            pnForm->addRow(QStringLiteral("结束颜色 (End)"), endColorEdit);

            auto* spAngle = makeFloatSpin(-360.0, 360.0, 5.0, 1, node.colorAngle, pnBox);
            spAngle->setSuffix(QStringLiteral(" °"));
            connect(spAngle, &QDoubleSpinBox::valueChanged, this, [this, path](double v) {
                if (doc_ && doc_->session().setNodeAttr(
                               path, "ColorAngle", QString::number(v, 'f', 4).toStdString(),
                               "Change ColorAngle", "bg-angle")) {
                    emit propertyEdited();
                }
            });
            pnForm->addRow(QStringLiteral("渐变角度 (Angle)"), spAngle);
        }

        if (node.comboBoxIndex > 0) {
            auto* bgOpRow = new QWidget(pnBox);
            auto* bgOpH = new QHBoxLayout(bgOpRow);
            bgOpH->setContentsMargins(0, 0, 0, 0);
            bgOpH->setSpacing(6);
            auto* bgAlphaSlider = makeOpacitySlider(node.backColorAlpha, bgOpRow);
            bgAlphaSlider->setObjectName(QStringLiteral("slider_bg_opacity"));
            auto* spBgAlpha = makeIntSpin(0, 255, node.backColorAlpha, bgOpRow);
            spBgAlpha->setObjectName(QStringLiteral("spin_bg_opacity"));
            spBgAlpha->setFixedWidth(58);
            auto applyBgAlpha = [this, path](int v) {
                if (doc_ && doc_->session().setNodeAttr(path, "BackColorAlpha", std::to_string(v), "", "bg-alpha")) {
                    emit propertyEdited();
                }
            };
            connect(bgAlphaSlider, &QSlider::valueChanged, this, [spBgAlpha, applyBgAlpha](int v) {
                { const QSignalBlocker b(spBgAlpha); spBgAlpha->setValue(v); }
                applyBgAlpha(v);
            });
            connect(spBgAlpha, &QSpinBox::valueChanged, this, [bgAlphaSlider, applyBgAlpha](int v) {
                { const QSignalBlocker b(bgAlphaSlider); bgAlphaSlider->setValue(v); }
                applyBgAlpha(v);
            });
            bgOpH->addWidget(bgAlphaSlider, 1);
            bgOpH->addWidget(spBgAlpha);
            pnForm->addRow(QStringLiteral("背景透明度 (Opacity)"), bgOpRow);
        }

        addResourcePickerRow(pnForm, QStringLiteral("背景图片"), "FileData", node.fileData, imgFilter, pnBox, true);
        const int extraStart = pnForm->rowCount();

        if (ct == "ScrollViewObjectData" || ct == "ListViewObjectData") {
            auto* chkBounce = new QCheckBox(QStringLiteral("回弹"), pnBox);
            chkBounce->setToolTip(QStringLiteral("IsBounceEnabled"));
            chkBounce->setChecked(node.isBounceEnabled);
            connect(chkBounce, &QCheckBox::toggled, this, [this, path](bool checked) {
                if (doc_ && doc_->session().setNodeAttr(
                               path, "IsBounceEnabled",
                               csdstudio::core::CsdEditorSession::formatBool(checked),
                               "Toggle IsBounceEnabled")) {
                    emit propertyEdited();
                }
            });
            pnForm->addRow(chkBounce);

            // Integer-only SpinBoxes prevent the Cocos Studio 3.10 InnerNodeSize float crash!
            auto* innerRow = new QWidget(pnBox);
            auto* ih = new QHBoxLayout(innerRow);
            ih->setContentsMargins(0, 0, 0, 0);
            auto* spIW = makeIntSpin(0, 99999, static_cast<int>(std::round(node.innerNodeSize.x)), innerRow);
            auto* spIH = makeIntSpin(0, 99999, static_cast<int>(std::round(node.innerNodeSize.y)), innerRow);
            connect(spIW, &QSpinBox::valueChanged, this, [this, path](int v) {
                if (doc_ && doc_->session().setNodeChildAttr(path, "InnerNodeSize", "Width", std::to_string(v), "", "in-w")) emit propertyEdited();
            });
            connect(spIH, &QSpinBox::valueChanged, this, [this, path](int v) {
                if (doc_ && doc_->session().setNodeChildAttr(path, "InnerNodeSize", "Height", std::to_string(v), "", "in-h")) emit propertyEdited();
            });
            ih->addWidget(new QLabel(QStringLiteral("W"), innerRow));
            ih->addWidget(spIW, 1);
            ih->addWidget(new QLabel(QStringLiteral("H"), innerRow));
            ih->addWidget(spIH, 1);
            pnForm->addRow(QStringLiteral("滚动区域"), innerRow);
        }

        if (ct == "ScrollViewObjectData") {
            auto* cbDir = new QComboBox(pnBox);
            cbDir->addItem(QStringLiteral("垂直 (Vertical)"), QStringLiteral("Vertical"));
            cbDir->addItem(QStringLiteral("水平 (Horizontal)"), QStringLiteral("Horizontal"));
            cbDir->addItem(QStringLiteral("双向 (Vertical_Horizontal)"),
                           QStringLiteral("Vertical_Horizontal"));
            const QString dir = QString::fromStdString(node.scrollDirectionType);
            int dirIndex = cbDir->findData(dir);
            if (dirIndex < 0 && !dir.isEmpty()) {
                cbDir->addItem(dir, dir);
                dirIndex = cbDir->count() - 1;
            }
            cbDir->setCurrentIndex(std::max(0, dirIndex));
            connect(cbDir, &QComboBox::currentIndexChanged, this, [this, path, cbDir](int) {
                if (doc_ && doc_->session().setNodeAttr(
                               path, "ScrollDirectionType",
                               cbDir->currentData().toString().toStdString(),
                               "Change ScrollDirectionType")) {
                    emit propertyEdited();
                }
            });
            pnForm->addRow(QStringLiteral("滚动方向"), cbDir);

            auto* barRow = new QWidget(pnBox);
            auto* barLayout = new QHBoxLayout(barRow);
            barLayout->setContentsMargins(0, 0, 0, 0);
            auto* chkBar = new QCheckBox(QStringLiteral("显示滚动条"), barRow);
            chkBar->setChecked(node.barEnabled);
            auto* chkAutoHide = new QCheckBox(QStringLiteral("自动隐藏"), barRow);
            chkAutoHide->setChecked(node.barAutoHide);
            barLayout->addWidget(chkBar);
            barLayout->addWidget(chkAutoHide);
            barLayout->addStretch(1);
            connect(chkBar, &QCheckBox::toggled, this, [this, path](bool checked) {
                if (doc_ && doc_->session().setNodeAttr(
                               path, "BarEnabled",
                               csdstudio::core::CsdEditorSession::formatBool(checked),
                               "Toggle BarEnabled")) {
                    emit propertyEdited();
                }
            });
            connect(chkAutoHide, &QCheckBox::toggled, this, [this, path](bool checked) {
                if (doc_ && doc_->session().setNodeAttr(
                               path, "BarAutoHide",
                               csdstudio::core::CsdEditorSession::formatBool(checked),
                               "Toggle BarAutoHide")) {
                    emit propertyEdited();
                }
            });
            pnForm->addRow(QStringLiteral("滚动条"), barRow);

            auto* spHideTime = new QDoubleSpinBox(pnBox);
            spHideTime->setRange(0.0, 10.0);
            spHideTime->setDecimals(2);
            spHideTime->setSingleStep(0.1);
            spHideTime->setValue(node.barAutoHideTime);
            connect(spHideTime, &QDoubleSpinBox::valueChanged, this,
                    [this, path](double v) {
                        if (doc_ && doc_->session().setNodeAttr(
                                       path, "BarAutoHideTime",
                                       QString::number(v, 'f', 2).toStdString(),
                                       "Change BarAutoHideTime", "bar-hide-time")) {
                            emit propertyEdited();
                        }
                    });
            pnForm->addRow(QStringLiteral("滚动条隐藏延时 (秒)"), spHideTime);
        } else if (ct == "ListViewObjectData") {
            auto* cbDir = new QComboBox(pnBox);
            cbDir->addItem(QStringLiteral("垂直 (Vertical)"), QStringLiteral("Vertical"));
            cbDir->addItem(QStringLiteral("水平 (Horizontal)"), QStringLiteral("Horizontal"));
            const QString dir = QString::fromStdString(node.listDirection);
            int dirIndex = cbDir->findData(dir);
            if (dirIndex < 0 && !dir.isEmpty()) {
                cbDir->addItem(dir, dir);
                dirIndex = cbDir->count() - 1;
            }
            cbDir->setCurrentIndex(std::max(0, dirIndex));
            connect(cbDir, &QComboBox::currentIndexChanged, this, [this, path, cbDir](int) {
                if (doc_ && doc_->session().setNodeAttr(
                               path, "DirectionType",
                               cbDir->currentData().toString().toStdString(),
                               "Change ListView Direction")) {
                    emit propertyEdited();
                }
            });
            pnForm->addRow(QStringLiteral("滚动方向"), cbDir);

            auto* spMargin = makeIntSpin(0, 9999, node.itemMargin, pnBox);
            connect(spMargin, &QSpinBox::valueChanged, this, [this, path](int v) {
                if (doc_ && doc_->session().setNodeAttr(
                               path, "ItemMargin", std::to_string(v),
                               "Change ItemMargin", "list-margin")) {
                    emit propertyEdited();
                }
            });

            auto addAlignRow = [this, path, pnBox, pnForm](const QString& label,
                                                           const QString& attr,
                                                           const QString& current,
                                                           const QStringList& values) {
                auto* combo = new QComboBox(pnBox);
                combo->addItem(QStringLiteral("默认 (不写入)"), QString());
                for (const QString& value : values) {
                    combo->addItem(value, value);
                }
                int index = combo->findData(current);
                if (index < 0 && !current.isEmpty()) {
                    combo->addItem(current, current);
                    index = combo->count() - 1;
                }
                combo->setCurrentIndex(std::max(0, index));
                connect(combo, &QComboBox::currentIndexChanged, this,
                        [this, path, attr, combo](int) {
                            if (!doc_) return;
                            const QString value = combo->currentData().toString();
                            const bool changed =
                                value.isEmpty()
                                    ? doc_->session().removeNodeAttr(
                                          path, attr.toStdString(),
                                          (QStringLiteral("Clear ") + attr).toStdString())
                                    : doc_->session().setNodeAttr(
                                          path, attr.toStdString(), value.toStdString(),
                                          (QStringLiteral("Change ") + attr).toStdString());
                            if (changed) emit propertyEdited();
                        });
                pnForm->addRow(label, combo);
            };
            addAlignRow(QStringLiteral("子控件水平对齐"), QStringLiteral("HorizontalType"),
                        QString::fromStdString(node.listHorizontalType),
                        {QStringLiteral("Align_Left"), QStringLiteral("Align_HorizontalCenter"),
                         QStringLiteral("Align_Right")});
            addAlignRow(QStringLiteral("子控件垂直对齐"), QStringLiteral("VerticalType"),
                        QString::fromStdString(node.listVerticalType),
                        {QStringLiteral("Align_Top"), QStringLiteral("Align_VerticalCenter"),
                         QStringLiteral("Align_Bottom")});
            pnForm->addRow(QStringLiteral("子控件间隔"), spMargin);
        } else if (ct == "PageViewObjectData") {
            auto* cbDir = new QComboBox(pnBox);
            cbDir->addItem(QStringLiteral("水平 (Horizontal)"), QStringLiteral("0"));
            cbDir->addItem(QStringLiteral("垂直 (Vertical)"), QStringLiteral("1"));
            cbDir->setToolTip(QStringLiteral(
                "写入 CSD 的 ScrollDirectionType；当前 3.10 CSB 架构未包含 PageView 方向字段，"
                "因此导出 CSB 时不会改变引擎方向"));
            QString dir = QString::fromStdString(node.scrollDirectionType);
            if (dir.isEmpty()) dir = QStringLiteral("0");
            int dirIndex = cbDir->findData(dir);
            if (dirIndex < 0) {
                cbDir->addItem(dir, dir);
                dirIndex = cbDir->count() - 1;
            }
            cbDir->setCurrentIndex(dirIndex);
            connect(cbDir, &QComboBox::currentIndexChanged, this, [this, path, cbDir](int) {
                if (doc_ && doc_->session().setNodeAttr(
                               path, "ScrollDirectionType",
                               cbDir->currentData().toString().toStdString(),
                               "Change PageView Direction")) {
                    emit propertyEdited();
                }
            });
            pnForm->addRow(QStringLiteral("滚动方向 (Scroll Direction)"), cbDir);
        }
        if (ct == "ScrollViewObjectData" || ct == "ListViewObjectData") {
            const int extraEnd = pnForm->rowCount();
            std::vector<QFormLayout::TakeRowResult> moved;
            moved.reserve(static_cast<size_t>(std::max(0, extraEnd - extraStart)));
            while (pnForm->rowCount() > extraStart) {
                moved.push_back(pnForm->takeRow(extraStart));
            }
            int at = insertAfterClip;
            for (auto& taken : moved) {
                QWidget* label = taken.labelItem ? taken.labelItem->widget() : nullptr;
                QWidget* field = taken.fieldItem ? taken.fieldItem->widget() : nullptr;
                delete taken.labelItem;
                delete taken.fieldItem;
                taken.labelItem = nullptr;
                taken.fieldItem = nullptr;
                if (label && field) pnForm->insertRow(at, label, field);
                else if (field) pnForm->insertRow(at, field);
                else if (label) pnForm->insertRow(at, label);
                ++at;
            }
        }
        mainLayout->addWidget(pnBox);
    } else if (ct == "ProjectNodeObjectData") {
        QFormLayout* pjForm = nullptr;
        auto* pjBox = makeSectionBox(QStringLiteral("特性"), pjForm, container);
        addResourcePickerRow(pjForm, QStringLiteral("引用 CSD"), "FileData",
                             node.fileData, QStringLiteral("CSD Scene (*.csd)"), pjBox);
        if (!node.fileData.path.empty()) {
            auto* btnOpenSub = new QPushButton(QStringLiteral("在新标签页打开此子 CSD ↗"), pjBox);
            connect(btnOpenSub, &QPushButton::clicked, this, [this, rel = node.fileData.path]() {
                const auto resolved = paths_.resolveAsset(rel);
                if (!resolved.empty()) {
                    emit openSubCsdRequested(pathToQString(resolved));
                }
            });
            pjForm->addRow(btnOpenSub);
        }
        mainLayout->addWidget(pjBox);
    } else if (ct == "ParticleObjectData") {
        QFormLayout* ptForm = nullptr;
        auto* ptBox = makeSectionBox(QStringLiteral("特性"), ptForm, container);
        addResourcePickerRow(ptForm, QStringLiteral("数据来源 (.plist)"), "FileData",
                             node.fileData, QStringLiteral("粒子文件 (*.plist)"), ptBox, false, true);
        addBlendFuncRows(ptForm, ptBox, node.blendSrc, node.blendDst);
        if (!node.fileData.path.empty() && assetCache_) {
            const auto* desc = assetCache_->getParticleSystem(node.fileData.path);
            auto* infoLabel = new QLabel(ptBox);
            infoLabel->setWordWrap(true);
            infoLabel->setStyleSheet(QStringLiteral("color: #9aa0ab; font-size: 11px;"));
            if (desc) {
                const QString durText =
                    desc->duration < 0.0
                        ? QStringLiteral("循环 (-1)")
                        : QStringLiteral("%1 s").arg(QString::number(desc->duration, 'f', 2));
                const QString texText =
                    !desc->textureFileName.isEmpty()
                        ? desc->textureFileName
                        : (!desc->textureImageData.isEmpty() ? QStringLiteral("内嵌纹理")
                                                             : QStringLiteral("无"));
                infoLabel->setText(QStringLiteral("最大粒子数：%1 · 持续时间：%2 · 纹理：%3")
                                       .arg(desc->maxParticles)
                                       .arg(durText, texText));
            } else {
                infoLabel->setStyleSheet(QStringLiteral("color: #e06c75; font-size: 11px;"));
                infoLabel->setText(QStringLiteral("无法解析该粒子 plist，请检查文件路径或格式"));
            }
            ptForm->addRow(QStringLiteral("粒子信息"), infoLabel);
        }
        mainLayout->addWidget(ptBox);
    } else if (ct == "TextAtlasObjectData") {
        QFormLayout* taForm = nullptr;
        auto* taBox = makeSectionBox(QStringLiteral("特性"), taForm, container);

        auto* txtEdit = new QLineEdit(QString::fromStdString(node.labelText), taBox);
        connect(txtEdit, &QLineEdit::editingFinished, this, [this, path, txtEdit]() {
            if (doc_ && doc_->session().setNodeAttr(path, "LabelText",
                                                    txtEdit->text().toStdString(), "Edit LabelText")) {
                emit propertyEdited();
            }
        });

        addResourcePickerRow(taForm, QStringLiteral("标签图片"), "LabelAtlasFileImage_CNB",
                             node.labelAtlasFileData, imgFilter, taBox, true);

        auto* startEdit = new QLineEdit(QString::fromStdString(node.startChar), taBox);
        startEdit->setMaxLength(1);
        startEdit->setToolTip(QStringLiteral("图集第一个字符（StartChar），后续字符按 Unicode 顺延"));
        connect(startEdit, &QLineEdit::editingFinished, this, [this, path, startEdit]() {
            if (doc_ && doc_->session().setNodeAttr(path, "StartChar",
                                                    startEdit->text().toStdString(),
                                                    "Change StartChar")) {
                emit propertyEdited();
            }
        });
        taForm->addRow(QStringLiteral("标签首字符"), startEdit);

        auto* spCw = makeIntSpin(1, 4096, node.charWidth, taBox);
        auto* spCh = makeIntSpin(1, 4096, node.charHeight, taBox);
        connect(spCw, &QSpinBox::valueChanged, this, [this, path](int v) {
            if (doc_ && doc_->session().setNodeAttr(path, "CharWidth", std::to_string(v),
                                                    "Change CharWidth", "ta-cw")) {
                emit propertyEdited();
            }
        });
        connect(spCh, &QSpinBox::valueChanged, this, [this, path](int v) {
            if (doc_ && doc_->session().setNodeAttr(path, "CharHeight", std::to_string(v),
                                                    "Change CharHeight", "ta-ch")) {
                emit propertyEdited();
            }
        });
        taForm->addRow(QStringLiteral("字宽"), spCw);
        taForm->addRow(QStringLiteral("字高"), spCh);
        taForm->addRow(QStringLiteral("文本"), txtEdit);
        mainLayout->addWidget(taBox);
    }

    QFormLayout* advForm = nullptr;
    auto* advBox = makeSectionBox(QStringLiteral("高级属性"), advForm, container);
    const bool showCallback = !node.isSceneRoot && ct != "SingleNodeObjectData" &&
                              ct != "SpriteObjectData" && ct != "ParticleObjectData";
    if (showCallback) {
        auto* cbType = new QComboBox(advBox);
        cbType->addItem(QStringLiteral("无"), QString());
        cbType->addItem(QStringLiteral("Click"), QStringLiteral("Click"));
        cbType->addItem(QStringLiteral("Touch"), QStringLiteral("Touch"));
        cbType->addItem(QStringLiteral("Event"), QStringLiteral("Event"));
        const QString currentType = QString::fromStdString(node.callBackType);
        int typeIndex = cbType->findData(currentType);
        if (typeIndex < 0 && !currentType.isEmpty()) {
            cbType->addItem(currentType, currentType);
            typeIndex = cbType->count() - 1;
        }
        cbType->setCurrentIndex(std::max(0, typeIndex));
        connect(cbType, qOverload<int>(&QComboBox::currentIndexChanged), this,
                [this, path, cbType](int) {
                    if (!doc_) return;
                    const QString value = cbType->currentData().toString();
                    const bool changed = value.isEmpty()
                        ? doc_->session().removeNodeAttr(path, "CallBackType", "Clear CallBackType")
                        : doc_->session().setNodeAttr(path, "CallBackType", value.toStdString(),
                                                      "Change CallBackType");
                    if (changed) emit propertyEdited();
                });
        advForm->addRow(QStringLiteral("回调类型"), cbType);

        auto* cbName = new QLineEdit(QString::fromStdString(node.callBackName), advBox);
        cbName->setPlaceholderText(QStringLiteral("回调名称"));
        connect(cbName, &QLineEdit::editingFinished, this, [this, path, cbName]() {
            if (!doc_) return;
            const std::string value = cbName->text().trimmed().toStdString();
            const bool changed = value.empty()
                ? doc_->session().removeNodeAttr(path, "CallBackName", "Clear CallBackName")
                : doc_->session().setNodeAttr(path, "CallBackName", value, "Change CallBackName");
            if (changed) emit propertyEdited();
        });
        advForm->addRow(QStringLiteral("回调名称"), cbName);
    }
    auto* frameEdit = new QLineEdit(QString::fromStdString(node.frameEvent), advBox);
    frameEdit->setPlaceholderText(QStringLiteral("帧事件"));
    connect(frameEdit, &QLineEdit::editingFinished, this, [this, path, frameEdit]() {
        if (!doc_) return;
        const std::string value = frameEdit->text().toStdString();
        const bool changed = value.empty()
            ? doc_->session().removeNodeAttr(path, "FrameEvent", "Clear FrameEvent")
            : doc_->session().setNodeAttr(path, "FrameEvent", value, "Change FrameEvent");
        if (changed) emit propertyEdited();
    });
    advForm->addRow(QStringLiteral("帧事件"), frameEdit);
    advForm->addRow(QStringLiteral("用户数据"), userDataEdit);
    mainLayout->addWidget(advBox);

    mainLayout->addStretch(1);
    installInputEventFilter(container);
    scrollArea_->setWidget(container);
    formContainer_ = container;
}

// 统一属性输入框的键盘行为：
//   * 通过 Tab / Shift+Tab 跳入时全选当前值（可直接输入覆盖）；
//   * 回车 = 确认当前值并跳到下一项（与 Tab 一致）；Tab 本身保持 Qt 默认的前进行为。
void InspectorPanel::installInputEventFilter(QWidget* container) {
    const auto lineEdits = container->findChildren<QLineEdit*>();
    for (QLineEdit* le : lineEdits) le->installEventFilter(this);
    const auto spins = container->findChildren<QAbstractSpinBox*>();
    for (QAbstractSpinBox* sb : spins) {
        // WheelFocus 会让未点击的数字框也响应滚轮。改成点击或 Tab 才获得焦点。
        sb->setFocusPolicy(Qt::StrongFocus);
        sb->installEventFilter(this);
    }
    const auto combos = container->findChildren<QComboBox*>();
    for (QComboBox* cb : combos) {
        cb->setFocusPolicy(Qt::StrongFocus);
        cb->installEventFilter(this);
    }
    const auto sliders = container->findChildren<QSlider*>();
    for (QSlider* slider : sliders) {
        slider->setFocusPolicy(Qt::StrongFocus);
        slider->installEventFilter(this);
    }
}

bool InspectorPanel::eventFilter(QObject* obj, QEvent* event) {
    if (event->type() == QEvent::Wheel) {
        // 数字框的滚轮事件落在内部 QLineEdit 上，外层过滤器收不到。
        // 沿父链找到真正会改值的控件：未点击选中时只滚动属性栏。
        QWidget* editor = nullptr;
        for (auto* w = qobject_cast<QWidget*>(obj); w && w != this; w = w->parentWidget()) {
            if (qobject_cast<QAbstractSpinBox*>(w) || qobject_cast<QComboBox*>(w) ||
                qobject_cast<QSlider*>(w)) {
                editor = w;
                break;
            }
        }
        if (editor && !editor->hasFocus()) {
            if (scrollArea_ && scrollArea_->viewport()) {
                const auto* wheel = static_cast<QWheelEvent*>(event);
                QWidget* viewport = scrollArea_->viewport();
                const QPointF pos = viewport->rect().center();
                QWheelEvent forwarded(pos, viewport->mapToGlobal(pos.toPoint()), wheel->pixelDelta(),
                                      wheel->angleDelta(), wheel->buttons(), wheel->modifiers(),
                                      wheel->phase(), wheel->inverted(), wheel->source());
                QCoreApplication::sendEvent(viewport, &forwarded);
            }
            return true;
        }
        // 滚轮落在数字框内部的文字上。点中之后转发给数字框本身改值。
        if (editor && editor != obj) {
            QCoreApplication::sendEvent(editor, event);
            return true;
        }
    } else if (event->type() == QEvent::FocusIn) {
        const auto* fe = static_cast<QFocusEvent*>(event);
        const bool viaKeyboard = fe->reason() == Qt::TabFocusReason ||
                                 fe->reason() == Qt::BacktabFocusReason ||
                                 fe->reason() == Qt::ShortcutFocusReason;
        if (viaKeyboard) {
            if (auto* le = qobject_cast<QLineEdit*>(obj)) {
                le->selectAll();
            } else if (auto* sb = qobject_cast<QAbstractSpinBox*>(obj)) {
                if (auto* le = sb->findChild<QLineEdit*>()) le->selectAll();
            }
        }
    } else if (event->type() == QEvent::KeyPress) {
        const auto* ke = static_cast<QKeyEvent*>(event);
        if ((ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) &&
            (qobject_cast<QLineEdit*>(obj) || qobject_cast<QAbstractSpinBox*>(obj))) {
            // 让控件自身先同步提交（editingFinished 在此同步触发），随后按 Tab 语义前进。
            QTimer::singleShot(0, this, [this]() { focusNextPrevChild(true); });
        }
    }
    return QWidget::eventFilter(obj, event);
}

} // namespace csdstudio::app
