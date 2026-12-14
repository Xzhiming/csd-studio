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


TimelinePanel::TimelinePanel(QWidget* parent)
    : QWidget(parent), paths_(std::filesystem::path{}) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(5);

    // ---- Playback / preview row ----
    auto* row = new QHBoxLayout;
    row->setSpacing(6);

    playButton_ = new QPushButton(QStringLiteral("▶ 播放"), this);
    prevKeyButton_ = new QPushButton(QStringLiteral("◀ 关键帧"), this);
    nextKeyButton_ = new QPushButton(QStringLiteral("关键帧 ▶"), this);
    exitButton_ = new QPushButton(QStringLiteral("退出预览"), this);
    playButton_->setToolTip(QStringLiteral("按动画 Speed 在画布上回放（不修改文档）"));
    prevKeyButton_->setToolTip(QStringLiteral("跳到上一个关键帧"));
    nextKeyButton_->setToolTip(QStringLiteral("跳到下一个关键帧"));
    exitButton_->setToolTip(QStringLiteral("恢复静态显示，播放头保持在当前帧"));
    const char* ghostStyle = "QPushButton{padding:3px 8px;}";
    playButton_->setStyleSheet(ghostStyle);
    prevKeyButton_->setStyleSheet(ghostStyle);
    nextKeyButton_->setStyleSheet(ghostStyle);
    exitButton_->setStyleSheet(ghostStyle);

    clipCombo_ = new QComboBox(this);
    clipCombo_->setMinimumWidth(150);
    clipCombo_->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    clipCombo_->setToolTip(QStringLiteral("动画区间：<AnimationList> 中命名的片段"));

    frameSpin_ = new QSpinBox(this);
    frameSpin_->setRange(0, 0);
    frameSpin_->setToolTip(QStringLiteral("当前帧"));
    totalLabel_ = new QLabel(QStringLiteral("/ 0"), this);
    totalLabel_->setStyleSheet(QStringLiteral("color:#8b919d;"));

    loopCheck_ = new QCheckBox(QStringLiteral("循环"), this);
    loopCheck_->setChecked(true);

    zoomOutButton_ = new QPushButton(QStringLiteral("−"), this);
    zoomInButton_ = new QPushButton(QStringLiteral("+"), this);
    fitButton_ = new QPushButton(QStringLiteral("适配"), this);
    helpButton_ = new QPushButton(QStringLiteral("?"), this);
    zoomLabel_ = new QLabel(QStringLiteral("1.0×"), this);
    zoomOutButton_->setStyleSheet(ghostStyle);
    zoomInButton_->setStyleSheet(ghostStyle);
    fitButton_->setStyleSheet(ghostStyle);
    helpButton_->setStyleSheet(ghostStyle);
    zoomOutButton_->setFixedWidth(24);
    zoomInButton_->setFixedWidth(24);
    helpButton_->setFixedWidth(24);
    zoomOutButton_->setToolTip(QStringLiteral("缩小时间轴（也可 %1+滚轮）").arg(modifierKeyLabel()));
    zoomInButton_->setToolTip(QStringLiteral("放大时间轴（也可 %1+滚轮）").arg(modifierKeyLabel()));
    fitButton_->setToolTip(QStringLiteral("显示完整动画区间（双击时间轴标尺）"));
    helpButton_->setToolTip(
        QStringLiteral("时间轴操作\n"
                       "滚轮：上下滚动 · %1+滚轮：缩放 · Shift+滚轮或中键拖动：平移\n"
                       "放大后拖动底部横向滚动条浏览关键帧\n"
                       "点选关键帧拖动可移动（覆盖目标帧）；%1 加选，Shift 连选，空白处拖动框选\n"
                       "空格：播放/暂停 · ←/→：逐帧 · Shift+←/→：跳关键帧 · Home/End：片段首尾\n"
                       "%1+C/V：复制粘贴 · Delete：删除选中帧 · 双击空白：插入关键帧")
            .arg(modifierKeyLabel()));
    zoomLabel_->setMinimumWidth(40);
    zoomLabel_->setAlignment(Qt::AlignCenter);
    zoomLabel_->setStyleSheet(QStringLiteral("color:#8b919d;"));

    row->addWidget(clipCombo_);
    row->addWidget(playButton_);
    row->addWidget(prevKeyButton_);
    row->addWidget(nextKeyButton_);
    row->addSpacing(4);
    row->addWidget(frameSpin_);
    row->addWidget(totalLabel_);
    row->addWidget(loopCheck_);
    row->addSpacing(6);
    row->addWidget(zoomOutButton_);
    row->addWidget(zoomLabel_);
    row->addWidget(zoomInButton_);
    row->addWidget(fitButton_);
    row->addWidget(helpButton_);
    row->addStretch(1);
    row->addWidget(exitButton_);
    layout->addLayout(row);

    // ---- Clip / duration / speed row ----
    auto* clipRow = new QHBoxLayout;
    clipRow->setSpacing(6);
    newClipButton_ = new QPushButton(QStringLiteral("新建动画"), this);
    renameClipButton_ = new QPushButton(QStringLiteral("重命名"), this);
    deleteClipButton_ = new QPushButton(QStringLiteral("删除动画"), this);
    newClipButton_->setStyleSheet(ghostStyle);
    renameClipButton_->setStyleSheet(ghostStyle);
    deleteClipButton_->setStyleSheet(ghostStyle);
    newClipButton_->setToolTip(QStringLiteral("创建一个命名的动画区间"));
    renameClipButton_->setToolTip(QStringLiteral("重命名当前选中的动画名称"));
    deleteClipButton_->setToolTip(QStringLiteral("删除当前动画区间（不删除关键帧）"));

    durationSpin_ = new QSpinBox(this);
    durationSpin_->setRange(0, 100000);
    durationSpin_->setToolTip(QStringLiteral("动画总时长（帧）"));
    speedSpin_ = new QDoubleSpinBox(this);
    speedSpin_->setRange(0.01, 10.0);
    speedSpin_->setDecimals(2);
    speedSpin_->setSingleStep(0.1);
    speedSpin_->setToolTip(QStringLiteral("动画播放速度（<Animation Speed>）"));

    clipRow->addWidget(newClipButton_);
    clipRow->addWidget(renameClipButton_);
    clipRow->addWidget(deleteClipButton_);
    clipRow->addSpacing(10);
    clipRow->addWidget(new QLabel(QStringLiteral("时长"), this));
    clipRow->addWidget(durationSpin_);
    clipRow->addWidget(new QLabel(QStringLiteral("速度"), this));
    clipRow->addWidget(speedSpin_);
    clipRow->addStretch(1);
    layout->addLayout(clipRow);

    // ---- Key-frame editing row ----
    auto* keyRow = new QHBoxLayout;
    keyRow->setSpacing(6);
    keyButton_ = new QPushButton(QStringLiteral("K 关键帧"), this);
    curveButton_ = new QPushButton(QStringLiteral("运动曲线…"), this);
    valueButton_ = new QPushButton(QStringLiteral("编辑值…"), this);
    deleteKeyButton_ = new QPushButton(QStringLiteral("删除帧"), this);
    keyButton_->setStyleSheet(ghostStyle);
    curveButton_->setStyleSheet(ghostStyle);
    valueButton_->setStyleSheet(ghostStyle);
    deleteKeyButton_->setStyleSheet(ghostStyle);
    keyButton_->setToolTip(QStringLiteral("把选中节点当前的值写成关键帧（K）"));
    curveButton_->setToolTip(QStringLiteral("编辑选中关键帧的运动曲线"));
    valueButton_->setToolTip(QStringLiteral("直接编辑选中关键帧的数值"));
    deleteKeyButton_->setToolTip(QStringLiteral("删除选中的关键帧（Delete）"));
    auto* collapseButton = new QPushButton(QStringLiteral("折叠节点"), this);
    collapseButton->setStyleSheet(ghostStyle);
    collapseButton->setToolTip(QStringLiteral("折叠 / 展开所有节点的属性轨道（也可点击节点前的三角）"));
    keyRow->addWidget(keyButton_);
    keyRow->addWidget(curveButton_);
    keyRow->addWidget(valueButton_);
    keyRow->addWidget(deleteKeyButton_);
    // Per-property tracks for the selected node(s): tick to add at the current
    // frame, untick to delete the whole track.
    auto* trackButton = new QPushButton(QStringLiteral("属性轨道 ▾"), this);
    trackButton->setStyleSheet(ghostStyle);
    trackButton->setToolTip(
        QStringLiteral("为选中节点单独添加 / 删除 位置、缩放、旋转、透明度、颜色、可见 轨道"));
    auto* trackMenu = new QMenu(trackButton);
    connect(trackMenu, &QMenu::aboutToShow, this,
            [this, trackMenu] { fillTrackMenu(trackMenu, selectedSceneNodes()); });
    trackButton->setMenu(trackMenu);
    keyRow->addWidget(trackButton);
    keyRow->addWidget(collapseButton);
    keyRow->addStretch(1);
    layout->addLayout(keyRow);

    // ---- Track list ----
    trackView_ = new TimelineTrackView(this);
    auto* scroll = new QScrollArea(this);
    trackScroll_ = scroll;
    scroll->setWidget(trackView_);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    layout->addWidget(scroll, 1);
    // The ruler is pinned to the visible top; a scroll only blits pixels, so
    // force a full repaint to move it.
    connect(scroll->verticalScrollBar(), &QScrollBar::valueChanged, trackView_,
            [this] { trackView_->update(); });

    // Horizontal scrollbar for the zoomed timeline window (Spine-style).
    viewScroll_ = new QScrollBar(Qt::Horizontal, this);
    viewScroll_->setToolTip(QStringLiteral("横向浏览时间轴（%1+滚轮缩放）").arg(modifierKeyLabel()));
    viewScroll_->setSingleStep(1);
    viewScroll_->setEnabled(false);
    layout->addWidget(viewScroll_);

    infoLabel_ = new QLabel(this);
    infoLabel_->setStyleSheet(QStringLiteral("color:#8b919d;font-size:11px;"));
    infoLabel_->setWordWrap(true);
    layout->addWidget(infoLabel_);

    timer_ = new QTimer(this);
    timer_->setInterval(kTickIntervalMs);
    connect(timer_, &QTimer::timeout, this, &TimelinePanel::onTick);

    connect(playButton_, &QPushButton::clicked, this, &TimelinePanel::togglePlayback);
    connect(prevKeyButton_, &QPushButton::clicked, this, [this] { jumpKeyframe(-1); });
    connect(nextKeyButton_, &QPushButton::clicked, this, [this] { jumpKeyframe(1); });
    connect(exitButton_, &QPushButton::clicked, this, &TimelinePanel::exitPreview);
    connect(frameSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [this](int frame) {
        if (updating_) return;
        playFrame_ = frame;
        showFrame(frame, true);
    });
    connect(clipCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) {
        if (updating_) return;
        const csdstudio::core::AnimationData& anim = animation();
        if (index > 0 && index - 1 < static_cast<int>(anim.clips.size())) {
            selectedClipName_ = anim.clips[static_cast<size_t>(index - 1)].name;
        } else {
            selectedClipName_.clear();
        }
        clearSelectedKeys();
        applyClipRange();
        rebuildKeyFrames();
        rebuildTrackView();
        playFrame_ = rangeStart_;
        showFrame(rangeStart_, previewActive_);
        updateControls();
    });

    // std::function members are assigned below (not signals).
    trackView_->seeked = [this](int frame) {
        // Scrubbing or selecting a key takes over from playback, like Spine.
        if (timer_->isActive()) stopPlayback();
        playFrame_ = frame;
        showFrame(frame, true);
    };
    trackView_->selectionChanged =
        [this](const std::vector<core::AnimKeyRef>& keys) {
            selectedKeys_ = keys;
            updateControls();
        };
    trackView_->keySelected = [this](const core::AnimKeyRef& ref) {
        selectNodeForTrack(ref.actionTag);
        updateControls();
    };
    trackView_->keysMoved = [this](const std::vector<core::AnimKeyRef>& keys, int delta) {
        moveSelectedKeys(keys, delta);
    };
    trackView_->keyDoubleClicked = [this](const core::AnimKeyRef& ref) {
        selectedKeys_ = {ref};
        updateControls();
        if (ref.property == "FileData") {
            editSelectedKeyValue();
        } else if (isCurveProperty(ref.property)) {
            editSelectedEasing();
        }
    };
    trackView_->keyContextMenu = [this](const core::AnimKeyRef& ref, const QPoint& globalPos) {
        if (!hasKeySelection()) selectedKeys_ = {ref};
        selectNodeForTrack(ref.actionTag);
        updateControls();
        showKeyMenu(globalPos);
    };
    trackView_->rowContextMenu = [this](long actionTag, const std::string& property,
                                        int frame, const QPoint& globalPos) {
        if (!doc_) return;
        if (property.empty()) {
            // Group header: fold the node or the whole sheet.
            QMenu menu(this);
            const bool collapsed = trackView_->isGroupCollapsed(actionTag);
            QAction* toggleAction = menu.addAction(
                collapsed ? QStringLiteral("展开该节点轨道") : QStringLiteral("折叠该节点轨道"));
            QAction* collapseAllAction = menu.addAction(QStringLiteral("折叠全部节点"));
            QAction* expandAllAction = menu.addAction(QStringLiteral("展开全部节点"));
            menu.addSeparator();
            QMenu* tracks = menu.addMenu(QStringLiteral("属性轨道"));
            const core::SceneNode* node = doc_->session().findByActionTag(actionTag);
            if (node) {
                fillTrackMenu(tracks, {node});
            } else {
                tracks->setEnabled(false);
            }
            QAction* seqAction = nullptr;
            if (supportsFileDataTrack(node)) {
                seqAction = menu.addAction(QStringLiteral("批量生成序列帧…"));
            }
            QAction* selectNodeAction = menu.addAction(QStringLiteral("选中该节点"));
            QAction* chosen = menu.exec(globalPos);
            if (!chosen) return;
            if (chosen == toggleAction) {
                trackView_->setGroupCollapsed(actionTag, !collapsed);
            } else if (chosen == collapseAllAction) {
                trackView_->setAllGroupsCollapsed(true);
            } else if (chosen == expandAllAction) {
                trackView_->setAllGroupsCollapsed(false);
            } else if (seqAction && chosen == seqAction) {
                generateSequenceFrames(actionTag, currentFrame());
            } else if (chosen == selectNodeAction) {
                selectNodeForTrack(actionTag);
            }
            updateControls();
            return;
        }
        QMenu menu(this);
        QAction* addAction =
            menu.addAction(QStringLiteral("在第 %1 帧插入关键帧").arg(frame));
        addAction->setEnabled(isEditableProperty(property));
        QAction* seqAction = nullptr;
        if (property == "FileData") {
            seqAction = menu.addAction(QStringLiteral("批量生成序列帧…"));
        }
        menu.addSeparator();
        QAction* deleteTrackAction = menu.addAction(QStringLiteral("删除整条轨道"));
        QAction* chosen = menu.exec(globalPos);
        if (!chosen) return;
        if (chosen == addAction) {
            addKeyAt(actionTag, property, frame);
        } else if (seqAction && chosen == seqAction) {
            generateSequenceFrames(actionTag, frame);
        } else if (chosen == deleteTrackAction) {
            if (editController_.removeAnimationTrack(actionTag, property)) {
                clearSelectedKeys();
                afterEdit(QStringLiteral("已删除轨道"));
            }
        }
    };
    trackView_->rowDoubleClicked = [this](long actionTag, const std::string& property,
                                          int frame) {
        addKeyAt(actionTag, property, frame);
    };
    trackView_->trackActivated = [this](long actionTag, const std::string&) {
        selectNodeForTrack(actionTag);
    };
    trackView_->deleteRequested = [this] { deleteSelectedKeys(); };
    trackView_->selectAllRequested = [this] { selectAllKeys(); };
    trackView_->copyRequested = [this] { copySelectedKeys(); };
    trackView_->pasteRequested = [this] { pasteKeys(); };
    trackView_->togglePlaybackRequested = [this] { togglePlayback(); };
    trackView_->stepRequested = [this](int delta) { stepPlayhead(delta); };
    trackView_->jumpKeyRequested = [this](int direction) { jumpKeyframe(direction); };
    trackView_->seekEdgeRequested = [this](int edge) {
        seekFrame(edge == 0 ? rangeStart_ : rangeEnd_);
    };
    trackView_->viewChanged = [this](double zoom) {
        zoomLabel_->setText(QStringLiteral("%1×").arg(zoom, 0, 'f', 1));
        syncViewScrollBar();
    };
    connect(viewScroll_, &QScrollBar::valueChanged, this, [this](int value) {
        if (syncingViewScroll_ || !trackView_) return;
        trackView_->setViewStart(value);
    });

    connect(zoomOutButton_, &QPushButton::clicked, this, [this] { trackView_->zoomOut(); });
    connect(zoomInButton_, &QPushButton::clicked, this, [this] { trackView_->zoomIn(); });
    connect(fitButton_, &QPushButton::clicked, this, [this] { trackView_->fitView(); });

    connect(newClipButton_, &QPushButton::clicked, this, &TimelinePanel::newClip);
    connect(renameClipButton_, &QPushButton::clicked, this, &TimelinePanel::renameClip);
    connect(deleteClipButton_, &QPushButton::clicked, this, &TimelinePanel::deleteClip);
    connect(keyButton_, &QPushButton::clicked, this, &TimelinePanel::keySelectedNodes);
    connect(curveButton_, &QPushButton::clicked, this, &TimelinePanel::editSelectedEasing);
    connect(valueButton_, &QPushButton::clicked, this, &TimelinePanel::editSelectedKeyValue);
    connect(deleteKeyButton_, &QPushButton::clicked, this,
            &TimelinePanel::deleteSelectedKeys);
    connect(collapseButton, &QPushButton::clicked, this, [this] {
        if (!trackView_) return;
        trackView_->toggleAllGroups();
        updateControls();
    });

    connect(durationSpin_, qOverload<int>(&QSpinBox::valueChanged), this, [this](int value) {
        if (updating_ || !doc_) return;
        if (editController_.setAnimationDuration(value)) {
            afterEdit(QStringLiteral("动画时长已设为 %1 帧").arg(value));
        }
    });
    connect(speedSpin_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            [this](double value) {
                if (updating_ || !doc_) return;
                if (editController_.setAnimationSpeed(static_cast<float>(value))) {
                    afterEdit(QStringLiteral("动画速度已设为 %1").arg(value));
                }
            });

    auto* keyShortcut = new QShortcut(QKeySequence(Qt::Key_K), this);
    keyShortcut->setContext(Qt::WidgetWithChildrenShortcut);
    connect(keyShortcut, &QShortcut::activated, this, &TimelinePanel::keySelectedNodes);

    updateControls();
}

const core::AnimationData& TimelinePanel::animation() const {
    static const core::AnimationData kEmpty;
    return doc_ ? doc_->session().animation() : kEmpty;
}

const core::AnimKeyRef* TimelinePanel::primarySelectedKey() const {
    return selectedKeys_.empty() ? nullptr : &selectedKeys_.back();
}

void TimelinePanel::clearSelectedKeys() {
    if (selectedKeys_.empty()) return;
    selectedKeys_.clear();
    updateControls();
}

void TimelinePanel::setDocument(EditorDocument* doc) {
    if (doc == doc_) {
        refresh();
        if (previewActive_) emit previewFrameRequested(currentFrame());
        return;
    }
    // The previous document may already be gone: closing a tab removes it from
    // the workspace before the views are asked to switch. stopPlayback() ->
    // updateControls() -> animation() dereferences doc_, so detach first instead
    // of reading a document the caller may have destroyed. refresh() below
    // installs the new document.
    doc_ = nullptr;
    stopPlayback();
    const bool wasPreviewing = previewActive_;
    previewActive_ = false;
    playFrame_ = 0.0;
    doc_ = doc;
    editController_.setDocument(doc);
    if (trackView_) trackView_->resetCollapsedGroups();
    clearSelectedKeys();
    clipboard_.clear();
    selectedClipName_.clear();
    clipSelectionInitialized_ = false;
    refresh();
    if (trackView_) trackView_->fitView();
    // Cocos Studio opens a file on its animation start frame. Nodes whose first
    // key hides them (alpha 0, VisibleForFrame false) stay hidden until the
    // playhead moves. A file with no timeline keeps the static node values.
    const bool canPreview = animation().present && !animation().tracks.empty();
    if (canPreview) {
        previewActive_ = true;
        emit previewFrameRequested(currentFrame());
        updateControls();
    } else if (wasPreviewing) {
        emit previewCleared();
    }
}

void TimelinePanel::refresh() {
    updating_ = true;

    const auto& anim = animation();
    clipCombo_->clear();

    // Keep a usable editing range even for legacy files whose <Animation Duration="0">
    // only holds static keys; writing a key past 0 bumps Duration in the document.
    const int allEnd = std::max(30, anim.duration);
    clipCombo_->addItem(QStringLiteral("全部动画 (0 - %1)").arg(allEnd),
                        QPoint(0, allEnd));

    int desiredIndex = 0;
    for (int i = 0; i < int(anim.clips.size()); ++i) {
        const auto& clip = anim.clips[static_cast<size_t>(i)];
        clipCombo_->addItem(QStringLiteral("%1 (%2 - %3)")
                                .arg(QString::fromStdString(clip.name))
                                .arg(clip.startIndex)
                                .arg(clip.endIndex),
                            QPoint(clip.startIndex, clip.endIndex));
        if (!selectedClipName_.empty() && clip.name == selectedClipName_) {
            desiredIndex = i + 1;
        } else if (!clipSelectionInitialized_ && !anim.activeName.empty() &&
                   clip.name == anim.activeName) {
            desiredIndex = i + 1;
        }
    }
    clipCombo_->setCurrentIndex(desiredIndex);
    clipSelectionInitialized_ = true;
    if (desiredIndex > 0 && desiredIndex - 1 < static_cast<int>(anim.clips.size())) {
        selectedClipName_ = anim.clips[static_cast<size_t>(desiredIndex - 1)].name;
    } else {
        selectedClipName_.clear();
    }

    applyClipRange();
    rebuildKeyFrames();

    durationSpin_->setValue(anim.present ? std::max(0, anim.duration) : 0);
    speedSpin_->setValue(anim.present && anim.speed > 0.0f ? anim.speed : 1.0f);

    if (!anim.present) playFrame_ = 0.0;
    rebuildTrackView();
    showFrame(int(std::lround(playFrame_)), false);

    updating_ = false;
    updateControls();

    if (previewActive_) {
        if (anim.present && !anim.tracks.empty()) {
            emit previewFrameRequested(currentFrame());
        } else {
            previewActive_ = false;
            emit previewCleared();
        }
    }
}

void TimelinePanel::applyClipRange() {
    const QPoint range = clipCombo_->currentData().toPoint();
    const int start = std::max(0, range.x());
    const int end = std::max(start, range.y());
    rangeStart_ = start;
    rangeEnd_ = end;
    frameSpin_->setRange(start, end);
    playFrame_ = std::clamp(playFrame_, double(start), double(end));
}

void TimelinePanel::rebuildKeyFrames() {
    keyFrames_.clear();
    const auto& anim = animation();
    if (anim.present) {
        for (int key : anim.keyFrames()) {
            if (key >= rangeStart_ && key <= rangeEnd_) keyFrames_.push_back(key);
        }
    }
}

void TimelinePanel::syncNodeSelection() {
    if (!trackView_) return;
    std::vector<long> tags;
    if (doc_ && doc_->hasSelection()) {
        std::vector<std::vector<int>> paths = doc_->selectionPaths();
        if (paths.empty()) paths.push_back(doc_->selectedPath());
        for (const auto& path : paths) {
            const core::SceneNode* node = doc_->session().nodeAt(path);
            if (node && node->actionTag != 0) tags.push_back(node->actionTag);
        }
    }
    // Only scroll when the node selection actually changed, so refreshes after
    // edits don't yank the view while the user works further down the list.
    const bool changed = tags != lastHighlightedNodes_;
    lastHighlightedNodes_ = tags;
    trackView_->setHighlightedNodes(tags);
    if (!changed || !trackScroll_) return;

    // Bring the node's tracks into view below the pinned ruler.
    int top = 0;
    int bottom = 0;
    if (!trackView_->highlightedRowSpan(&top, &bottom)) return;
    QScrollBar* bar = trackScroll_->verticalScrollBar();
    const int viewportHeight = trackScroll_->viewport()->height();
    const int rulerHeight = 20;
    const int visibleTop = bar->value() + rulerHeight;
    const int visibleBottom = bar->value() + viewportHeight;
    if (top >= visibleTop && bottom <= visibleBottom) return;
    bar->setValue(std::max(0, top - rulerHeight));
}

void TimelinePanel::rebuildTrackView() {
    const auto& anim = animation();
    std::vector<TimelineTrackView::RowView> rows;
    if (anim.present) {
        std::vector<const core::AnimTrack*> tracks;
        tracks.reserve(anim.tracks.size());
        for (const auto& track : anim.tracks) tracks.push_back(&track);
        std::sort(tracks.begin(), tracks.end(),
                  [](const core::AnimTrack* a, const core::AnimTrack* b) {
                      if (a->actionTag != b->actionTag) return a->actionTag < b->actionTag;
                      return propertyOrder(a->property) < propertyOrder(b->property);
                  });

        for (const core::AnimTrack* track : tracks) {
            const core::SceneNode* node =
                doc_ ? doc_->session().findByActionTag(track->actionTag) : nullptr;
            const QString nodeName = node ? QString::fromStdString(node->name)
                                          : QStringLiteral("ActionTag %1").arg(track->actionTag);

            // One foldable header per node, then its property tracks beneath it.
            if (rows.empty() || rows.back().actionTag != track->actionTag) {
                TimelineTrackView::RowView header;
                header.actionTag = track->actionTag;
                header.groupHeader = true;
                header.label = nodeName;
                rows.push_back(std::move(header));
            }

            TimelineTrackView::RowView row;
            row.actionTag = track->actionTag;
            row.property = track->property;
            row.label = propertyLabel(track->property);
            for (const auto& key : track->frames) {
                if (key.frameIndex < rangeStart_ || key.frameIndex > rangeEnd_) continue;
                row.keys.push_back({key.frameIndex, key.tween, key.easing.type});
            }
            rows.push_back(std::move(row));
        }
    }

    std::vector<core::AnimKeyRef> validSelection;
    for (const core::AnimKeyRef& ref : selectedKeys_) {
        if (ref.frame < rangeStart_ || ref.frame > rangeEnd_) continue;
        if (!anim.findKeyFrame(ref.actionTag, ref.property, ref.frame)) continue;
        validSelection.push_back(ref);
    }
    if (validSelection.size() != selectedKeys_.size()) {
        selectedKeys_ = std::move(validSelection);
    }

    trackView_->setData(std::move(rows), rangeStart_, rangeEnd_, currentFrame(),
                        selectedKeys_);
    syncNodeSelection();
}


} // namespace csdstudio::app
