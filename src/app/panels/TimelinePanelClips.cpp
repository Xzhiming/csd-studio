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
void TimelinePanel::showKeyMenu(const QPoint& globalPos) {
    if (!doc_ || selectedKeys_.empty()) return;
    const core::AnimKeyRef* primary = primarySelectedKey();
    if (!primary) return;
    const auto& anim = animation();
    const core::AnimKeyFrame* key =
        anim.findKeyFrame(primary->actionTag, primary->property, primary->frame);
    const int count = static_cast<int>(selectedKeys_.size());

    bool sameTrack = true;
    for (const core::AnimKeyRef& ref : selectedKeys_) {
        if (ref.actionTag != primary->actionTag || ref.property != primary->property) {
            sameTrack = false;
            break;
        }
    }

    QMenu menu(this);
    const bool editable = isEditableProperty(primary->property);
    const bool curved = isCurveProperty(primary->property);
    const bool isFileData = primary->property == "FileData";
    QAction* valueAction = menu.addAction(
        isFileData ? QStringLiteral("替换图片…") : QStringLiteral("编辑关键帧值…"));
    valueAction->setEnabled(count == 1 && editable);
    QAction* curveAction = menu.addAction(QStringLiteral("编辑运动曲线…"));
    curveAction->setEnabled(curved);
    QAction* tweenAction =
        menu.addAction(key && key->tween ? QStringLiteral("关闭补间 (Tween)")
                                         : QStringLiteral("启用补间 (Tween)"));
    tweenAction->setEnabled(key != nullptr && curved);
    menu.addSeparator();
    QAction* copyAction = menu.addAction(QStringLiteral("复制关键帧"));
    copyAction->setEnabled(editable);
    QAction* pasteAction =
        menu.addAction(QStringLiteral("粘贴到第 %1 帧").arg(currentFrame()));
    pasteAction->setEnabled(!clipboard_.empty());
    QAction* deleteAction =
        menu.addAction(count > 1 ? QStringLiteral("删除 %1 个关键帧").arg(count)
                                 : QStringLiteral("删除关键帧"));
    menu.addSeparator();
    QAction* deleteTrackAction = menu.addAction(QStringLiteral("删除整条轨道"));
    deleteTrackAction->setEnabled(sameTrack);

    QAction* chosen = menu.exec(globalPos);
    if (!chosen) return;
    if (chosen == valueAction) {
        editSelectedKeyValue();
    } else if (chosen == curveAction) {
        editSelectedEasing();
    } else if (chosen == tweenAction && key) {
        if (editController_.setAnimationKeyFramesTween(selectedKeys_, !key->tween)) {
            afterEdit(QStringLiteral("已切换补间"));
        }
    } else if (chosen == copyAction) {
        copySelectedKeys();
    } else if (chosen == pasteAction) {
        pasteKeys();
    } else if (chosen == deleteAction) {
        deleteSelectedKeys();
    } else if (chosen == deleteTrackAction) {
        if (editController_.removeAnimationTrack(primary->actionTag, primary->property)) {
            selectedKeys_.clear();
            afterEdit(QStringLiteral("已删除轨道"));
        }
    }
}

void TimelinePanel::renameClip() {
    if (!doc_ || selectedClipName_.empty()) return;
    bool ok = false;
    const QString name = QInputDialog::getText(this, QStringLiteral("重命名动画"),
                                               QStringLiteral("动画名称："), QLineEdit::Normal,
                                               QString::fromStdString(selectedClipName_), &ok);
    if (!ok || name.trimmed().isEmpty()) return;
    const std::string newName = name.trimmed().toStdString();
    if (newName == selectedClipName_) return;
    if (editController_.renameAnimationClip(selectedClipName_, newName)) {
        selectedClipName_ = newName;
        afterEdit(QStringLiteral("动画已重命名为 %1").arg(name.trimmed()));
    }
}

void TimelinePanel::newClip() {
    if (!doc_) return;
    bool ok = false;
    const QString name = QInputDialog::getText(this, QStringLiteral("新建动画"),
                                               QStringLiteral("动画名称："), QLineEdit::Normal,
                                               QStringLiteral("anim1"), &ok);
    if (!ok || name.trimmed().isEmpty()) return;
    const auto& anim = animation();
    const int end = std::max(anim.duration, 30);
    if (editController_.addAnimationClip(name.trimmed().toStdString(), 0, end)) {
        selectedClipName_ = name.trimmed().toStdString();
        afterEdit(QStringLiteral("已新建动画 %1 (0 - %2)").arg(name.trimmed()).arg(end));
    }
}

void TimelinePanel::deleteClip() {
    if (!doc_ || selectedClipName_.empty()) return;
    const auto answer = QMessageBox::question(
        this, QStringLiteral("删除动画"),
        QStringLiteral("删除动画「%1」？关键帧不会被删除，可按 Ctrl+Z 撤销。")
            .arg(QString::fromStdString(selectedClipName_)),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (answer != QMessageBox::Yes) return;
    if (editController_.removeAnimationClip(selectedClipName_)) {
        selectedClipName_.clear();
        afterEdit(QStringLiteral("已删除动画区间"));
    }
}

void TimelinePanel::selectNodeForTrack(long actionTag) {
    if (!doc_) return;
    const core::SceneNode* node = doc_->session().findByActionTag(actionTag);
    if (!node) return;
    emit nodeActivated(node->scenePath);
}

void TimelinePanel::afterEdit(const QString& message) {
    refresh();
    emit documentEdited();
    if (!message.isEmpty()) infoLabel_->setText(message);
}


} // namespace csdstudio::app
