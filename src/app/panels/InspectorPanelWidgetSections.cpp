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
#include "core/scene/NodePropertySchema.h"
#include "renderer/AssetCache.h"
#include "renderer/SpineSystem.h"

namespace csdstudio::app {

using namespace inspector;

namespace {
const QString kImgFilter = QStringLiteral("Images (*.png *.jpg *.jpeg)");
const QString kFontFilter = QStringLiteral("Fonts (*.ttf *.otf)");

// Display label for an alignment token from core::schema::text. The encoded
// value comes from the schema table; only the localized label lives here.
QString alignmentLabel(bool horizontal, const char* token) {
    const QLatin1String t(token);
    if (t == QLatin1String("left")) return QStringLiteral("左对齐");
    if (t == QLatin1String("right")) return QStringLiteral("右对齐");
    if (t == QLatin1String("top")) return QStringLiteral("顶对齐");
    if (t == QLatin1String("bottom")) return QStringLiteral("底对齐");
    return horizontal ? QStringLiteral("水平居中") : QStringLiteral("垂直居中");
}
} // namespace

// Resource picker row: text field + drag&drop + browse + optional atlas picker/clear.
void InspectorPanel::addResourcePickerRow(QFormLayout* form, const std::vector<int>& path,
                                         const QString& label,
                                         const std::string& xmlTag,
                                         const csdstudio::core::ResourceSpec& spec,
                                         const QString& fileFilter,
                                         QWidget* parent,
                                         bool allowAtlasPicker,
                                         bool allowClear) {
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
        const bool changed = editController_.setNodeResource(path, xmlTag, next);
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
        const bool changed = editController_.setNodeResource(path, xmlTag, next);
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
            const bool changed = editController_.setNodeResource(path, xmlTag, next);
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
                    const bool changed = editController_.setNodeResource(path, xmlTag, next);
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
            if (editController_.setNodeResource(path, xmlTag, empty)) {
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
        // 图集帧的 Path 是子图名，资源栏里对应的是 plist；普通图片则定位图片本身。
        const bool atlasResource = !spec.plist.empty();
        const std::string relative = atlasResource ? spec.plist : spec.path;
        QString locatePath;
        if (!relative.empty()) {
            const auto resolved = paths_.resolveAsset(relative);
            if (!resolved.empty()) locatePath = pathToQString(resolved);
        }
        QString tip = QStringLiteral("%1 × %2")
                          .arg(previewImage.width())
                          .arg(previewImage.height());
        if (!locatePath.isEmpty()) {
            thumb->setProperty("locatePath", locatePath);
            thumb->setCursor(Qt::PointingHandCursor);
            thumb->installEventFilter(this);
            tip += QStringLiteral("\n点击定位到资源");
        }
        thumb->setToolTip(tip);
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
}

void InspectorPanel::addDisplayStateRow(QFormLayout* form, const std::vector<int>& path,
                                   QWidget* parent, bool displayState) {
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
        if (editController_.setNodeAttr(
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

}

// BlendFunc Src/Dst combos with presets (Spine, Particle).
void InspectorPanel::addBlendFuncRows(QFormLayout* form, const std::vector<int>& path,
                                 QWidget* parent, int blendSrc, int blendDst) {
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
                if (editController_.setNodeChildAttr(
                        path, "BlendFunc", "Src", std::to_string(value),
                        "Change BlendFunc Src", "blend-src")) {
                    emit propertyEdited();
                }
            });
    connect(blendDstCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this, path, blendDstCombo](int) {
                if (!doc_) return;
                const int value = blendDstCombo->currentData().toInt();
                if (editController_.setNodeChildAttr(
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
        const bool ok1 = editController_.setNodeChildAttr(
            path, "BlendFunc", "Src", std::to_string(src), "Change BlendFunc", "blend-preset");
        const bool ok2 = editController_.setNodeChildAttr(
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

}

void InspectorPanel::buildSpineSection(QWidget* container, QVBoxLayout* mainLayout,
                                        const csdstudio::core::SceneNode& node) {
    const std::vector<int> path = node.scenePath;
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
            const bool changed = editController_.setNodeResource(path, "FileData", next);
            // Adopt the skeleton size only for a real path change; focus-out on an
            // unchanged field must not reset a deliberately scaled node.
            bool resized = false;
            if (!relPath.isEmpty() && relPath != originalPath && assetCache_) {
                if (const auto* loaded = assetCache_->getSpineSkeleton(next.path)) {
                    if (loaded->width > 1.0 && loaded->height > 1.0) {
                        editController_.setNodeSize(path, static_cast<float>(loaded->width),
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
                            editController_.setNodeAttr(path, "SpineAnimation",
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
                            editController_.setNodeAttr(path, "SpineSkin", name.toStdString(),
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
                if (doc_ && editController_.setNodeAttr(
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
                                if (!editController_.setAnimationEventFrames(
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
}

void InspectorPanel::buildSpriteSection(QWidget* container, QVBoxLayout* mainLayout,
                                        const csdstudio::core::SceneNode& node) {
    const std::vector<int> path = node.scenePath;
    const std::string ct = node.ctype;
        const bool isSprite = (ct == "SpriteObjectData");
        QFormLayout* spForm = nullptr;
        // 只展示当前控件自己的属性；Sprite / ImageView 各自成组，不再合并成
        // 一个 "(Sprite / ImageView)" 分组把另一类型的设置混进来。
        auto* spBox = makeSectionBox(QStringLiteral("特性"), spForm, container);
        addResourcePickerRow(spForm, path, QStringLiteral("图片资源"), "FileData", node.fileData, kImgFilter, spBox, true);
        if (!node.fileData.plist.empty()) {
            auto* plistLbl = new QLabel(QString::fromStdString(node.fileData.plist), spBox);
            plistLbl->setStyleSheet(QStringLiteral("color: #8b919d; font-size: 11px;"));
            spForm->addRow(QStringLiteral("所属图集"), plistLbl);
        }
        // 混合模式是 Sprite 专属（ImageView 没有 BlendFunc）：Src / Dst 是两个独立的
        // GL 枚举（与引擎同一套参数）。写入 CSD 后视口会立即按所选因子做近似合成，
        // 导出 CSB 后由 cocos2d-x 精确执行。
        if (isSprite) {
            addBlendFuncRows(spForm, path, spBox, node.blendSrc, node.blendDst);
        }
        mainLayout->addWidget(spBox);
}

void InspectorPanel::buildButtonSection(QWidget* container, QVBoxLayout* mainLayout,
                                        const csdstudio::core::SceneNode& node) {
    const std::vector<int> path = node.scenePath;
        QFormLayout* btnForm = nullptr;
        auto* btnBox = makeSectionBox(QStringLiteral("特性"), btnForm, container);
        addResourcePickerRow(btnForm, path, QStringLiteral("正常态图片"), "NormalFileData", node.normalFileData, kImgFilter, btnBox, true);
        addResourcePickerRow(btnForm, path, QStringLiteral("按下态图片"), "PressedFileData", node.pressedFileData, kImgFilter, btnBox, true);
        addResourcePickerRow(btnForm, path, QStringLiteral("禁用态图片"), "DisabledFileData", node.disabledFileData, kImgFilter, btnBox, true);
        addDisplayStateRow(btnForm, path, btnBox, node.displayState);

        auto* txtEdit = new QLineEdit(QString::fromStdString(node.buttonText), btnBox);
        connect(txtEdit, &QLineEdit::editingFinished, this, [this, path, txtEdit]() {
            if (doc_ && editController_.setNodeAttr(path, "ButtonText", txtEdit->text().toStdString())) emit propertyEdited();
        });
        btnForm->addRow(QStringLiteral("按钮文字"), txtEdit);

        auto* fsRow = new QWidget(btnBox);
        auto* fsh = new QHBoxLayout(fsRow);
        fsh->setContentsMargins(0, 0, 0, 0);
        auto* spFs = makeIntSpin(4, 200, node.fontSize, fsRow);
        connect(spFs, &QSpinBox::valueChanged, this, [this, path](int v) {
            if (doc_ && editController_.setNodeAttr(path, core::schema::text::kFontSize, std::to_string(v), "", "btn-fs")) emit propertyEdited();
        });
        auto* txtColorEdit = new ColorEditWidget(node.textColor, fsRow);
        txtColorEdit->colorCommitted = [this, path](const csdstudio::core::ColorRGBA& next) {
            if (doc_ && editController_.setNodeColor(path, "TextColor", next, false)) {
                emit propertyEdited();
                scheduleInspectorRebuild();
            }
        };
        fsh->addWidget(txtColorEdit, 1);
        fsh->addWidget(spFs, 1);
        btnForm->addRow(QStringLiteral("字体风格"), fsRow);
        addResourcePickerRow(btnForm, path, QStringLiteral("导入字体"), "FontResource", node.fontResource, kFontFilter, btnBox, false, true);
        mainLayout->addWidget(btnBox);
}

void InspectorPanel::buildTextSection(QWidget* container, QVBoxLayout* mainLayout,
                                        const csdstudio::core::SceneNode& node) {
    const std::vector<int> path = node.scenePath;
        QFormLayout* txForm = nullptr;
        auto* txBox = makeSectionBox(QStringLiteral("特性"), txForm, container);

        auto* textEdit = new QPlainTextEdit(QString::fromStdString(node.labelText), txBox);
        textEdit->setFixedHeight(58);
        connect(textEdit, &QPlainTextEdit::textChanged, this, [this, path, textEdit]() {
            if (doc_ && editController_.setNodeAttr(path, core::schema::text::kLabelText, textEdit->toPlainText().toStdString(), "Edit LabelText", "txt-body")) {
                emit propertyEdited();
            }
        });

        auto* spFs = makeIntSpin(4, 250, node.fontSize, txBox);
        connect(spFs, &QSpinBox::valueChanged, this, [this, path](int v) {
            if (doc_ && editController_.setNodeAttr(path, core::schema::text::kFontSize, std::to_string(v), "", "txt-fs")) emit propertyEdited();
        });

        auto* cbH = new QComboBox(txBox);
        for (const auto& choice : core::schema::text::horizontalAlignments()) {
            cbH->addItem(alignmentLabel(true, choice.token),
                         QString::fromLatin1(choice.encoded));
        }
        cbH->setCurrentIndex(std::max(0, cbH->findData(QString::fromStdString(node.hAlign))));
        connect(cbH, &QComboBox::currentIndexChanged, this, [this, path, cbH](int) {
            if (doc_ && editController_.setNodeAttr(path, core::schema::text::kHorizontalAlign, cbH->currentData().toString().toStdString())) {
                emit propertyEdited();
            }
        });

        auto* cbV = new QComboBox(txBox);
        for (const auto& choice : core::schema::text::verticalAlignments()) {
            cbV->addItem(alignmentLabel(false, choice.token),
                         QString::fromLatin1(choice.encoded));
        }
        cbV->setCurrentIndex(std::max(0, cbV->findData(QString::fromStdString(node.vAlign))));
        connect(cbV, &QComboBox::currentIndexChanged, this, [this, path, cbV](int) {
            if (doc_ && editController_.setNodeAttr(path, core::schema::text::kVerticalAlign, cbV->currentData().toString().toStdString())) {
                emit propertyEdited();
            }
        });
        auto* chkCustomSz = new QCheckBox(QStringLiteral("自定义尺寸"), txBox);
        chkCustomSz->setChecked(node.isCustomSize);
        chkCustomSz->setToolTip(QStringLiteral("IsCustomSize：按尺寸换行"));
        connect(chkCustomSz, &QCheckBox::toggled, this, [this, path](bool c) {
            if (doc_ && editController_.setNodeAttr(path, core::schema::text::kCustomSize, csdstudio::core::CsdEditorSession::formatBool(c))) emit propertyEdited();
        });

        // Outline & Shadow
        auto* outRow = new QWidget(txBox);
        auto* oh = new QHBoxLayout(outRow);
        oh->setContentsMargins(0, 0, 0, 0);
        auto* chkOut = new QCheckBox(QStringLiteral("描边"), outRow);
        chkOut->setChecked(node.outlineEnabled);
        connect(chkOut, &QCheckBox::toggled, this, [this, path](bool c) {
            if (doc_ && editController_.setNodeAttr(path, core::schema::text::kOutlineEnabled, csdstudio::core::CsdEditorSession::formatBool(c))) {
                emit propertyEdited();
            }
        });
        auto* spOutSz = makeIntSpin(1, 32, node.outlineSize, outRow);
        connect(spOutSz, &QSpinBox::valueChanged, this, [this, path](int v) {
            if (doc_ && editController_.setNodeAttr(path, core::schema::text::kOutlineSize, std::to_string(v), "", "out-sz")) emit propertyEdited();
        });
        auto* outColorEdit = new ColorEditWidget(node.outlineColor, outRow);
        outColorEdit->colorCommitted = [this, path](const csdstudio::core::ColorRGBA& next) {
            if (doc_ && editController_.setNodeColor(path, core::schema::text::kOutlineColor, next, false)) {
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
            if (doc_ && editController_.setNodeAttr(path, core::schema::text::kShadowEnabled, csdstudio::core::CsdEditorSession::formatBool(c))) emit propertyEdited();
        });
        auto* shadowColorEdit = new ColorEditWidget(node.shadowColor, shRow);
        shadowColorEdit->colorCommitted = [this, path](const csdstudio::core::ColorRGBA& next) {
            if (doc_ && editController_.setNodeColor(path, core::schema::text::kShadowColor, next, false)) {
                emit propertyEdited();
                scheduleInspectorRebuild();
            }
        };
        auto* spShX = makeFloatSpin(-999.0, 999.0, 0.5, 1, node.shadowOffset.x, shRow);
        auto* spShY = makeFloatSpin(-999.0, 999.0, 0.5, 1, node.shadowOffset.y, shRow);
        spShX->setToolTip(QStringLiteral("ShadowOffsetX"));
        spShY->setToolTip(QStringLiteral("ShadowOffsetY"));
        connect(spShX, &QDoubleSpinBox::valueChanged, this, [this, path](double v) {
            if (doc_ && editController_.setNodeAttr(path, core::schema::text::kShadowOffsetX,
                                                    QString::number(v, 'f', 2).toStdString(),
                                                    "Change ShadowOffsetX", "sh-x")) {
                emit propertyEdited();
            }
        });
        connect(spShY, &QDoubleSpinBox::valueChanged, this, [this, path](double v) {
            if (doc_ && editController_.setNodeAttr(path, core::schema::text::kShadowOffsetY,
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
        addColorRow(txForm, QStringLiteral("字体颜色"), node);
        txForm->addRow(QStringLiteral("字号"), spFs);
        addResourcePickerRow(txForm, path, QStringLiteral("导入字体"), "FontResource", node.fontResource, kFontFilter, txBox, false, true);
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
            if (doc_ && editController_.setNodeAttr(
                           path, core::schema::text::kShadowOffsetX,
                           csdstudio::core::CsdEditorSession::formatFloat4(static_cast<float>(v)),
                           "Change ShadowOffsetX", "shadow-off-x")) {
                emit propertyEdited();
            }
        });
        connect(spShOffY, &QDoubleSpinBox::valueChanged, this, [this, path](double v) {
            if (doc_ && editController_.setNodeAttr(
                           path, core::schema::text::kShadowOffsetY,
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
}

void InspectorPanel::buildTextBMFontSection(QWidget* container, QVBoxLayout* mainLayout,
                                        const csdstudio::core::SceneNode& node) {
    const std::vector<int> path = node.scenePath;
        QFormLayout* bmForm = nullptr;
        auto* bmBox = makeSectionBox(QStringLiteral("特性"), bmForm, container);
        auto* txtEdit = new QLineEdit(QString::fromStdString(node.labelText), bmBox);
        connect(txtEdit, &QLineEdit::editingFinished, this, [this, path, txtEdit]() {
            if (doc_ && editController_.setNodeAttr(path, core::schema::text::kLabelText, txtEdit->text().toStdString())) emit propertyEdited();
        });
        addResourcePickerRow(bmForm, path, QStringLiteral("字体资源"), "LabelBMFontFile_CNB",
                             node.bmFontFileData, QStringLiteral("BMFont (*.fnt)"), bmBox);
        bmForm->addRow(QStringLiteral("文本"), txtEdit);
        mainLayout->addWidget(bmBox);
}

void InspectorPanel::buildTextFieldSection(QWidget* container, QVBoxLayout* mainLayout,
                                        const csdstudio::core::SceneNode& node) {
    const std::vector<int> path = node.scenePath;
        QFormLayout* tfForm = nullptr;
        auto* tfBox = makeSectionBox(QStringLiteral("特性"), tfForm, container);
        auto* phEdit = new QLineEdit(QString::fromStdString(node.placeHolderText), tfBox);
        connect(phEdit, &QLineEdit::editingFinished, this, [this, path, phEdit]() {
            if (doc_ && editController_.setNodeAttr(path, "PlaceHolderText", phEdit->text().toStdString())) emit propertyEdited();
        });
        tfForm->addRow(QStringLiteral("占位文本"), phEdit);
        auto* txtEdit = new QLineEdit(QString::fromStdString(node.labelText), tfBox);
        connect(txtEdit, &QLineEdit::editingFinished, this, [this, path, txtEdit]() {
            if (doc_ && editController_.setNodeAttr(path, core::schema::text::kLabelText, txtEdit->text().toStdString())) emit propertyEdited();
        });
        tfForm->addRow(QStringLiteral("文本"), txtEdit);
        auto* spFs = makeIntSpin(4, 200, node.fontSize, tfBox);
        connect(spFs, &QSpinBox::valueChanged, this, [this, path](int v) {
            if (doc_ && editController_.setNodeAttr(path, core::schema::text::kFontSize, std::to_string(v), "", "tf-fs")) emit propertyEdited();
        });
        addColorRow(tfForm, QStringLiteral("字体颜色"), node);
        tfForm->addRow(QStringLiteral("字号"), spFs);
        addResourcePickerRow(tfForm, path, QStringLiteral("导入字体"), "FontResource", node.fontResource, kFontFilter, tfBox, false, true);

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
            if (doc_ && editController_.setNodeAttr(
                           path, "PasswordEnable",
                           csdstudio::core::CsdEditorSession::formatBool(checked),
                           "Toggle PasswordEnable")) {
                emit propertyEdited();
            }
        });
        connect(pwdCharEdit, &QLineEdit::editingFinished, this, [this, path, pwdCharEdit]() {
            const std::string mask = pwdCharEdit->text().isEmpty() ? "*" : pwdCharEdit->text().toStdString();
            if (doc_ && editController_.setNodeAttr(path, "PasswordStyleText", mask, "Change PasswordStyleText")) {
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
            if (doc_ && editController_.setNodeAttr(
                           path, "MaxLengthEnable",
                           csdstudio::core::CsdEditorSession::formatBool(checked),
                           "Toggle MaxLengthEnable")) {
                emit propertyEdited();
            }
        });
        connect(spMaxLen, &QSpinBox::valueChanged, this, [this, path](int v) {
            if (doc_ && editController_.setNodeAttr(path, "MaxLengthText", std::to_string(v),
                                                    "Change MaxLengthText", "tf-maxlen")) {
                emit propertyEdited();
            }
        });
        lenH->addWidget(chkLen);
        lenH->addWidget(spMaxLen, 1);
        tfForm->addRow(QStringLiteral("长度限制"), lenRow);

        mainLayout->addWidget(tfBox);
}

void InspectorPanel::buildLoadingBarSection(QWidget* container, QVBoxLayout* mainLayout,
                                        const csdstudio::core::SceneNode& node) {
    const std::vector<int> path = node.scenePath;
        QFormLayout* lbForm = nullptr;
        auto* lbBox = makeSectionBox(QStringLiteral("特性"), lbForm, container);
        addResourcePickerRow(lbForm, path, QStringLiteral("背景样式"), "ImageFileData", node.imageFileData, kImgFilter, lbBox, true);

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
            if (doc_ && editController_.setNodeAttr(path, "ProgressInfo", std::to_string(v), "", "lb-prog")) {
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
            if (doc_ && editController_.setNodeAttr(
                           path, "ProgressType",
                           cbProgDir->currentData().toString().toStdString(),
                           "Change ProgressType")) {
                emit propertyEdited();
            }
        });
        lbForm->addRow(QStringLiteral("类型"), cbProgDir);

        mainLayout->addWidget(lbBox);
}

void InspectorPanel::buildCheckBoxSection(QWidget* container, QVBoxLayout* mainLayout,
                                        const csdstudio::core::SceneNode& node) {
    const std::vector<int> path = node.scenePath;
        QFormLayout* cbForm = nullptr;
        auto* cbBox = makeSectionBox(QStringLiteral("特性"), cbForm, container);
        addResourcePickerRow(cbForm, path, QStringLiteral("正常态背景"), "NormalBackFileData",
                             node.normalBackFileData, kImgFilter, cbBox, true);
        addResourcePickerRow(cbForm, path, QStringLiteral("按下态背景"), "PressedBackFileData",
                             node.pressedBackFileData, kImgFilter, cbBox, true);
        addResourcePickerRow(cbForm, path, QStringLiteral("禁用态背景"), "DisableBackFileData",
                             node.disableBackFileData, kImgFilter, cbBox, true);
        addResourcePickerRow(cbForm, path, QStringLiteral("选中态前景"), "NodeNormalFileData",
                             node.nodeNormalFileData, kImgFilter, cbBox, true);
        addResourcePickerRow(cbForm, path, QStringLiteral("禁用态前景"), "NodeDisableFileData",
                             node.nodeDisableFileData, kImgFilter, cbBox, true);
        addDisplayStateRow(cbForm, path, cbBox, node.displayState);

        auto* chkChecked = new QCheckBox(QStringLiteral("默认选中 (CheckedState)"), cbBox);
        chkChecked->setChecked(node.checkedState);
        connect(chkChecked, &QCheckBox::toggled, this, [this, path](bool checked) {
            if (doc_ && editController_.setNodeAttr(
                           path, "CheckedState",
                           csdstudio::core::CsdEditorSession::formatBool(checked),
                           "Toggle CheckedState")) {
                emit propertyEdited();
            }
        });
        cbForm->addRow(chkChecked);
        mainLayout->addWidget(cbBox);
}

void InspectorPanel::buildSliderSection(QWidget* container, QVBoxLayout* mainLayout,
                                        const csdstudio::core::SceneNode& node) {
    const std::vector<int> path = node.scenePath;
        QFormLayout* slForm = nullptr;
        auto* slBox = makeSectionBox(QStringLiteral("特性"), slForm, container);
        addResourcePickerRow(slForm, path, QStringLiteral("背景条"), "BackGroundData",
                             node.barFileData, kImgFilter, slBox, true);
        addResourcePickerRow(slForm, path, QStringLiteral("进度条"), "ProgressBarData",
                             node.progressBarData, kImgFilter, slBox, true);
        addResourcePickerRow(slForm, path, QStringLiteral("滑块常态"), "BallNormalData",
                             node.ballNormalData, kImgFilter, slBox, true);
        addResourcePickerRow(slForm, path, QStringLiteral("滑块按下态"), "BallPressedData",
                             node.ballPressedData, kImgFilter, slBox, true);
        addResourcePickerRow(slForm, path, QStringLiteral("滑块禁用态"), "BallDisabledData",
                             node.ballDisabledData, kImgFilter, slBox, true);
        addDisplayStateRow(slForm, path, slBox, node.displayState);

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
            if (doc_ && editController_.setNodeAttr(path, "PercentInfo", std::to_string(v),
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
}

void InspectorPanel::buildContainerWidgetSection(QWidget* container, QVBoxLayout* mainLayout,
                                        const csdstudio::core::SceneNode& node) {
    const std::vector<int> path = node.scenePath;
    const std::string ct = node.ctype;
        QFormLayout* pnForm = nullptr;
        const QString sectionTitle = QStringLiteral("特性");
        auto* pnBox = makeSectionBox(sectionTitle, pnForm, container);

        auto* chkClip = new QCheckBox(QStringLiteral("裁切"), pnBox);
        chkClip->setToolTip(QStringLiteral("ClipAble：裁剪超出边界的内容"));
        chkClip->setChecked(node.clipAble);
        connect(chkClip, &QCheckBox::toggled, this, [this, path](bool c) {
            if (doc_ && editController_.setNodeAttr(path, "ClipAble", csdstudio::core::CsdEditorSession::formatBool(c))) emit propertyEdited();
        });
        pnForm->addRow(chkClip);
        const int insertAfterClip = pnForm->rowCount();

        auto* cbBgType = new QComboBox(pnBox);
        cbBgType->addItem(QStringLiteral("无背景色"), 0);
        cbBgType->addItem(QStringLiteral("单色填充"), 1);
        cbBgType->addItem(QStringLiteral("线性渐变"), 2);
        cbBgType->setCurrentIndex(std::clamp(node.comboBoxIndex, 0, 2));
        connect(cbBgType, &QComboBox::currentIndexChanged, this, [this, path, cbBgType](int) {
            if (doc_ && editController_.setNodeAttr(path, "ComboBoxIndex", std::to_string(cbBgType->currentData().toInt()))) {
                emit propertyEdited();
                scheduleInspectorRebuild();
            }
        });
        pnForm->addRow(QStringLiteral("背景填充"), cbBgType);

        if (node.comboBoxIndex == 1) {
            auto* bgColorEdit = new ColorEditWidget(node.singleColor, pnBox);
            bgColorEdit->colorCommitted = [this, path](const csdstudio::core::ColorRGBA& next) {
                if (doc_ && editController_.setNodeColor(path, "SingleColor", next, false)) {
                    emit propertyEdited();
                    scheduleInspectorRebuild();
                }
            };
            pnForm->addRow(QStringLiteral("背景颜色 (Color)"), bgColorEdit);
        } else if (node.comboBoxIndex == 2) {
            auto* firstColorEdit = new ColorEditWidget(node.firstColor, pnBox);
            firstColorEdit->colorCommitted = [this, path](const csdstudio::core::ColorRGBA& next) {
                if (doc_ && editController_.setNodeColor(path, "FirstColor", next, false)) {
                    emit propertyEdited();
                    scheduleInspectorRebuild();
                }
            };
            pnForm->addRow(QStringLiteral("起始颜色 (First)"), firstColorEdit);

            auto* endColorEdit = new ColorEditWidget(node.endColor, pnBox);
            endColorEdit->colorCommitted = [this, path](const csdstudio::core::ColorRGBA& next) {
                if (doc_ && editController_.setNodeColor(path, "EndColor", next, false)) {
                    emit propertyEdited();
                    scheduleInspectorRebuild();
                }
            };
            pnForm->addRow(QStringLiteral("结束颜色 (End)"), endColorEdit);

            auto* spAngle = makeFloatSpin(-360.0, 360.0, 5.0, 1, node.colorAngle, pnBox);
            spAngle->setSuffix(QStringLiteral(" °"));
            connect(spAngle, &QDoubleSpinBox::valueChanged, this, [this, path](double v) {
                if (doc_ && editController_.setNodeAttr(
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
                if (doc_ && editController_.setNodeAttr(path, "BackColorAlpha", std::to_string(v), "", "bg-alpha")) {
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

        addResourcePickerRow(pnForm, path, QStringLiteral("背景图片"), "FileData", node.fileData, kImgFilter, pnBox, true);
        const int extraStart = pnForm->rowCount();

        if (ct == "ScrollViewObjectData" || ct == "ListViewObjectData") {
            auto* chkBounce = new QCheckBox(QStringLiteral("回弹"), pnBox);
            chkBounce->setToolTip(QStringLiteral("IsBounceEnabled"));
            chkBounce->setChecked(node.isBounceEnabled);
            connect(chkBounce, &QCheckBox::toggled, this, [this, path](bool checked) {
                if (doc_ && editController_.setNodeAttr(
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
                if (doc_ && editController_.setNodeChildAttr(path, "InnerNodeSize", "Width", std::to_string(v), "", "in-w")) emit propertyEdited();
            });
            connect(spIH, &QSpinBox::valueChanged, this, [this, path](int v) {
                if (doc_ && editController_.setNodeChildAttr(path, "InnerNodeSize", "Height", std::to_string(v), "", "in-h")) emit propertyEdited();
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
                if (doc_ && editController_.setNodeAttr(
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
                if (doc_ && editController_.setNodeAttr(
                               path, "BarEnabled",
                               csdstudio::core::CsdEditorSession::formatBool(checked),
                               "Toggle BarEnabled")) {
                    emit propertyEdited();
                }
            });
            connect(chkAutoHide, &QCheckBox::toggled, this, [this, path](bool checked) {
                if (doc_ && editController_.setNodeAttr(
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
                        if (doc_ && editController_.setNodeAttr(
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
                if (doc_ && editController_.setNodeAttr(
                               path, "DirectionType",
                               cbDir->currentData().toString().toStdString(),
                               "Change ListView Direction")) {
                    emit propertyEdited();
                }
            });
            pnForm->addRow(QStringLiteral("滚动方向"), cbDir);

            auto* spMargin = makeIntSpin(0, 9999, node.itemMargin, pnBox);
            connect(spMargin, &QSpinBox::valueChanged, this, [this, path](int v) {
                if (doc_ && editController_.setNodeAttr(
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
                                    ? editController_.removeNodeAttr(
                                          path, attr.toStdString(),
                                          (QStringLiteral("Clear ") + attr).toStdString())
                                    : editController_.setNodeAttr(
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
                if (doc_ && editController_.setNodeAttr(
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
}

void InspectorPanel::buildProjectNodeSection(QWidget* container, QVBoxLayout* mainLayout,
                                        const csdstudio::core::SceneNode& node) {
    const std::vector<int> path = node.scenePath;
        QFormLayout* pjForm = nullptr;
        auto* pjBox = makeSectionBox(QStringLiteral("特性"), pjForm, container);
        addResourcePickerRow(pjForm, path, QStringLiteral("引用 CSD"), "FileData",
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
}

void InspectorPanel::buildParticleSection(QWidget* container, QVBoxLayout* mainLayout,
                                        const csdstudio::core::SceneNode& node) {
    const std::vector<int> path = node.scenePath;
        QFormLayout* ptForm = nullptr;
        auto* ptBox = makeSectionBox(QStringLiteral("特性"), ptForm, container);
        addResourcePickerRow(ptForm, path, QStringLiteral("数据来源 (.plist)"), "FileData",
                             node.fileData, QStringLiteral("粒子文件 (*.plist)"), ptBox, false, true);
        addBlendFuncRows(ptForm, path, ptBox, node.blendSrc, node.blendDst);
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
}

void InspectorPanel::buildTextAtlasSection(QWidget* container, QVBoxLayout* mainLayout,
                                        const csdstudio::core::SceneNode& node) {
    const std::vector<int> path = node.scenePath;
        QFormLayout* taForm = nullptr;
        auto* taBox = makeSectionBox(QStringLiteral("特性"), taForm, container);

        auto* txtEdit = new QLineEdit(QString::fromStdString(node.labelText), taBox);
        connect(txtEdit, &QLineEdit::editingFinished, this, [this, path, txtEdit]() {
            if (doc_ && editController_.setNodeAttr(path, core::schema::text::kLabelText,
                                                    txtEdit->text().toStdString(), "Edit LabelText")) {
                emit propertyEdited();
            }
        });

        addResourcePickerRow(taForm, path, QStringLiteral("标签图片"), "LabelAtlasFileImage_CNB",
                             node.labelAtlasFileData, kImgFilter, taBox, true);

        auto* startEdit = new QLineEdit(QString::fromStdString(node.startChar), taBox);
        startEdit->setMaxLength(1);
        startEdit->setToolTip(QStringLiteral("图集第一个字符（StartChar），后续字符按 Unicode 顺延"));
        connect(startEdit, &QLineEdit::editingFinished, this, [this, path, startEdit]() {
            if (doc_ && editController_.setNodeAttr(path, "StartChar",
                                                    startEdit->text().toStdString(),
                                                    "Change StartChar")) {
                emit propertyEdited();
            }
        });
        taForm->addRow(QStringLiteral("标签首字符"), startEdit);

        auto* spCw = makeIntSpin(1, 4096, node.charWidth, taBox);
        auto* spCh = makeIntSpin(1, 4096, node.charHeight, taBox);
        connect(spCw, &QSpinBox::valueChanged, this, [this, path](int v) {
            if (doc_ && editController_.setNodeAttr(path, "CharWidth", std::to_string(v),
                                                    "Change CharWidth", "ta-cw")) {
                emit propertyEdited();
            }
        });
        connect(spCh, &QSpinBox::valueChanged, this, [this, path](int v) {
            if (doc_ && editController_.setNodeAttr(path, "CharHeight", std::to_string(v),
                                                    "Change CharHeight", "ta-ch")) {
                emit propertyEdited();
            }
        });
        taForm->addRow(QStringLiteral("字宽"), spCw);
        taForm->addRow(QStringLiteral("字高"), spCh);
        taForm->addRow(QStringLiteral("文本"), txtEdit);
        mainLayout->addWidget(taBox);
}

} // namespace csdstudio::app
