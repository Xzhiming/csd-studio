#include "app/panels/TimelinePanel.h"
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

namespace {

constexpr int kTickIntervalMs = 16; // ~60 fps preview tick

QString propertyLabel(const std::string& property) {
    if (property == "Position") return QStringLiteral("位置");
    if (property == "Scale") return QStringLiteral("缩放");
    if (property == "RotationSkew") return QStringLiteral("旋转");
    if (property == "AnchorPoint") return QStringLiteral("锚点");
    if (property == "Alpha") return QStringLiteral("透明度");
    if (property == "CColor") return QStringLiteral("颜色");
    if (property == "VisibleForFrame") return QStringLiteral("可见");
    if (property == "ZOrder") return QStringLiteral("层级");
    if (property == "FileData") return QStringLiteral("资源");
    if (property == "FrameEvent") return QStringLiteral("事件");
    if (property == "ActionValue") return QStringLiteral("动作");
    if (property == "BlendFunc") return QStringLiteral("混合");
    return QString::fromStdString(property);
}

bool isCurveProperty(const std::string& property) {
    return property == "Position" || property == "Scale" ||
           property == "RotationSkew" || property == "AnchorPoint" ||
           property == "Alpha" || property == "ZOrder" ||
           property == "VisibleForFrame" || property == "CColor";
}

bool isEditableProperty(const std::string& property) {
    return isCurveProperty(property) || property == "FileData";
}

bool supportsFileDataTrack(const csdstudio::core::SceneNode* node) {
    return node && (node->ctype == "SpriteObjectData" || node->ctype == "ImageViewObjectData");
}

int propertyOrder(const std::string& property) {    if (property == "Position") return 0;
    if (property == "Scale") return 1;
    if (property == "RotationSkew") return 2;
    if (property == "AnchorPoint") return 3;
    if (property == "Alpha") return 4;
    if (property == "CColor") return 5;
    if (property == "VisibleForFrame") return 6;
    if (property == "ZOrder") return 7;
    if (property == "FileData") return 8;
    if (property == "FrameEvent") return 9;
    return 10;
}

bool samePoints(const std::vector<csdstudio::core::Vec2f>& a,
                const std::vector<csdstudio::core::Vec2f>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::fabs(a[i].x - b[i].x) > 1e-5f || std::fabs(a[i].y - b[i].y) > 1e-5f) {
            return false;
        }
    }
    return true;
}

} // namespace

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
            if (doc_->session().removeAnimationTrack(actionTag, property)) {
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
        if (doc_->session().setAnimationDuration(value)) {
            afterEdit(QStringLiteral("动画时长已设为 %1 帧").arg(value));
        }
    });
    connect(speedSpin_, qOverload<double>(&QDoubleSpinBox::valueChanged), this,
            [this](double value) {
                if (updating_ || !doc_) return;
                if (doc_->session().setAnimationSpeed(static_cast<float>(value))) {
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
    stopPlayback();
    const bool wasPreviewing = previewActive_;
    previewActive_ = false;
    playFrame_ = 0.0;
    doc_ = doc;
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

    if (specs.empty() || !doc_->session().setAnimationKeyFrames(specs, "Key Keyframes")) {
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
    if (!doc_->session().setAnimationKeyFrames(specs, "Add Track")) {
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
    if (tracks.empty() || !doc_->session().removeAnimationTracks(tracks)) return;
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
    if (specs.empty() || !doc_->session().setAnimationKeyFrames(specs, "Insert Keyframe")) {
        infoLabel_->setText(QStringLiteral("当前帧已是最新值，无需写入关键帧。"));
        return;
    }
    selectedKeys_ = {specs.front().ref};
    afterEdit(QStringLiteral("已在第 %1 帧插入关键帧").arg(frame));
}

void TimelinePanel::deleteSelectedKeys() {
    if (!doc_ || selectedKeys_.empty()) return;
    const std::vector<core::AnimKeyRef> keys = selectedKeys_;
    if (doc_->session().removeAnimationKeyFrames(keys)) {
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
    if (doc_->session().moveAnimationKeyFrames(keys, delta, true)) {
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

    if (!doc_->session().setAnimationKeyFrames(specs)) {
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
        changed = doc_->session().setAnimationKeyFramesTween(refs, dialog.tween()) || changed;
    }
    const bool pointsChanged =
        dialog.easingType() == -1 && !samePoints(dialog.points(), oldPoints);
    if (dialog.easingType() != oldType || pointsChanged) {
        changed = doc_->session().setAnimationKeyFramesEasing(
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
        if (doc_->session().setAnimationKeyFrameResource(ref.actionTag, property, ref.frame,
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
    auto& session = doc_->session();
    if (isVec) {
        changed = session.setAnimationKeyFrame(
            ref.actionTag, property, ref.frame,
            {static_cast<float>(spinX->value()), static_cast<float>(spinY->value())}, tween);
    } else if (isInt) {
        changed = session.setAnimationKeyFrameInt(ref.actionTag, property, ref.frame,
                                                  spinInt->value(), tween);
    } else if (isBool) {
        changed = session.setAnimationKeyFrameBool(ref.actionTag, property, ref.frame,
                                                   check->isChecked(), tween);
    } else if (isColor) {
        const core::ColorRGBA color{
            static_cast<uint8_t>(colorSpins[0]->value()),
            static_cast<uint8_t>(colorSpins[1]->value()),
            static_cast<uint8_t>(colorSpins[2]->value()),
            static_cast<uint8_t>(colorSpins[3]->value())};
        changed = session.setAnimationKeyFrameColor(ref.actionTag, property, ref.frame, color,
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
        doc_->session().removeAnimationTrack(actionTag, "FileData");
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

    if (!doc_->session().setAnimationKeyFrames(specs, "Generate Sequence Frames")) {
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
        if (doc_->session().setAnimationKeyFramesTween(selectedKeys_, !key->tween)) {
            afterEdit(QStringLiteral("已切换补间"));
        }
    } else if (chosen == copyAction) {
        copySelectedKeys();
    } else if (chosen == pasteAction) {
        pasteKeys();
    } else if (chosen == deleteAction) {
        deleteSelectedKeys();
    } else if (chosen == deleteTrackAction) {
        if (doc_->session().removeAnimationTrack(primary->actionTag, primary->property)) {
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
    if (doc_->session().renameAnimationClip(selectedClipName_, newName)) {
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
    if (doc_->session().addAnimationClip(name.trimmed().toStdString(), 0, end)) {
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
    if (doc_->session().removeAnimationClip(selectedClipName_)) {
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
