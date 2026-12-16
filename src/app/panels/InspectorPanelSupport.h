#pragma once

// Shared widgets/helpers for the InspectorPanel section builders. Header-only so
// both InspectorPanelSections.cpp and InspectorPanelWidgetSections.cpp can use
// them without another translation-unit-local copy.

#include <QColorDialog>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QIcon>
#include <QLineEdit>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QToolButton>
#include <algorithm>
#include <cmath>
#include <functional>
#include <utility>

#include "app/DragDrop.h"
#include "core/scene/SceneModel.h"

namespace csdstudio::app::inspector {


inline QDoubleSpinBox* makeFloatSpin(double minVal, double maxVal, double step, int decimals, double val, QWidget* parent) {
    auto* sb = new QDoubleSpinBox(parent);
    sb->setRange(minVal, maxVal);
    sb->setSingleStep(step);
    sb->setDecimals(decimals);
    sb->setValue(val);
    sb->setKeyboardTracking(false);
    sb->setMinimumWidth(48);
    return sb;
}

inline QString formatSizeNumber(double value) {
    QString text = QString::number(value, 'f', 2);
    if (text.contains(QLatin1Char('.'))) {
        while (text.endsWith(QLatin1Char('0'))) text.chop(1);
        if (text.endsWith(QLatin1Char('.'))) text.chop(1);
    }
    return text;
}

// Per-axis unit of the Transform rows, read from the node's LayoutComponent
// flags: true means the axis is laid out as a percentage of the parent.
struct AxisPercent {
    bool posX = false;
    bool posY = false;
    bool sizeW = false;
    bool sizeH = false;
};

inline AxisPercent axisPercentOf(const csdstudio::core::SceneNode& node) {
    return {node.posPercentXEnabled, node.posPercentYEnabled, node.sizePercentXEnabled,
            node.sizePercentYEnabled};
}

// Value shown in a Transform spin box: pixels, or percent of the parent extent.
inline double axisDisplayValue(double pixels, double parentExtent, bool percent) {
    return (percent && parentExtent > 0.0) ? pixels / parentExtent * 100.0 : pixels;
}

// Scales a selected image so it fits inside a `side` × `side` box.
inline QPixmap resourceThumbnail(const QImage& image, int side) {
    return QPixmap::fromImage(image).scaled(
        side, side, Qt::KeepAspectRatio, Qt::SmoothTransformation);
}

inline QSpinBox* makeIntSpin(int minVal, int maxVal, int val, QWidget* parent) {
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

inline QGroupBox* makeSectionBox(const QString& title, QFormLayout*& outForm, QWidget* parent) {
    auto* box = new QGroupBox(title, parent);
    outForm = new QFormLayout(box);
    outForm->setContentsMargins(8, 10, 8, 8);
    outForm->setHorizontalSpacing(8);
    outForm->setVerticalSpacing(5);
    outForm->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    outForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    return box;
}

inline bool resourceFilterAccepts(const QString& filter, const QString& path) {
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
inline bool isImageResourcePath(const std::string& path) {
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

inline QIcon makeChainLinkIcon(bool linked) {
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

inline QToolButton* makeScaleLinkButton(bool checked, QWidget* parent) {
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

inline QSlider* makeProgressSlider(int minVal, int maxVal, int value, QWidget* parent) {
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

inline QSlider* makeOpacitySlider(int value, QWidget* parent) {
    return makeProgressSlider(0, 255, value, parent);
}

// Anchor preset grid: three rows (top / middle / bottom) by three columns
// (left / center / right), in CSD's Y-up coordinate space.
inline constexpr double kAnchorPresets[3][3][2] = {{{0.0, 1.0}, {0.5, 1.0}, {1.0, 1.0}},
                                                   {{0.0, 0.5}, {0.5, 0.5}, {1.0, 0.5}},
                                                   {{0.0, 0.0}, {0.5, 0.0}, {1.0, 0.0}}};

inline void applyAnchorPresetStyle(QPushButton* btn, bool isCurrent, bool isCenter) {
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
inline void syncAnchorPresetButtons(QWidget* container, double ax, double ay) {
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

} // namespace csdstudio::app::inspector
