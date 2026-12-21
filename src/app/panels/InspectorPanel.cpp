#include "app/panels/InspectorPanel.h"
#include "app/panels/InspectorPanelSupport.h"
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
#include <QMouseEvent>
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
#include <QWheelEvent>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <algorithm>
#include <cmath>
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
    editController_.setDocument(doc);
    hasBuiltPath_ = false;
    refreshInspector(true);
}

void InspectorPanel::scheduleInspectorRebuild() {
    QTimer::singleShot(0, this, [this]() { refreshInspector(true); });
}

bool InspectorPanel::applyAxisUnit(const std::vector<int>& scenePath, TransformAxis axis,
                                   bool percent) {
    if (!doc_) return false;
    auto& session = doc_->session();
    const csdstudio::core::SceneNode* node = session.nodeAt(scenePath);
    if (!node || node->isSceneRoot) return false;
    const csdstudio::core::SceneNode* parent = session.parentOf(scenePath);
    const float pw = parent ? parent->size.x : 0.0f;
    const float ph = parent ? parent->size.y : 0.0f;
    const bool isPosition = axis == TransformAxis::PosX || axis == TransformAxis::PosY;
    const bool isHorizontal = axis == TransformAxis::PosX || axis == TransformAxis::SizeW;
    // A percentage needs a parent extent to be measured against.
    if (percent && (isHorizontal ? pw : ph) <= 0.0f) return false;

    // Cocos Studio writes PositionPercentXEnabled for position and both
    // PercentWidthEnable / PercentWidthEnabled for size. The loader accepts the
    // legacy PositionPercentXEnable too, so an existing one is kept in step.
    std::vector<std::string> flags;
    if (isPosition) {
        const std::string name = isHorizontal ? "PositionPercentXEnabled" : "PositionPercentYEnabled";
        const std::string legacy = isHorizontal ? "PositionPercentXEnable" : "PositionPercentYEnable";
        flags.push_back(name);
        const auto* el = session.xmlDocument().elementAt(node->xmlPath);
        if (el && el->findAttr(legacy)) flags.push_back(legacy);
    } else if (isHorizontal) {
        flags = {"PercentWidthEnable", "PercentWidthEnabled"};
    } else {
        flags = {"PercentHeightEnable", "PercentHeightEnabled"};
    }

    // The ratio the loader reads when the flag is on. Written before the flag so
    // the node never has percent layout enabled with a stale ratio.
    const std::string preTag = isPosition ? "PrePosition" : "PreSize";
    const csdstudio::core::Vec2f pixels = isPosition ? node->position : node->size;
    const std::string label = "切换单位";
    const std::string mergeKey = "insp-unit";
    editController_.sealMergeGroup();
    bool changed = false;
    if (percent) {
        using csdstudio::core::CsdEditorSession;
        if (pw > 0.0f) {
            changed |= editController_.setNodeChildAttr(
                scenePath, preTag, "X", CsdEditorSession::formatFloat4(pixels.x / pw), label, mergeKey);
        }
        if (ph > 0.0f) {
            changed |= editController_.setNodeChildAttr(
                scenePath, preTag, "Y", CsdEditorSession::formatFloat4(pixels.y / ph), label, mergeKey);
        }
    }
    // "False" is a Cocos Studio default, so switching back to px drops the flag.
    for (const std::string& flag : flags) {
        changed |= editController_.setNodeAttr(scenePath, flag, percent ? "True" : "False", label,
                                               mergeKey);
    }
    editController_.sealMergeGroup();
    return changed;
}

bool InspectorPanel::syncNodeSizeToTexture(const std::vector<int>& scenePath,
                                           const std::string& xmlTag,
                                           const csdstudio::core::ResourceSpec& spec,
                                           bool manualReset) {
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
    // Changing an ImageView's picture leaves the widget size alone. 重置尺寸
    // is the only path that writes the new texture's pixel size.
    if (node->ctype == "ImageViewObjectData" && !manualReset) return false;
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

    if (!editController_.setNodeSize(scenePath, width, height)) return false;
    if (syncScale9) {
        const int middleWidth = std::max(0, texture.width() - leftEdge - rightEdge);
        const int middleHeight = std::max(0, texture.height() - topEdge - bottomEdge);
        editController_.setNodeAttr(scenePath, "Scale9Width", std::to_string(middleWidth));
        editController_.setNodeAttr(scenePath, "Scale9Height", std::to_string(middleHeight));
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
        editController_.setNodeAttr(scenePath, name, value, editLabel, mergeKey);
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
    editController_.sealMergeGroup();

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
    const inspector::AxisPercent units = inspector::axisPercentOf(*node);
    const bool sameUnits = units.posX == builtPosXPercent_ && units.posY == builtPosYPercent_ &&
                           units.sizeW == builtSizeWPercent_ && units.sizeH == builtSizeHPercent_;
    // Fast in-place update for live canvas drag / resize / inspector typing on the same selected node
    if (!forceRebuild && hasBuiltPath_ && builtScenePath_ == node->scenePath &&
        builtCtype_ == node->ctype && sameUnits && formContainer_ &&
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
        syncDouble(QStringLiteral("spin_pos_x"),
                   inspector::axisDisplayValue(node->position.x, parentW, units.posX));
        syncDouble(QStringLiteral("spin_pos_y"),
                   inspector::axisDisplayValue(node->position.y, parentH, units.posY));
        syncDouble(QStringLiteral("spin_size_w"),
                   inspector::axisDisplayValue(node->size.x, parentW, units.sizeW));
        syncDouble(QStringLiteral("spin_size_h"),
                   inspector::axisDisplayValue(node->size.y, parentH, units.sizeH));
        auto syncSizeLabel = [&](const QString& objName, double val) {
            if (auto* label = formContainer_->findChild<QLabel*>(objName)) {
                const QString text = inspector::formatSizeNumber(val);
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
        inspector::syncAnchorPresetButtons(formContainer_, node->anchorPoint.x, node->anchorPoint.y);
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
    const inspector::AxisPercent builtUnits = inspector::axisPercentOf(node);
    builtPosXPercent_ = builtUnits.posX;
    builtPosYPercent_ = builtUnits.posY;
    builtSizeWPercent_ = builtUnits.sizeW;
    builtSizeHPercent_ = builtUnits.sizeH;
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
        if (editController_.setNodeAttr(path, "Name", nameEdit->text().toStdString(), "Rename Node")) {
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
        buildBatchSection(container, mainLayout, node);
    } else {
        buildTransformSection(container, mainLayout, node);
        buildGeneralSection(container, mainLayout, node);
        buildScale9Section(container, mainLayout, node);
        buildWidgetSpecificSection(container, mainLayout, node);
        buildAdvancedSection(container, mainLayout, node);
    }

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
    if (event->type() == QEvent::MouseButtonRelease) {
        auto* thumb = qobject_cast<QLabel*>(obj);
        if (thumb && thumb->objectName() == QLatin1String("label_resource_thumb")) {
            const auto* mouse = static_cast<const QMouseEvent*>(event);
            if (mouse->button() == Qt::LeftButton) {
                const QString path = thumb->property("locatePath").toString();
                if (!path.isEmpty()) emit locateResourceRequested(path);
                return true;
            }
        }
    }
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
