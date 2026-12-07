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

using namespace inspector;


// Batch-edit form for multi-selection: every change applies to all selected nodes
// as one undo step.

void InspectorPanel::buildBatchSection(QWidget* container, QVBoxLayout* mainLayout,
                                        const csdstudio::core::SceneNode& node) {
    const size_t selectedCount = doc_->selectionPaths().size();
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
            if (doc_ && editController_.setNodesPosition(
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
            if (doc_ && editController_.setNodesSize(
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
            if (doc_ && editController_.setNodesRotationSkew(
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
            if (doc_ && editController_.setNodesScale(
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
            if (doc_ && editController_.setNodesAttr(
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
        auto* zSpin = makeIntSpin(-99999, 99999, node.zOrder, alphaRow);
        connect(zSpin, &QSpinBox::valueChanged, this, [this, selection](int v) {
            if (doc_ && editController_.setNodesAttr(
                           selection, "ZOrder", std::to_string(v), "Change ZOrder", "batch-z")) {
                emit propertyEdited();
            }
        });
        alphaLayout->addWidget(alphaSlider, 1);
        alphaLayout->addWidget(alphaSpin);
        alphaLayout->addWidget(new QLabel(QStringLiteral("层级Z"), alphaRow));
        alphaLayout->addWidget(zSpin);
        batchLayout->addWidget(alphaRow);

        auto* flagsRow = new QWidget(batchBox);
        auto* flagsLayout = new QHBoxLayout(flagsRow);
        flagsLayout->setContentsMargins(0, 0, 0, 0);
        flagsLayout->setSpacing(10);
        auto makeBatchCheck = [&](const QString& text, bool checked, const char* attr,
                                  const std::string& mergeKey) {
            auto* check = new QCheckBox(text, flagsRow);
            check->setChecked(checked);
            connect(check, &QCheckBox::toggled, this,
                    [this, selection, attr, mergeKey](bool value) {
                        if (doc_ && editController_.setNodesAttr(
                                       selection, attr,
                                       csdstudio::core::CsdEditorSession::formatBool(value),
                                       "Toggle " + std::string(attr), mergeKey)) {
                            emit propertyEdited();
                        }
                    });
            flagsLayout->addWidget(check);
        };
        makeBatchCheck(QStringLiteral("可见"), node.visibleForFrame, "VisibleForFrame", "batch-vis");
        makeBatchCheck(QStringLiteral("级联颜色"), node.cascadeColor, "CascadeColorEnabled",
                       "batch-cascade-color");
        makeBatchCheck(QStringLiteral("级联透明度"), node.cascadeOpacity, "CascadeOpacityEnabled",
                       "batch-cascade-opacity");
        flagsLayout->addStretch(1);
        batchLayout->addWidget(flagsRow);

        mainLayout->addWidget(batchBox);
        mainLayout->addStretch(1);
        installInputEventFilter(container);
        scrollArea_->setWidget(container);
        formContainer_ = container;
        return;
}

void InspectorPanel::buildGeneralSection(QWidget* container, QVBoxLayout* mainLayout,
                                        const csdstudio::core::SceneNode& node) {
    const std::vector<int> path = node.scenePath;
    // ==================== 1. 常规 (General) ====================
    QFormLayout* genForm = nullptr;
    auto* genBox = makeSectionBox(QStringLiteral("常规 (General)"), genForm, container);

    auto* nameEdit = new QLineEdit(QString::fromStdString(node.name), genBox);
    connect(nameEdit, &QLineEdit::editingFinished, this, [this, path, nameEdit]() {
        if (!doc_) return;
        if (editController_.setNodeAttr(path, "Name", nameEdit->text().toStdString(), "Rename Node")) {
            emit propertyEdited();
        }
    });
    genForm->addRow(QStringLiteral("名称 (Name)"), nameEdit);

    auto* tagRow = new QWidget(genBox);
    auto* tagLayout = new QHBoxLayout(tagRow);
    tagLayout->setContentsMargins(0, 0, 0, 0);
    tagLayout->setSpacing(4);
    auto* tagSpin = makeIntSpin(-999999, 9999999, node.tag, tagRow);
    connect(tagSpin, &QSpinBox::valueChanged, this, [this, path](int v) {
        if (doc_ && editController_.setNodeAttr(path, "Tag", std::to_string(v), "Change Tag", "spin-tag")) {
            emit propertyEdited();
        }
    });
    auto* zSpin = makeIntSpin(-99999, 99999, node.zOrder, tagRow);
    connect(zSpin, &QSpinBox::valueChanged, this, [this, path](int v) {
        if (doc_ && editController_.setNodeAttr(path, "ZOrder", std::to_string(v), "Change ZOrder", "spin-z")) {
            emit propertyEdited();
        }
    });
    tagLayout->addWidget(tagSpin, 1);
    tagLayout->addWidget(new QLabel(QStringLiteral("层级Z:"), tagRow));
    tagLayout->addWidget(zSpin, 1);
    genForm->addRow(QStringLiteral("逻辑标签 (Tag)"), tagRow);

    auto* actionTagSpin = makeIntSpin(-2147483647, 2147483647,
                                      static_cast<int>(std::clamp<long>(
                                          node.actionTag, -2147483647L, 2147483647L)),
                                      genBox);
    actionTagSpin->setToolTip(
        QStringLiteral("动画/动作索引 ActionTag（与 Tag 一起用于 getActionByTag）"));
    connect(actionTagSpin, &QSpinBox::valueChanged, this, [this, path](int v) {
        if (doc_ && editController_.setNodeAttr(path, "ActionTag", std::to_string(v),
                                                "Change ActionTag", "spin-action-tag")) {
            emit propertyEdited();
        }
    });
    genForm->addRow(QStringLiteral("动作标签 (ActionTag)"), actionTagSpin);

    if (!node.isSceneRoot) {
        auto* flagsRow = new QWidget(genBox);
        auto* flagsLayout = new QHBoxLayout(flagsRow);
        flagsLayout->setContentsMargins(0, 0, 0, 0);
        auto* chkVis = new QCheckBox(QStringLiteral("可见"), flagsRow);
        chkVis->setChecked(node.visibleForFrame);
        connect(chkVis, &QCheckBox::toggled, this, [this, path](bool checked) {
            if (doc_ && editController_.setNodeAttr(path, "VisibleForFrame",
                                                    csdstudio::core::CsdEditorSession::formatBool(checked),
                                                    "Toggle Visible")) {
                emit propertyEdited();
            }
        });
        auto* chkTouch = new QCheckBox(QStringLiteral("交互触摸 (Touch)"), flagsRow);
        chkTouch->setChecked(node.touchEnabled);
        connect(chkTouch, &QCheckBox::toggled, this, [this, path](bool checked) {
            if (doc_ && editController_.setNodeAttr(path, "TouchEnable",
                                                    csdstudio::core::CsdEditorSession::formatBool(checked),
                                                    "Toggle TouchEnable")) {
                emit propertyEdited();
            }
        });
        flagsLayout->addWidget(chkVis);
        flagsLayout->addWidget(chkTouch);
        flagsLayout->addStretch(1);
        genForm->addRow(QStringLiteral("状态"), flagsRow);

        auto* cascadeRow = new QWidget(genBox);
        auto* cascadeLayout = new QHBoxLayout(cascadeRow);
        cascadeLayout->setContentsMargins(0, 0, 0, 0);
        auto* chkCascadeColor = new QCheckBox(QStringLiteral("级联颜色"), cascadeRow);
        chkCascadeColor->setChecked(node.cascadeColor);
        chkCascadeColor->setToolTip(QStringLiteral("CascadeColorEnabled"));
        connect(chkCascadeColor, &QCheckBox::toggled, this, [this, path](bool checked) {
            if (doc_ && editController_.setNodeAttr(
                           path, "CascadeColorEnabled",
                           csdstudio::core::CsdEditorSession::formatBool(checked),
                           "Toggle CascadeColorEnabled")) {
                emit propertyEdited();
            }
        });
        auto* chkCascadeOpacity = new QCheckBox(QStringLiteral("级联透明度"), cascadeRow);
        chkCascadeOpacity->setChecked(node.cascadeOpacity);
        chkCascadeOpacity->setToolTip(QStringLiteral("CascadeOpacityEnabled"));
        connect(chkCascadeOpacity, &QCheckBox::toggled, this, [this, path](bool checked) {
            if (doc_ && editController_.setNodeAttr(
                           path, "CascadeOpacityEnabled",
                           csdstudio::core::CsdEditorSession::formatBool(checked),
                           "Toggle CascadeOpacityEnabled")) {
                emit propertyEdited();
            }
        });
        cascadeLayout->addWidget(chkCascadeColor);
        cascadeLayout->addWidget(chkCascadeOpacity);
        cascadeLayout->addStretch(1);
        genForm->addRow(QStringLiteral("级联"), cascadeRow);
    }

    auto* userDataEdit = new QLineEdit(QString::fromStdString(node.userData), genBox);
    userDataEdit->setPlaceholderText(QStringLiteral("自定义数据 UserData"));
    connect(userDataEdit, &QLineEdit::editingFinished, this, [this, path, userDataEdit]() {
        if (!doc_) return;
        const std::string val = userDataEdit->text().toStdString();
        bool changed = val.empty() ? editController_.removeNodeAttr(path, "UserData")
                                   : editController_.setNodeAttr(path, "UserData", val);
        if (changed) emit propertyEdited();
    });
    genForm->addRow(QStringLiteral("用户数据"), userDataEdit);

    auto* customClassEdit = new QLineEdit(QString::fromStdString(node.customClassName), genBox);
    customClassEdit->setPlaceholderText(QStringLiteral("自定义控件类名 CustomClassName（可留空）"));
    connect(customClassEdit, &QLineEdit::editingFinished, this,
            [this, path, customClassEdit]() {
                if (!doc_) return;
                const std::string value = customClassEdit->text().trimmed().toStdString();
                const bool changed = value.empty()
                                         ? editController_.removeNodeAttr(path, "CustomClassName",
                                                                          "Clear CustomClassName")
                                         : editController_.setNodeAttr(path, "CustomClassName", value,
                                                                       "Set CustomClassName");
                if (changed) emit propertyEdited();
            });
    genForm->addRow(QStringLiteral("自定义类 (CustomClass)"), customClassEdit);
    mainLayout->addWidget(genBox);

}

void InspectorPanel::buildTransformSection(QWidget* container, QVBoxLayout* mainLayout,
                                        const csdstudio::core::SceneNode& node) {
    const std::vector<int> path = node.scenePath;
    const std::string ct = node.ctype;
    // ==================== 2. 位置与尺寸 (Transform & Layout) ====================
    QFormLayout* xfForm = nullptr;
    auto* xfBox = makeSectionBox(QStringLiteral("位置与尺寸 (Transform)"), xfForm, container);

    // Built-in helper for rebuilding the Transform form after a unit toggle.
    auto rebuildTransformForm = [this]() { scheduleInspectorRebuild(); };
    // Unit selector (px / %) for a Transform row; keeps the panel mode in sync.
    auto makeUnitCombo = [](int mode, QWidget* parent) {
        auto* combo = new QComboBox(parent);
        combo->addItem(QStringLiteral("px"));
        combo->addItem(QStringLiteral("%"));
        combo->setCurrentIndex(mode == 0 ? 0 : 1);
        combo->setFixedWidth(46);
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

        auto* posRow = new QWidget(xfBox);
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
                bool ok = editController_.setNodePosition(path,
                                                          static_cast<float>(x),
                                                          static_cast<float>(y),
                                                          "insp-pos-percent");
                if (ok) {
                    // Flip the LayoutComponent percent flags on the same undo step.
                    editController_.setNodeAttr(path, "PositionPercentXEnabled", "True",
                                                "", "insp-pos-percent");
                    editController_.setNodeAttr(path, "PositionPercentYEnabled", "True",
                                                "", "insp-pos-percent");
                    editController_.setNodeAttr(path, "PositionPercentXEnable", "True",
                                                "", "insp-pos-percent");
                    editController_.setNodeAttr(path, "PositionPercentYEnable", "True",
                                                "", "insp-pos-percent");
                    emit propertyEdited();
                }
            } else {
                if (editController_.setNodePosition(path,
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

        posLayout->addWidget(new QLabel(QStringLiteral("X"), posRow));
        posLayout->addWidget(spPosX, 1);
        posLayout->addWidget(new QLabel(QStringLiteral("Y"), posRow));
        posLayout->addWidget(spPosY, 1);
        posLayout->addWidget(unitPos);
        xfForm->addRow(QStringLiteral("坐标 (Position)"), posRow);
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

        auto* szWrapper = new QWidget(xfBox);
        auto* szVLayout = new QVBoxLayout(szWrapper);
        szVLayout->setContentsMargins(0, 0, 0, 0);
        szVLayout->setSpacing(4);

        auto* szRow = new QWidget(szWrapper);
        auto* szLayout = new QHBoxLayout(szRow);
        szLayout->setContentsMargins(0, 0, 0, 0);
        szLayout->setSpacing(4);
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
                bool ok = editController_.setNodeSize(path,
                                                      static_cast<float>(w),
                                                      static_cast<float>(h),
                                                      "insp-size-percent");
                if (ok) {
                    editController_.setNodeAttr(path, "PercentWidthEnabled", "True",
                                                "", "insp-size-percent");
                    editController_.setNodeAttr(path, "PercentHeightEnabled", "True",
                                                "", "insp-size-percent");
                    editController_.setNodeAttr(path, "PercentWidthEnable", "True",
                                                "", "insp-size-percent");
                    editController_.setNodeAttr(path, "PercentHeightEnable", "True",
                                                "", "insp-size-percent");
                    emit propertyEdited();
                }
            } else {
                if (editController_.setNodeSize(path,
                                                static_cast<float>(w),
                                                static_cast<float>(h),
                                                "insp-size")) {
                    emit propertyEdited();
                }
            }
        };
        connect(spW, &QDoubleSpinBox::valueChanged, this, [applySz](double) { applySz(); });
        connect(spH, &QDoubleSpinBox::valueChanged, this, [applySz](double) { applySz(); });

        auto* unitSz = makeUnitCombo(isReadOnlySize ? 0 : sizeUnitMode_, szRow);
        connect(unitSz, qOverload<int>(&QComboBox::currentIndexChanged), this,
                [this, rebuildTransformForm](int idx) {
                    sizeUnitMode_ = idx == 0 ? 0 : 1;
                    rebuildTransformForm();
                });

        if (isReadOnlySize) {
            spW->setEnabled(false);
            spH->setEnabled(false);
            unitSz->setEnabled(false);
            const QString tip = isSprite
                                    ? QStringLiteral("Sprite 尺寸自动与当前贴图原始尺寸保持一致")
                                    : QStringLiteral("该控件尺寸由字体与文本内容自动计算");
            spW->setToolTip(tip);
            spH->setToolTip(tip);
        }

        szLayout->addWidget(new QLabel(QStringLiteral("W"), szRow));
        szLayout->addWidget(spW, 1);
        szLayout->addWidget(new QLabel(QStringLiteral("H"), szRow));
        szLayout->addWidget(spH, 1);
        szLayout->addWidget(unitSz);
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
                    if (editController_.setNodeSize(path, targetW, targetH, "insp-reset-size")) {
                        emit propertyEdited();
                        scheduleInspectorRebuild();
                    }
                });
            }
            resetLayout->addWidget(btnResetSize);
            resetLayout->addStretch(1);
            szVLayout->addWidget(resetRow);
        }

        xfForm->addRow(QStringLiteral("尺寸 (Size)"), szWrapper);
    }

    if (!node.isSceneRoot) {
        // AnchorPoint X / Y
        auto* ancRow = new QWidget(xfBox);
        auto* ancLayout = new QHBoxLayout(ancRow);
        ancLayout->setContentsMargins(0, 0, 0, 0);
        ancLayout->setSpacing(4);
        auto* spAx = makeFloatSpin(-5.0, 5.0, 0.05, 4, node.anchorPoint.x, ancRow);
        auto* spAy = makeFloatSpin(-5.0, 5.0, 0.05, 4, node.anchorPoint.y, ancRow);
        auto applyAnc = [this, path, spAx, spAy]() {
            if (doc_ && editController_.setNodeAnchor(path,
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
        xfForm->addRow(QStringLiteral("锚点 (Anchor)"), ancRow);

        // 锚点九宫格预设：三行三列对应「上中下 × 左中右」。
        // CSD 坐标系 Y 轴向上，因此 y=1 为节点顶部（视觉上方），y=0 为底部。
        auto* ancGridRow = new QWidget(xfBox);
        auto* ancGridLayout = new QVBoxLayout(ancGridRow);
        ancGridLayout->setContentsMargins(0, 0, 0, 0);
        ancGridLayout->setSpacing(2);
        auto* ancGrid = new QGridLayout;
        ancGrid->setContentsMargins(0, 0, 0, 0);
        ancGrid->setSpacing(2);
        const double kPresets[3][3][2] = {{{0.0, 1.0}, {0.5, 1.0}, {1.0, 1.0}},
                                           {{0.0, 0.5}, {0.5, 0.5}, {1.0, 0.5}},
                                           {{0.0, 0.0}, {0.5, 0.0}, {1.0, 0.0}}};
        for (int row = 0; row < 3; ++row) {
            for (int col = 0; col < 3; ++col) {
                const double ax = kPresets[row][col][0];
                const double ay = kPresets[row][col][1];
                const QString tip = QString::fromUtf8(
                    row == 0 ? "上" : (row == 1 ? "中" : "下"));
                const QString side = QString::fromUtf8(
                    col == 0 ? "左" : (col == 1 ? "中" : "右"));
                auto* btn = new QPushButton(QStringLiteral("·"), ancGridRow);
                btn->setFixedSize(22, 20);
                btn->setToolTip(QStringLiteral("锚点 %1%2").arg(side, tip));
                btn->setProperty("anchorRow", row);
                btn->setProperty("anchorCol", col);
                const bool isCenter = (row == 1 && col == 1);
                const bool isCurrent =
                    std::fabs(node.anchorPoint.x - ax) < 1e-4 &&
                    std::fabs(node.anchorPoint.y - ay) < 1e-4;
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
        // 九宫各角（点到固定坐标位置）也允许输入任意值：仅作预设，不限制 X/Y 两根 Spin。
        xfForm->addRow(QStringLiteral("锚点预设"), ancGridRow);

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
            if (doc_ && editController_.setNodeScale(path,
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
        xfForm->addRow(QStringLiteral("缩放 (Scale)"), scRow);

        // Rotation (synchronized RotationSkewX == RotationSkewY to prevent native assertion!)
        auto* rotRow = new QWidget(xfBox);
        auto* rotLayout = new QHBoxLayout(rotRow);
        rotLayout->setContentsMargins(0, 0, 0, 0);
        rotLayout->setSpacing(6);
        auto* spRot = makeFloatSpin(-3600.0, 3600.0, 1.0, 2, node.rotationSkew.x, rotRow);
        spRot->setToolTip(QStringLiteral(
            "同时写入 RotationSkewX / RotationSkewY（常规 2D 旋转）；需要分别设置倾斜请用下方 Skew X/Y"));
        rotLayout->addWidget(spRot, 1);

        // FlipX / FlipY kept on their own row so rotation is not crowded next to checkboxes.
        auto* flipRow = new QWidget(xfBox);
        auto* flipLayout = new QHBoxLayout(flipRow);
        flipLayout->setContentsMargins(0, 0, 0, 0);
        flipLayout->setSpacing(10);
        auto* chkFx = new QCheckBox(QStringLiteral("水平翻转"), flipRow);
        chkFx->setChecked(node.flipX);
        connect(chkFx, &QCheckBox::toggled, this, [this, path](bool c) {
            if (doc_ && editController_.setNodeAttr(path, "FlipX", csdstudio::core::CsdEditorSession::formatBool(c))) {
                emit propertyEdited();
            }
        });
        auto* chkFy = new QCheckBox(QStringLiteral("垂直翻转"), flipRow);
        chkFy->setChecked(node.flipY);
        connect(chkFy, &QCheckBox::toggled, this, [this, path](bool c) {
            if (doc_ && editController_.setNodeAttr(path, "FlipY", csdstudio::core::CsdEditorSession::formatBool(c))) {
                emit propertyEdited();
            }
        });
        flipLayout->addWidget(chkFx);
        flipLayout->addWidget(chkFy);
        flipLayout->addStretch(1);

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
            skewLabel->setText(mismatch ? QStringLiteral("倾斜 (Skew) ⚠")
                                        : QStringLiteral("倾斜 (Skew)"));
            skewLabel->setToolTip(
                mismatch
                    ? QStringLiteral("RotationSkewX 与 RotationSkewY 不一致：native 下 "
                                     "CCNode::getRotation() 可能断言，建议把 X/Y 调整为一致")
                    : QStringLiteral("对应 CSD 的 RotationSkewX / RotationSkewY"));
        };
        updateSkewIndicator();

        auto applySkew = [this, path, spSkewX, spSkewY, updateSkewIndicator]() {
            if (doc_ && editController_.setNodeRotationSkew(path,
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
                    if (doc_ && editController_.setNodeRotationSkew(path, f, f, "insp-rot")) {
                        emit propertyEdited();
                    }
                    updateSkewIndicator();
                });

        xfForm->addRow(QStringLiteral("旋转 (Rotation)"), rotRow);
        xfForm->addRow(QStringLiteral("翻转 (Flip)"), flipRow);
        xfForm->addRow(skewLabel, skewRow);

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
            if (doc_ && editController_.setNodeMargin(path, "LeftMargin", static_cast<float>(v), "insp-ml")) emit propertyEdited();
        });
        connect(spMR, &QDoubleSpinBox::valueChanged, this, [this, path](double v) {
            if (doc_ && editController_.setNodeMargin(path, "RightMargin", static_cast<float>(v), "insp-mr")) emit propertyEdited();
        });
        connect(spMT, &QDoubleSpinBox::valueChanged, this, [this, path](double v) {
            if (doc_ && editController_.setNodeMargin(path, "TopMargin", static_cast<float>(v), "insp-mt")) emit propertyEdited();
        });
        connect(spMB, &QDoubleSpinBox::valueChanged, this, [this, path](double v) {
            if (doc_ && editController_.setNodeMargin(path, "BottomMargin", static_cast<float>(v), "insp-mb")) emit propertyEdited();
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

        auto* edgeH = new QComboBox(adaptRow);
        edgeH->addItems({QStringLiteral("不贴边"), QStringLiteral("LeftEdge"),
                         QStringLiteral("RightEdge"), QStringLiteral("BothEdge")});
        edgeH->setToolTip(QStringLiteral("HorizontalEdge：横向贴边方式"));
        const auto selectEdge = [](QComboBox* combo, const std::string& value) {
            const QString text = QString::fromStdString(value);
            const int idx = text.isEmpty() ? 0 : combo->findText(text);
            combo->setCurrentIndex(idx >= 0 ? idx : 0);
        };
        selectEdge(edgeH, node.horizontalEdge);

        auto* edgeV = new QComboBox(adaptRow);
        edgeV->addItems({QStringLiteral("不贴边"), QStringLiteral("BottomEdge"),
                         QStringLiteral("TopEdge"), QStringLiteral("BothEdge")});
        edgeV->setToolTip(QStringLiteral("VerticalEdge：纵向贴边方式"));
        selectEdge(edgeV, node.verticalEdge);

        connect(chkStretchW, &QCheckBox::toggled, this, [this, path](bool on) {
            if (!doc_) return;
            const bool changed = on
                ? editController_.setNodeAttr(path, "StretchWidthEnable",
                      csdstudio::core::CsdEditorSession::formatBool(true), "", "insp-stretch-w")
                : editController_.removeNodeAttr(path, "StretchWidthEnable");
            if (changed) emit propertyEdited();
        });
        connect(chkStretchH, &QCheckBox::toggled, this, [this, path](bool on) {
            if (!doc_) return;
            const bool changed = on
                ? editController_.setNodeAttr(path, "StretchHeightEnable",
                      csdstudio::core::CsdEditorSession::formatBool(true), "", "insp-stretch-h")
                : editController_.removeNodeAttr(path, "StretchHeightEnable");
            if (changed) emit propertyEdited();
        });
        connect(edgeH, qOverload<int>(&QComboBox::currentIndexChanged), this,
                [this, path, edgeH](int) {
                    const QString text = edgeH->currentIndex() == 0 ? QString() : edgeH->currentText();
                    if (!doc_) return;
                    const bool changed = text.isEmpty()
                        ? editController_.removeNodeAttr(path, "HorizontalEdge")
                        : editController_.setNodeAttr(path, "HorizontalEdge",
                              text.toStdString(), "", "insp-edge-h");
                    if (changed) emit propertyEdited();
                });
        connect(edgeV, qOverload<int>(&QComboBox::currentIndexChanged), this,
                [this, path, edgeV](int) {
                    const QString text = edgeV->currentIndex() == 0 ? QString() : edgeV->currentText();
                    if (!doc_) return;
                    const bool changed = text.isEmpty()
                        ? editController_.removeNodeAttr(path, "VerticalEdge")
                        : editController_.setNodeAttr(path, "VerticalEdge",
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
    mainLayout->addWidget(xfBox);

}

void InspectorPanel::buildColorSection(QWidget* container, QVBoxLayout* mainLayout,
                                        const csdstudio::core::SceneNode& node) {
    const std::vector<int> path = node.scenePath;
    const std::string ct = node.ctype;
    // ==================== 3. 颜色与不透明度 (Color & Opacity) ====================
    if (!node.isSceneRoot) {
        QFormLayout* colForm = nullptr;
        auto* colBox = makeSectionBox(QStringLiteral("颜色与透明度 (Appearance)"), colForm, container);

        auto* opRow = new QWidget(colBox);
        auto* opLayout = new QHBoxLayout(opRow);
        opLayout->setContentsMargins(0, 0, 0, 0);
        opLayout->setSpacing(6);

        auto* opacitySlider = makeOpacitySlider(node.alpha, opRow);
        opacitySlider->setObjectName(QStringLiteral("slider_opacity"));
        auto* spAlpha = makeIntSpin(0, 255, node.alpha, opRow);
        spAlpha->setObjectName(QStringLiteral("spin_opacity"));
        spAlpha->setFixedWidth(58);
        auto applyAlpha = [this, path](int a) {
            if (doc_ && editController_.setNodeAttr(path, "Alpha", std::to_string(a), "Change Alpha", "insp-alpha")) {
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
        colForm->addRow(QStringLiteral("不透明度 (Opacity)"), opRow);

        auto* colorEdit = new ColorEditWidget(node.color, colBox);
        colorEdit->colorCommitted = [this, path](const csdstudio::core::ColorRGBA& next) {
            if (doc_ && editController_.setNodeColor(path, "CColor", next, true)) {
                emit propertyEdited();
                scheduleInspectorRebuild();
            }
        };
        colForm->addRow(QStringLiteral("颜色 (Color)"), colorEdit);
        mainLayout->addWidget(colBox);
    }


}

void InspectorPanel::buildScale9Section(QWidget* container, QVBoxLayout* mainLayout,
                                        const csdstudio::core::SceneNode& node) {
    const std::vector<int> path = node.scenePath;
    const std::string ct = node.ctype;
    // ==================== 4. 九宫格 (Scale9) ====================
    const bool supportsScale9 = (ct == "ImageViewObjectData" || ct == "ButtonObjectData" ||
                                 ct == "PanelObjectData" || ct == "ScrollViewObjectData" ||
                                 ct == "ListViewObjectData" || ct == "PageViewObjectData");
    if (supportsScale9) {
        QFormLayout* s9Form = nullptr;
        auto* s9Box = makeSectionBox(QStringLiteral("九宫格 (Scale9)"), s9Form, container);
        auto* chkS9 = new QCheckBox(QStringLiteral("启用九宫格拉伸 (Scale9Enable)"), s9Box);
        chkS9->setChecked(node.scale9Enabled);
        connect(chkS9, &QCheckBox::toggled, this, [this, path](bool c) {
            if (doc_ && editController_.setNodeAttr(path, "Scale9Enable", csdstudio::core::CsdEditorSession::formatBool(c))) {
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
                    editController_.setNodeAttr(path, "LeftEage", std::to_string(v), "", "s9-l");
                    editController_.setNodeAttr(path, "Scale9OriginX", std::to_string(v), "", "s9-l");
                    emit propertyEdited();
                }
            });
            connect(spR, &QSpinBox::valueChanged, this, [this, path](int v) {
                if (doc_ && editController_.setNodeAttr(path, "RightEage", std::to_string(v), "", "s9-r")) emit propertyEdited();
            });
            connect(spT, &QSpinBox::valueChanged, this, [this, path](int v) {
                if (doc_) {
                    editController_.setNodeAttr(path, "TopEage", std::to_string(v), "", "s9-t");
                    editController_.setNodeAttr(path, "Scale9OriginY", std::to_string(v), "", "s9-t");
                    emit propertyEdited();
                }
            });
            connect(spB, &QSpinBox::valueChanged, this, [this, path](int v) {
                if (doc_ && editController_.setNodeAttr(path, "BottomEage", std::to_string(v), "", "s9-b")) emit propertyEdited();
            });
            eh->addWidget(spL, 1);
            eh->addWidget(spR, 1);
            eh->addWidget(spT, 1);
            eh->addWidget(spB, 1);
            s9Form->addRow(QStringLiteral("边距 L/R/T/B"), edgeRow);
        }
        mainLayout->addWidget(s9Box);
    }

}

void InspectorPanel::buildWidgetSpecificSection(QWidget* container, QVBoxLayout* mainLayout,
                                        const csdstudio::core::SceneNode& node) {
    const std::vector<int> path = node.scenePath;
    const std::string ct = node.ctype;
    // ==================== 5. 控件专属特性 (Widget Specific) ====================
    if (csdstudio::core::isSpineNode(node)) {
        buildSpineSection(container, mainLayout, node);
    } else if (ct == "SpriteObjectData" || ct == "ImageViewObjectData") {
        buildSpriteSection(container, mainLayout, node);
    } else if (ct == "ButtonObjectData") {
        buildButtonSection(container, mainLayout, node);
    } else if (ct == "TextObjectData") {
        buildTextSection(container, mainLayout, node);
    } else if (ct == "TextBMFontObjectData") {
        buildTextBMFontSection(container, mainLayout, node);
    } else if (ct == "TextFieldObjectData") {
        buildTextFieldSection(container, mainLayout, node);
    } else if (ct == "LoadingBarObjectData") {
        buildLoadingBarSection(container, mainLayout, node);
    } else if (ct == "CheckBoxObjectData") {
        buildCheckBoxSection(container, mainLayout, node);
    } else if (ct == "SliderObjectData") {
        buildSliderSection(container, mainLayout, node);
    } else if (ct == "PanelObjectData" || ct == "ScrollViewObjectData" || ct == "ListViewObjectData" || ct == "PageViewObjectData") {
        buildContainerWidgetSection(container, mainLayout, node);
    } else if (ct == "ProjectNodeObjectData") {
        buildProjectNodeSection(container, mainLayout, node);
    } else if (ct == "ParticleObjectData") {
        buildParticleSection(container, mainLayout, node);
    } else if (ct == "TextAtlasObjectData") {
        buildTextAtlasSection(container, mainLayout, node);
    }

}

} // namespace csdstudio::app
