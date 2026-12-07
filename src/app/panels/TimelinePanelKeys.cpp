#include "app/panels/TimelinePanel.h"
#include "app/panels/TimelinePanelSupport.h"
#include "app/PlatformText.h"

#include <QCheckBox>
#include <QCollator>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <utility>

#include "app/EasingDialog.h"
#include "app/EditorDocument.h"
#include "app/PathUtils.h"
#include "app/atlas/PlistFramePickerDialog.h"
#include "app/panels/TimelineTrackView.h"
#include "renderer/PlistAtlas.h"

namespace csdstudio::app {

using namespace timeline;
TimelinePanel::KeyValues TimelinePanel::captureKeyValues(
    const csdstudio::core::SceneNode& node) const {
    KeyValues values;
    values.position = node.position;
    values.scale = node.scale;
    values.rotation = node.rotationSkew;
    values.alpha = node.alpha;
    values.color = node.color;
    values.visible = node.visibleForFrame;
    values.fileData = node.fileData;

    if (previewActive_) {
        const auto samples = animation().sample(currentFrame());
        const auto it = samples.find(node.actionTag);
        if (it != samples.end()) {
            const auto& sample = it->second;
            if (sample.hasPosition) values.position = sample.position;
            if (sample.hasScale) values.scale = sample.scale;
            if (sample.hasRotationSkew) values.rotation = sample.rotationSkew;
            if (sample.hasAlpha) values.alpha = sample.alpha;
            if (sample.hasColor) values.color = sample.color;
            if (sample.hasVisible) values.visible = sample.visible;
            if (sample.hasFileData) values.fileData = sample.fileData;
        }
    }
    return values;
}

void TimelinePanel::appendKeySpecs(const core::SceneNode& node,
                                   const std::string& property,
                                   const KeyValues& values,
                                   int frame,
                                   std::vector<core::AnimKeyFrameEdit>& specs) const {
    core::AnimKeyFrameEdit spec;
    spec.ref = core::AnimKeyRef{node.actionTag, property, frame};
    // Overwriting an existing key keeps its curve and tween setting.
    if (const core::AnimKeyFrame* existing =
            animation().findKeyFrame(node.actionTag, property, frame)) {
        spec.key.tween = existing->tween;
        spec.key.easing = existing->easing;
    }
    if (property == "Position") {
        spec.key.value2 = values.position;
    } else if (property == "Scale") {
        spec.key.value2 = values.scale;
    } else if (property == "RotationSkew") {
        spec.key.value2 = values.rotation;
    } else if (property == "Alpha") {
        spec.key.value = values.alpha;
    } else if (property == "CColor") {
        spec.key.color = values.color;
    } else if (property == "VisibleForFrame") {
        spec.key.boolValue = values.visible;
    } else if (property == "FileData") {
        spec.key.resource = values.fileData;
        spec.key.tween = false;
    } else {
        return;
    }
    specs.push_back(std::move(spec));
}

void TimelinePanel::keySelectedNodes() {
    if (!doc_) return;
    const int frame = currentFrame();

    // If exactly one key is selected and its node is still the current selection,
    // K updates that timeline only (Spine's "key the selected timeline" behaviour).
    bool useSelectedKey = false;
    core::AnimKeyRef selectedRef;
    if (selectedKeys_.size() == 1) {
        selectedRef = selectedKeys_.front();
        if (doc_->hasSelection()) {
            std::vector<std::vector<int>> paths = doc_->selectionPaths();
            if (paths.empty()) paths.push_back(doc_->selectedPath());
            for (const auto& path : paths) {
                const core::SceneNode* node = doc_->session().nodeAt(path);
                if (node && node->actionTag == selectedRef.actionTag) {
                    useSelectedKey = true;
                    break;
                }
            }
        }
        if (!useSelectedKey) selectedKeys_.clear();
    }

    std::vector<core::AnimKeyFrameEdit> specs;
    if (useSelectedKey) {
        const core::SceneNode* node =
            doc_->session().findByActionTag(selectedRef.actionTag);
        if (!node) {
            infoLabel_->setText(QStringLiteral("该轨道对应的节点已不存在。"));
            return;
        }
        const KeyValues values = captureKeyValues(*node);
        appendKeySpecs(*node, selectedRef.property, values, frame, specs);
    } else {
        std::vector<std::vector<int>> paths = doc_->selectionPaths();
        if (paths.empty() && doc_->hasSelection()) paths.push_back(doc_->selectedPath());
        if (paths.empty()) {
            infoLabel_->setText(QStringLiteral("请先在画布或层级中选择节点，再按 K 设关键帧。"));
            return;
        }

        static const char* kProperties[] = {"Position", "Scale", "RotationSkew",
                                             "Alpha", "CColor", "VisibleForFrame"};
        for (const auto& path : paths) {
            const core::SceneNode* node = doc_->session().nodeAt(path);
            if (!node) continue;
            const KeyValues values = captureKeyValues(*node);
            for (const char* property : kProperties) {
                appendKeySpecs(*node, property, values, frame, specs);
            }
        }
    }

    if (specs.empty() || !editController_.setAnimationKeyFrames(specs, "Key Keyframes")) {
        infoLabel_->setText(QStringLiteral("当前帧已是最新值，无需写入关键帧。"));
        return;
    }

    selectedKeys_.clear();
    selectedKeys_.reserve(specs.size());
    for (const core::AnimKeyFrameEdit& spec : specs) {
        selectedKeys_.push_back(spec.ref);
    }
    afterEdit(QStringLiteral("已在第 %1 帧写入 %2 个关键帧")
                  .arg(frame)
                  .arg(static_cast<int>(specs.size())));
}

std::vector<const core::SceneNode*> TimelinePanel::selectedSceneNodes() const {
    std::vector<const core::SceneNode*> nodes;
    if (!doc_ || !doc_->hasSelection()) return nodes;
    std::vector<std::vector<int>> paths = doc_->selectionPaths();
    if (paths.empty()) paths.push_back(doc_->selectedPath());
    for (const auto& path : paths) {
        if (const core::SceneNode* node = doc_->session().nodeAt(path)) nodes.push_back(node);
    }
    return nodes;
}

bool TimelinePanel::hasTrack(long actionTag, const std::string& property) const {
    for (const core::AnimTrack& track : animation().tracks) {
        if (track.actionTag == actionTag && track.property == property) return true;
    }
    return false;
}

void TimelinePanel::addPropertyTrack(const std::vector<const core::SceneNode*>& nodes,
                                     const std::string& property) {
    if (!doc_ || nodes.empty()) return;
    const int frame = currentFrame();
    std::vector<core::AnimKeyFrameEdit> specs;
    for (const core::SceneNode* node : nodes) {
        if (hasTrack(node->actionTag, property)) continue; // keep existing tracks intact
        appendKeySpecs(*node, property, captureKeyValues(*node), frame, specs);
    }
    if (specs.empty()) {
        infoLabel_->setText(QStringLiteral("所选节点已有「%1」轨道。").arg(propertyLabel(property)));
        return;
    }
    if (!editController_.setAnimationKeyFrames(specs, "Add Track")) {
        infoLabel_->setText(QStringLiteral("添加「%1」轨道失败。").arg(propertyLabel(property)));
        return;
    }
    selectedKeys_.clear();
    for (const core::AnimKeyFrameEdit& spec : specs) selectedKeys_.push_back(spec.ref);
    afterEdit(QStringLiteral("已添加「%1」轨道（第 %2 帧，%3 个节点）")
                  .arg(propertyLabel(property))
                  .arg(frame)
                  .arg(static_cast<int>(specs.size())));
}

void TimelinePanel::removePropertyTrack(const std::vector<long>& actionTags,
                                        const std::string& property) {
    if (!doc_) return;
    std::vector<std::pair<long, std::string>> tracks;
    for (long tag : actionTags) {
        if (hasTrack(tag, property)) tracks.emplace_back(tag, property);
    }
    if (tracks.empty() || !editController_.removeAnimationTracks(tracks)) return;
    clearSelectedKeys();
    afterEdit(QStringLiteral("已删除「%1」轨道（%2 个节点）")
                  .arg(propertyLabel(property))
                  .arg(static_cast<int>(tracks.size())));
}

void TimelinePanel::fillTrackMenu(QMenu* menu, const std::vector<const core::SceneNode*>& nodes) {
    menu->clear();
    if (!doc_ || nodes.empty()) {
        QAction* hint = menu->addAction(QStringLiteral("请先在画布或层级中选择节点"));
        hint->setEnabled(false);
        return;
    }
    std::vector<long> tags;
    for (const core::SceneNode* node : nodes) tags.push_back(node->actionTag);

    std::vector<const char*> properties = {"Position", "Scale", "RotationSkew",
                                           "Alpha", "CColor", "VisibleForFrame"};
    bool includeFileData = false;
    for (const core::SceneNode* node : nodes) {
        if (supportsFileDataTrack(node) || hasTrack(node->actionTag, "FileData")) {
            includeFileData = true;
            break;
        }
    }
    if (includeFileData) properties.push_back("FileData");

    for (const char* property : properties) {
        int have = 0;
        for (long tag : tags) have += hasTrack(tag, property) ? 1 : 0;
        const bool all = have == static_cast<int>(tags.size());
        const QString baseLabel = std::string(property) == "FileData"
                                      ? QStringLiteral("资源 (序列帧)")
                                      : propertyLabel(property);
        QAction* action = menu->addAction(baseLabel);
        action->setCheckable(true);
        action->setChecked(all);
        if (have > 0 && !all) {
            action->setText(QStringLiteral("%1（%2/%3）")
                                .arg(baseLabel)
                                .arg(have)
                                .arg(static_cast<int>(tags.size())));
        }
        const std::string prop = property;
        // Checked = keyframe the property at the current frame; unchecked = drop the track.
        connect(action, &QAction::triggered, this, [this, nodes, tags, prop, all](bool) {
            if (all) {
                removePropertyTrack(tags, prop);
            } else {
                addPropertyTrack(nodes, prop);
            }
        });
    }
    if (nodes.size() == 1 && supportsFileDataTrack(nodes.front())) {
        menu->addSeparator();
        const long tag = nodes.front()->actionTag;
        QAction* seqAction = menu->addAction(QStringLiteral("批量生成序列帧…"));
        connect(seqAction, &QAction::triggered, this,
                [this, tag] { generateSequenceFrames(tag, currentFrame()); });
    }
    menu->addSeparator();
    QAction* hint = menu->addAction(QStringLiteral("勾选：在当前帧添加轨道  ·  取消：删除整条轨道"));
    hint->setEnabled(false);
}

void TimelinePanel::addKeyAt(long actionTag, const std::string& property, int frame) {
    if (!doc_) return;
    const core::SceneNode* node = doc_->session().findByActionTag(actionTag);
    if (!node) {
        infoLabel_->setText(QStringLiteral("该轨道对应的节点已不存在。"));
        return;
    }
    playFrame_ = frame;
    showFrame(frame, previewActive_);
    const KeyValues values = captureKeyValues(*node);
    std::vector<core::AnimKeyFrameEdit> specs;
    appendKeySpecs(*node, property, values, frame, specs);
    if (specs.empty() || !editController_.setAnimationKeyFrames(specs, "Insert Keyframe")) {
        infoLabel_->setText(QStringLiteral("当前帧已是最新值，无需写入关键帧。"));
        return;
    }
    selectedKeys_ = {specs.front().ref};
    afterEdit(QStringLiteral("已在第 %1 帧插入关键帧").arg(frame));
}

void TimelinePanel::deleteSelectedKeys() {
    if (!doc_ || selectedKeys_.empty()) return;
    const std::vector<core::AnimKeyRef> keys = selectedKeys_;
    if (editController_.removeAnimationKeyFrames(keys)) {
        selectedKeys_.clear();
        afterEdit(keys.size() > 1
                      ? QStringLiteral("已删除 %1 个关键帧").arg(static_cast<int>(keys.size()))
                      : QStringLiteral("已删除关键帧"));
    } else {
        refresh();
        infoLabel_->setText(QStringLiteral("选中的关键帧已不存在。"));
    }
}

void TimelinePanel::moveSelectedKeys(const std::vector<core::AnimKeyRef>& keys, int delta) {
    if (!doc_ || keys.empty() || delta == 0) return;
    if (editController_.moveAnimationKeyFrames(keys, delta, true)) {
        std::vector<core::AnimKeyRef> moved = keys;
        for (core::AnimKeyRef& ref : moved) ref.frame += delta;
        selectedKeys_ = std::move(moved);
        const QString deltaText =
            delta > 0 ? QStringLiteral("+%1").arg(delta) : QString::number(delta);
        afterEdit(QStringLiteral("已移动 %1 个关键帧 %2 帧")
                      .arg(static_cast<int>(keys.size()))
                      .arg(deltaText));
    } else {
        refresh();
        infoLabel_->setText(QStringLiteral("关键帧移动失败（目标帧不可用）。"));
    }
}

void TimelinePanel::copySelectedKeys() {
    if (!doc_ || selectedKeys_.empty()) return;
    clipboard_.clear();
    const auto& anim = animation();
    for (const core::AnimKeyRef& ref : selectedKeys_) {
        // FrameEvent markers are read-only here: pasting them would create value frames.
        if (!isEditableProperty(ref.property)) continue;
        if (const core::AnimKeyFrame* key =
                anim.findKeyFrame(ref.actionTag, ref.property, ref.frame)) {
            core::AnimKeyFrameEdit entry;
            entry.ref = ref;
            entry.key = *key;
            // Pasted keys keep their curve and tween state.
            entry.applyEasing = true;
            clipboard_.push_back(std::move(entry));
        }
    }
    if (clipboard_.empty()) return;
    infoLabel_->setText(QStringLiteral("已复制 %1 个关键帧").arg(
        static_cast<int>(clipboard_.size())));
}

void TimelinePanel::pasteKeys() {
    if (!doc_ || clipboard_.empty()) return;
    int minFrame = std::numeric_limits<int>::max();
    for (const core::AnimKeyFrameEdit& entry : clipboard_) {
        minFrame = std::min(minFrame, entry.ref.frame);
    }
    if (minFrame == std::numeric_limits<int>::max()) return;

    const int offset = currentFrame() - minFrame;
    std::vector<core::AnimKeyFrameEdit> specs;
    specs.reserve(clipboard_.size());
    for (const core::AnimKeyFrameEdit& entry : clipboard_) {
        core::AnimKeyFrameEdit pasted = entry;
        pasted.ref.frame += offset;
        if (pasted.ref.frame < 0) continue;
        specs.push_back(std::move(pasted));
    }
    if (specs.empty()) return;

    if (!editController_.setAnimationKeyFrames(specs)) {
        infoLabel_->setText(QStringLiteral("粘贴失败：没有可写入的关键帧。"));
        return;
    }
    selectedKeys_.clear();
    selectedKeys_.reserve(specs.size());
    for (const core::AnimKeyFrameEdit& spec : specs) {
        selectedKeys_.push_back(spec.ref);
    }
    afterEdit(QStringLiteral("已粘贴 %1 个关键帧到第 %2 帧")
                  .arg(static_cast<int>(specs.size()))
                  .arg(currentFrame()));
}

void TimelinePanel::selectAllKeys() {
    if (!doc_) return;
    std::vector<core::AnimKeyRef> refs;
    for (const core::AnimTrack& track : animation().tracks) {
        if (!isEditableProperty(track.property)) continue;
        // Folded groups are out of sight; Ctrl+A only takes what is visible.
        if (trackView_ && !trackView_->isRowVisible(track.actionTag, track.property)) {
            continue;
        }
        for (const core::AnimKeyFrame& key : track.frames) {
            if (key.frameIndex < rangeStart_ || key.frameIndex > rangeEnd_) continue;
            refs.push_back({track.actionTag, track.property, key.frameIndex});
        }
    }
    if (refs.empty()) {
        infoLabel_->setText(QStringLiteral("当前区间没有关键帧。"));
        return;
    }
    selectedKeys_ = std::move(refs);
    rebuildTrackView();
    updateControls();
    infoLabel_->setText(QStringLiteral("已选中 %1 个关键帧").arg(
        static_cast<int>(selectedKeys_.size())));
}

void TimelinePanel::editSelectedEasing() {
    if (!doc_ || selectedKeys_.empty()) return;
    const core::AnimKeyRef* primary = primarySelectedKey();
    if (!primary) return;
    const auto& anim = animation();
    const core::AnimKeyFrame* key =
        anim.findKeyFrame(primary->actionTag, primary->property, primary->frame);
    if (!key) return;

    const int oldType = key->easing.type;
    const std::vector<core::Vec2f> oldPoints = key->easing.points;
    const bool oldTween = key->tween;

    EasingDialog dialog(oldType, oldPoints, oldTween, this);
    if (dialog.exec() != QDialog::Accepted) return;

    const std::vector<core::AnimKeyRef> refs = selectedKeys_;
    bool changed = false;
    if (dialog.tween() != oldTween) {
        changed = editController_.setAnimationKeyFramesTween(refs, dialog.tween()) || changed;
    }
    const bool pointsChanged =
        dialog.easingType() == -1 && !samePoints(dialog.points(), oldPoints);
    if (dialog.easingType() != oldType || pointsChanged) {
        changed = editController_.setAnimationKeyFramesEasing(
                      refs, dialog.easingType(), dialog.points()) ||
                  changed;
    }
    if (changed) {
        afterEdit(refs.size() > 1
                      ? QStringLiteral("已更新 %1 个关键帧的运动曲线")
                            .arg(static_cast<int>(refs.size()))
                      : QStringLiteral("已更新运动曲线"));
    }
}

void TimelinePanel::editSelectedKeyValue() {
    if (!doc_ || selectedKeys_.size() != 1) return;
    const core::AnimKeyRef ref = selectedKeys_.front();
    const auto& anim = animation();
    const core::AnimKeyFrame* key =
        anim.findKeyFrame(ref.actionTag, ref.property, ref.frame);
    if (!key) return;

    const std::string property = ref.property;
    if (property == "FileData") {
        QDialog dialog(this);
        dialog.setWindowTitle(QStringLiteral("替换关键帧图片 · 第 %1 帧").arg(ref.frame));
        dialog.resize(460, 170);
        auto* form = new QFormLayout(&dialog);

        auto* pathEdit = new QLineEdit(QString::fromStdString(key->resource.path), &dialog);
        pathEdit->setPlaceholderText(QStringLiteral("相对图片路径或图集子图名…"));
        auto* plistEdit = new QLineEdit(QString::fromStdString(key->resource.plist), &dialog);
        plistEdit->setPlaceholderText(QStringLiteral("散图留空；图集子图填 .plist 相对路径"));
        auto* typeCombo = new QComboBox(&dialog);
        typeCombo->addItem(QStringLiteral("Normal (散图)"), QStringLiteral("Normal"));
        typeCombo->addItem(QStringLiteral("MarkedSubImage (图集子图)"),
                           QStringLiteral("MarkedSubImage"));
        typeCombo->addItem(QStringLiteral("PlistSubImage (旧版图集子图)"),
                           QStringLiteral("PlistSubImage"));
        const QString curType = QString::fromStdString(key->resource.type);
        const int typeIdx = typeCombo->findData(curType);
        typeCombo->setCurrentIndex(typeIdx >= 0 ? typeIdx : 0);

        auto* pickRow = new QHBoxLayout;
        pickRow->setContentsMargins(0, 0, 0, 0);
        pickRow->setSpacing(6);
        auto* browseBtn = new QPushButton(QStringLiteral("选择散图…"), &dialog);
        auto* atlasBtn = new QPushButton(QStringLiteral("从图集选择…"), &dialog);
        pickRow->addWidget(browseBtn);
        pickRow->addWidget(atlasBtn);
        pickRow->addStretch(1);

        connect(browseBtn, &QPushButton::clicked, &dialog, [&]() {
            const QString chosen = QFileDialog::getOpenFileName(
                &dialog, QStringLiteral("选择图片资源"), pathToQString(paths_.csdRoot()),
                QStringLiteral("图片文件 (*.png *.jpg *.jpeg *.webp);;所有文件 (*)"));
            if (chosen.isEmpty()) return;
            pathEdit->setText(
                QString::fromStdString(paths_.toRelativeAssetPath(pathFromQString(chosen))));
            plistEdit->clear();
            typeCombo->setCurrentIndex(0);
        });
        connect(atlasBtn, &QPushButton::clicked, &dialog, [&]() {
            PlistFramePickerDialog picker(paths_, plistEdit->text().trimmed(),
                                          pathEdit->text().trimmed(), &dialog);
            if (picker.exec() != QDialog::Accepted) return;
            const QString frame = picker.frameName();
            const QString plist = picker.plistRelativePath();
            if (frame.isEmpty() || plist.isEmpty()) return;
            pathEdit->setText(frame);
            plistEdit->setText(plist);
            if (typeCombo->currentData().toString() == QStringLiteral("Normal")) {
                typeCombo->setCurrentIndex(1); // MarkedSubImage
            }
        });

        form->addRow(QStringLiteral("图片路径"), pathEdit);
        form->addRow(QStringLiteral("图集 Plist"), plistEdit);
        form->addRow(QStringLiteral("资源类型"), typeCombo);
        form->addRow(QString(), pickRow);

        auto* buttons =
            new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        form->addRow(buttons);

        if (dialog.exec() != QDialog::Accepted) return;

        core::ResourceSpec next;
        next.path = pathEdit->text().trimmed().toStdString();
        next.plist = plistEdit->text().trimmed().toStdString();
        next.type = typeCombo->currentData().toString().toStdString();
        if (next.path.empty()) next.type = "Default";
        if (editController_.setAnimationKeyFrameResource(ref.actionTag, property, ref.frame,
                                                         next)) {
            afterEdit(QStringLiteral("已替换第 %1 帧图片").arg(ref.frame));
            showFrame(ref.frame, true);
        }
        return;
    }

    const bool isVec = property == "Position" || property == "Scale" ||
                       property == "RotationSkew" || property == "AnchorPoint";
    const bool isInt = property == "Alpha" || property == "ZOrder";
    const bool isBool = property == "VisibleForFrame";
    const bool isColor = property == "CColor";
    const bool tween = key->tween;

    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("编辑关键帧 · %1").arg(propertyLabel(property)));
    auto* form = new QFormLayout(&dialog);

    QDoubleSpinBox* spinX = nullptr;
    QDoubleSpinBox* spinY = nullptr;
    QSpinBox* spinInt = nullptr;
    QCheckBox* check = nullptr;
    QSpinBox* colorSpins[4] = {};

    if (isVec) {
        spinX = new QDoubleSpinBox(&dialog);
        spinX->setRange(-1000000.0, 1000000.0);
        spinX->setDecimals(4);
        spinX->setValue(key->value2.x);
        spinY = new QDoubleSpinBox(&dialog);
        spinY->setRange(-1000000.0, 1000000.0);
        spinY->setDecimals(4);
        spinY->setValue(key->value2.y);
        form->addRow(QStringLiteral("X"), spinX);
        form->addRow(QStringLiteral("Y"), spinY);
    } else if (isInt) {
        spinInt = new QSpinBox(&dialog);
        spinInt->setRange(property == "Alpha" ? 0 : -100000, property == "Alpha" ? 255 : 100000);
        spinInt->setValue(key->value);
        form->addRow(QStringLiteral("值"), spinInt);
    } else if (isBool) {
        check = new QCheckBox(QStringLiteral("可见"), &dialog);
        check->setChecked(key->boolValue);
        form->addRow(QStringLiteral("值"), check);
    } else if (isColor) {
        static const char* kLabels[] = {"R", "G", "B", "A"};
        const int values[] = {key->color.r, key->color.g, key->color.b, key->color.a};
        for (int i = 0; i < 4; ++i) {
            colorSpins[i] = new QSpinBox(&dialog);
            colorSpins[i]->setRange(0, 255);
            colorSpins[i]->setValue(values[i]);
            form->addRow(QString::fromLatin1(kLabels[i]), colorSpins[i]);
        }
    } else {
        return;
    }

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    form->addRow(buttons);

    if (dialog.exec() != QDialog::Accepted) return;

    bool changed = false;
    if (isVec) {
        changed = editController_.setAnimationKeyFrame(
            ref.actionTag, property, ref.frame,
            {static_cast<float>(spinX->value()), static_cast<float>(spinY->value())}, tween);
    } else if (isInt) {
        changed = editController_.setAnimationKeyFrameInt(ref.actionTag, property, ref.frame,
                                                  spinInt->value(), tween);
    } else if (isBool) {
        changed = editController_.setAnimationKeyFrameBool(ref.actionTag, property, ref.frame,
                                                   check->isChecked(), tween);
    } else if (isColor) {
        const core::ColorRGBA color{
            static_cast<uint8_t>(colorSpins[0]->value()),
            static_cast<uint8_t>(colorSpins[1]->value()),
            static_cast<uint8_t>(colorSpins[2]->value()),
            static_cast<uint8_t>(colorSpins[3]->value())};
        changed = editController_.setAnimationKeyFrameColor(ref.actionTag, property, ref.frame, color,
                                                    tween);
    }

    if (changed) afterEdit(QStringLiteral("已更新关键帧值"));
}

void TimelinePanel::generateSequenceFrames(long actionTag, int startFrame) {
    if (!doc_) return;
    const core::SceneNode* node = doc_->session().findByActionTag(actionTag);
    if (!node) return;

    QDialog dialog(this);
    dialog.setWindowTitle(
        QStringLiteral("批量生成序列帧 · %1").arg(QString::fromStdString(node->name)));
    dialog.resize(520, 420);

    auto* layout = new QVBoxLayout(&dialog);

    auto* btnRow = new QHBoxLayout;
    auto* addFilesBtn = new QPushButton(QStringLiteral("添加散图…"), &dialog);
    auto* addAtlasBtn = new QPushButton(QStringLiteral("从图集导入…"), &dialog);
    auto* upBtn = new QPushButton(QStringLiteral("上移"), &dialog);
    auto* downBtn = new QPushButton(QStringLiteral("下移"), &dialog);
    auto* removeBtn = new QPushButton(QStringLiteral("移除"), &dialog);
    auto* clearBtn = new QPushButton(QStringLiteral("清空"), &dialog);
    btnRow->addWidget(addFilesBtn);
    btnRow->addWidget(addAtlasBtn);
    btnRow->addStretch(1);
    btnRow->addWidget(upBtn);
    btnRow->addWidget(downBtn);
    btnRow->addWidget(removeBtn);
    btnRow->addWidget(clearBtn);
    layout->addLayout(btnRow);

    auto* listWidget = new QListWidget(&dialog);
    listWidget->setSelectionMode(QAbstractItemView::ExtendedSelection);
    layout->addWidget(listWidget, 1);

    std::vector<core::ResourceSpec> items;
    auto refreshList = [&]() {
        listWidget->clear();
        for (size_t i = 0; i < items.size(); ++i) {
            const auto& spec = items[i];
            QString label = QStringLiteral("%1. %2")
                                .arg(static_cast<int>(i + 1))
                                .arg(QString::fromStdString(spec.path));
            if (!spec.plist.empty()) {
                label += QStringLiteral("  [%1]")
                             .arg(QFileInfo(QString::fromStdString(spec.plist)).fileName());
            }
            listWidget->addItem(label);
        }
    };

    QCollator naturalSort;
    naturalSort.setNumericMode(true);

    connect(addFilesBtn, &QPushButton::clicked, &dialog, [&]() {
        QStringList chosen = QFileDialog::getOpenFileNames(
            &dialog, QStringLiteral("选择序列帧图片（可多选）"),
            pathToQString(paths_.csdRoot()),
            QStringLiteral("图片文件 (*.png *.jpg *.jpeg *.webp);;所有文件 (*)"));
        if (chosen.isEmpty()) return;
        std::sort(chosen.begin(), chosen.end(),
                  [&](const QString& a, const QString& b) {
                      return naturalSort.compare(QFileInfo(a).fileName(),
                                                 QFileInfo(b).fileName()) < 0;
                  });
        for (const QString& file : chosen) {
            core::ResourceSpec spec;
            spec.type = "Normal";
            spec.path = paths_.toRelativeAssetPath(pathFromQString(file));
            items.push_back(std::move(spec));
        }
        refreshList();
    });

    connect(addAtlasBtn, &QPushButton::clicked, &dialog, [&]() {
        const QString plistPath = QFileDialog::getOpenFileName(
            &dialog, QStringLiteral("选择图集 .plist"), pathToQString(paths_.csdRoot()),
            QStringLiteral("图集文件 (*.plist)"));
        if (plistPath.isEmpty()) return;
        renderer::PlistAtlas atlas;
        if (!renderer::loadPlistAtlas(plistPath, &atlas, nullptr, false) || atlas.frames.empty()) {
            QMessageBox::warning(&dialog, QStringLiteral("无法读取图集"),
                                 QStringLiteral("未能从所选 .plist 解析出任何子图帧。"));
            return;
        }
        bool ok = false;
        const QString filter = QInputDialog::getText(
            &dialog, QStringLiteral("筛选子图前缀（可留空导入全部）"),
            QStringLiteral("路径包含关键字（例如 blast2/）："), QLineEdit::Normal, QString(), &ok);
        if (!ok) return;

        QStringList matched;
        for (const renderer::PlistFrame& f : atlas.frames) {
            if (filter.trimmed().isEmpty() ||
                f.name.contains(filter.trimmed(), Qt::CaseInsensitive)) {
                matched.push_back(f.name);
            }
        }
        if (matched.isEmpty()) {
            QMessageBox::information(&dialog, QStringLiteral("无匹配子图"),
                                     QStringLiteral("图集中没有匹配该关键字的子图。"));
            return;
        }
        std::sort(matched.begin(), matched.end(),
                  [&](const QString& a, const QString& b) {
                      return naturalSort.compare(a, b) < 0;
                  });

        const std::string relPlist = paths_.toRelativeAssetPath(pathFromQString(plistPath));
        for (const QString& frameKey : matched) {
            core::ResourceSpec spec;
            spec.type = "MarkedSubImage";
            spec.path = frameKey.toStdString();
            spec.plist = relPlist;
            items.push_back(std::move(spec));
        }
        refreshList();
    });

    connect(upBtn, &QPushButton::clicked, &dialog, [&]() {
        const int row = listWidget->currentRow();
        if (row <= 0 || row >= static_cast<int>(items.size())) return;
        std::swap(items[static_cast<size_t>(row)], items[static_cast<size_t>(row - 1)]);
        refreshList();
        listWidget->setCurrentRow(row - 1);
    });
    connect(downBtn, &QPushButton::clicked, &dialog, [&]() {
        const int row = listWidget->currentRow();
        if (row < 0 || row + 1 >= static_cast<int>(items.size())) return;
        std::swap(items[static_cast<size_t>(row)], items[static_cast<size_t>(row + 1)]);
        refreshList();
        listWidget->setCurrentRow(row + 1);
    });
    connect(removeBtn, &QPushButton::clicked, &dialog, [&]() {
        QList<int> rows;
        for (const QModelIndex& idx : listWidget->selectionModel()->selectedRows()) {
            rows.push_back(idx.row());
        }
        std::sort(rows.begin(), rows.end(), std::greater<int>());
        for (int r : rows) {
            if (r >= 0 && r < static_cast<int>(items.size())) {
                items.erase(items.begin() + r);
            }
        }
        refreshList();
    });
    connect(clearBtn, &QPushButton::clicked, &dialog, [&]() {
        items.clear();
        refreshList();
    });

    auto* optsForm = new QFormLayout;
    auto* startSpin = new QSpinBox(&dialog);
    startSpin->setRange(0, 100000);
    startSpin->setValue(std::max(0, startFrame));
    auto* stepSpin = new QSpinBox(&dialog);
    stepSpin->setRange(1, 120);
    stepSpin->setValue(5);
    auto* replaceCheck = new QCheckBox(QStringLiteral("替换整条资源轨道（清空原有关键帧）"), &dialog);
    optsForm->addRow(QStringLiteral("起始帧"), startSpin);
    optsForm->addRow(QStringLiteral("帧间隔"), stepSpin);
    optsForm->addRow(QString(), replaceCheck);
    layout->addLayout(optsForm);

    auto* buttons =
        new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);

    if (dialog.exec() != QDialog::Accepted || items.empty()) return;

    if (replaceCheck->isChecked() && hasTrack(actionTag, "FileData")) {
        editController_.removeAnimationTrack(actionTag, "FileData");
    }

    const int begin = startSpin->value();
    const int step = stepSpin->value();
    std::vector<core::AnimKeyFrameEdit> specs;
    specs.reserve(items.size());
    for (size_t i = 0; i < items.size(); ++i) {
        core::AnimKeyFrameEdit edit;
        edit.ref = core::AnimKeyRef{actionTag, "FileData",
                                    begin + static_cast<int>(i) * step};
        edit.key.resource = items[i];
        edit.key.tween = false;
        edit.applyEasing = false;
        specs.push_back(std::move(edit));
    }

    if (!editController_.setAnimationKeyFrames(specs, "Generate Sequence Frames")) {
        infoLabel_->setText(QStringLiteral("写入序列帧关键帧失败。"));
        return;
    }

    selectedKeys_.clear();
    selectedKeys_.reserve(specs.size());
    for (const auto& s : specs) selectedKeys_.push_back(s.ref);
    afterEdit(QStringLiteral("已生成 %1 个序列帧关键帧（第 %2 - %3 帧）")
                  .arg(static_cast<int>(specs.size()))
                  .arg(begin)
                  .arg(begin + static_cast<int>(specs.size() - 1) * step));
    showFrame(begin, true);
}


} // namespace csdstudio::app
