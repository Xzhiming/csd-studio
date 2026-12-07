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
void TimelinePanel::showFrame(int frame, bool notify) {
    const int clamped = std::clamp(frame, rangeStart_, rangeEnd_);
    updating_ = true;
    frameSpin_->setValue(clamped);
    updating_ = false;
    if (notify && animation().present) {
        previewActive_ = true;
        emit previewFrameRequested(clamped);
    }
    trackView_->setCurrentFrame(clamped);
    updateControls();
}

int TimelinePanel::currentFrame() const {
    return std::clamp(int(std::lround(playFrame_)), rangeStart_, rangeEnd_);
}

void TimelinePanel::seekFrame(int frame) {
    stopPlayback();
    playFrame_ = std::clamp(frame, rangeStart_, rangeEnd_);
    showFrame(currentFrame(), true);
}

void TimelinePanel::stepPlayhead(int delta) {
    seekFrame(currentFrame() + delta);
}

void TimelinePanel::togglePlayback() {
    if (!animation().present) return;
    if (timer_->isActive()) {
        stopPlayback();
        return;
    }
    if (playFrame_ >= rangeEnd_) playFrame_ = rangeStart_;
    previewActive_ = true;
    showFrame(currentFrame(), true);
    timer_->start();
    updateControls();
}

void TimelinePanel::stopPlayback() {
    if (timer_) timer_->stop();
    updateControls();
}

bool TimelinePanel::previewPlaying() const {
    return timer_ && timer_->isActive();
}

bool TimelinePanel::setPreviewFrame(int frame, QString* errorOut) {
    if (!animation().present) {
        if (errorOut) *errorOut = QStringLiteral("当前文档没有动画。");
        return false;
    }
    if (frame < rangeStart_ || frame > rangeEnd_) {
        if (errorOut) {
            *errorOut = QStringLiteral("frame 超出动画范围 %1..%2。")
                            .arg(rangeStart_)
                            .arg(rangeEnd_);
        }
        return false;
    }
    seekFrame(frame);
    return true;
}

bool TimelinePanel::setPreviewPlaying(bool playing, QString* errorOut) {
    if (!animation().present) {
        if (errorOut) *errorOut = QStringLiteral("当前文档没有动画。");
        return false;
    }
    if (playing == previewPlaying()) return true;
    if (playing) {
        if (playFrame_ >= rangeEnd_) playFrame_ = rangeStart_;
        previewActive_ = true;
        showFrame(currentFrame(), true);
        timer_->start();
        updateControls();
    } else {
        stopPlayback();
    }
    return true;
}

void TimelinePanel::disablePreview() {
    if (!previewActive_ && !(timer_ && timer_->isActive())) return;
    if (timer_) timer_->stop();
    if (!previewActive_) {
        updateControls();
        return;
    }
    previewActive_ = false;
    emit previewCleared();
    updateControls();
}

void TimelinePanel::jumpKeyframe(int direction) {
    if (!animation().present) return;
    const int cur = currentFrame();
    int target = direction > 0 ? rangeEnd_ : rangeStart_;
    if (direction > 0) {
        for (int key : keyFrames_) {
            if (key > cur) {
                target = key;
                break;
            }
        }
    } else {
        for (auto it = keyFrames_.rbegin(); it != keyFrames_.rend(); ++it) {
            if (*it < cur) {
                target = *it;
                break;
            }
        }
    }
    stopPlayback();
    playFrame_ = target;
    showFrame(target, true);
}

void TimelinePanel::exitPreview() {
    stopPlayback();
    const bool wasPreviewing = previewActive_;
    previewActive_ = false;
    // Keep the playhead where the user stopped so they can key the frame they
    // were inspecting instead of jumping back to the clip start.
    const int frame = currentFrame();
    playFrame_ = frame;
    showFrame(frame, false);
    if (wasPreviewing) emit previewCleared();
}

void TimelinePanel::onTick() {
    const auto& anim = animation();
    if (!anim.present) {
        stopPlayback();
        return;
    }
    const double speed = anim.speed > 0.01f ? anim.speed : 1.0f;
    // One preview tick = one editor frame at 60 fps, scaled by the CSD Speed.
    playFrame_ += speed * (timer_->interval() / 16.0);
    if (playFrame_ > rangeEnd_) {
        if (loopCheck_->isChecked()) {
            playFrame_ = rangeStart_;
        } else {
            playFrame_ = rangeEnd_;
            stopPlayback();
        }
    }
    showFrame(int(std::lround(playFrame_)), true);
}

void TimelinePanel::updateControls() {
    const auto& anim = animation();
    const bool playable = anim.present && !anim.tracks.empty();
    const bool hasKeys = playable && !keyFrames_.empty();

    playButton_->setText(timer_->isActive() ? QStringLiteral("⏸ 暂停")
                                            : QStringLiteral("▶ 播放"));
    playButton_->setEnabled(playable);
    prevKeyButton_->setEnabled(hasKeys);
    nextKeyButton_->setEnabled(hasKeys);
    exitButton_->setEnabled(previewActive_ || timer_->isActive());
    frameSpin_->setEnabled(playable);
    clipCombo_->setEnabled(anim.present);
    loopCheck_->setEnabled(playable);
    totalLabel_->setText(QStringLiteral("/ %1").arg(rangeEnd_));

    const bool hasDoc = doc_ != nullptr;
    newClipButton_->setEnabled(hasDoc);
    renameClipButton_->setEnabled(hasDoc && !selectedClipName_.empty());
    deleteClipButton_->setEnabled(hasDoc && !selectedClipName_.empty());
    keyButton_->setEnabled(hasDoc && doc_->session().sceneRoot() != nullptr);
    curveButton_->setEnabled(std::any_of(
        selectedKeys_.begin(), selectedKeys_.end(),
        [](const core::AnimKeyRef& ref) { return isCurveProperty(ref.property); }));
    const bool singleEditable =
        selectedKeys_.size() == 1 && isEditableProperty(selectedKeys_.front().property);
    valueButton_->setEnabled(singleEditable);
    const bool singleFileData =
        singleEditable && selectedKeys_.front().property == "FileData";
    valueButton_->setText(singleFileData ? QStringLiteral("替换图片") : QStringLiteral("编辑值"));
    deleteKeyButton_->setEnabled(hasKeySelection());
    durationSpin_->setEnabled(hasDoc);
    speedSpin_->setEnabled(hasDoc);

    updateSelectionInfo();
}

void TimelinePanel::updateSelectionInfo() {
    const auto& anim = animation();
    QString text;
    if (!anim.present) {
        text = QStringLiteral("当前文档没有 <Animation> 动画块。选中节点后按 K、"
                              "或在轨道区右键即可创建关键帧。");
    } else if (anim.tracks.empty()) {
        text = QStringLiteral("动画块为空：选中节点后按 K 写入第一个关键帧。");
    } else {
        text = QStringLiteral("%1 条轨道 · %2 个关键帧 · Duration %3 帧 · Speed ×%4%5")
                   .arg(anim.tracks.size())
                   .arg(anim.keyFrames().size())
                   .arg(anim.duration)
                   .arg(anim.speed, 0, 'f', 2)
                   .arg(previewActive_ ? QStringLiteral(" · 正在预览") : QString());
    }

    if (!selectedKeys_.empty()) {
        if (selectedKeys_.size() == 1) {
            const core::AnimKeyRef& ref = selectedKeys_.front();
            const core::AnimKeyFrame* key =
                anim.findKeyFrame(ref.actionTag, ref.property, ref.frame);
            const core::SceneNode* node =
                doc_ ? doc_->session().findByActionTag(ref.actionTag) : nullptr;
            const QString nodeName =
                node ? QString::fromStdString(node->name)
                     : QStringLiteral("ActionTag %1").arg(ref.actionTag);
            text += QStringLiteral(" · 选中 %1 · %2 @ %3 帧")
                        .arg(nodeName, propertyLabel(ref.property))
                        .arg(ref.frame);
            if (key) {
                if (ref.property == "FileData") {
                    const QString pathText = key->resource.path.empty()
                                                 ? QStringLiteral("(空)")
                                                 : QString::fromStdString(key->resource.path);
                    text += QStringLiteral(" · %1").arg(pathText);
                    if (!key->resource.plist.empty()) {
                        text += QStringLiteral(" [%1]").arg(
                            QFileInfo(QString::fromStdString(key->resource.plist)).fileName());
                    }
                } else if (!key->tween) {
                    text += QStringLiteral(" · 无补间");
                } else if (key->easing.type == -1) {
                    text += QStringLiteral(" · 自定义曲线");
                } else if (key->easing.type > 0) {
                    text += QStringLiteral(" · 曲线 %1").arg(key->easing.type);
                } else {
                    text += QStringLiteral(" · 线性");
                }
            }
        } else {
            text += QStringLiteral(
                        " · 已选中 %1 个关键帧（拖动整体移动，%2 加选，空白处拖动框选）")
                        .arg(static_cast<int>(selectedKeys_.size()))
                        .arg(modifierKeyLabel());
        }
    }
    infoLabel_->setText(text);
}

void TimelinePanel::syncViewScrollBar() {
    if (!viewScroll_ || !trackView_) return;
    const int span = trackView_->viewSpan();
    const int fullSpan = trackView_->fullSpan();
    const int minValue = trackView_->rangeStart();
    const int maxValue = std::max(minValue, trackView_->rangeEnd() - span);

    syncingViewScroll_ = true;
    viewScroll_->setRange(minValue, maxValue);
    viewScroll_->setPageStep(span);
    viewScroll_->setSingleStep(std::max(1, span / 12));
    viewScroll_->setValue(std::clamp(trackView_->viewStart(), minValue, maxValue));
    viewScroll_->setEnabled(fullSpan > span && maxValue > minValue);
    syncingViewScroll_ = false;
}


} // namespace csdstudio::app
