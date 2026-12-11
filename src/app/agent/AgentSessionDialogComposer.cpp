#include "app/agent/AgentSessionDialog.h"

#include <QAction>
#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDoubleSpinBox>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QImage>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPixmap>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollBar>
#include <QSettings>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTime>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include "app/DragDrop.h"
#include "app/ImageViewerDialog.h"
#include "app/agent/AgentActivity.h"
#include "app/agent/AgentBridge.h"
#include "app/agent/AgentBridgeSupport.h"
#include "app/agent/AgentConversationView.h"
#include "app/agent/AgentEnvCheck.h"
#include "app/agent/AgentHistoryDialog.h"
#include "app/agent/AgentHost.h"
#include "app/agent/AgentLauncher.h"
#include "app/agent/AgentPromptImages.h"
#include "app/agent/AgentScreenshotAnnotator.h"
#include "app/agent/AgentSessionExport.h"
#include "app/agent/AgentUsageStats.h"
#include "app/agent/AgentSkills.h"
#include "app/agent/AgentSkillsDialog.h"
#include "app/agent/AgentTranscriptStore.h"
#include "app/agent/BuiltinAgent.h"
#include "app/agent/AgentKeyStore.h"
#include "app/agent/LiveContext.h"
#include "core/command/TurnManager.h"
#include "app/agent/AgentSessionDialogSupport.h"
#include "app/agent/AgentBridgeSupport.h"
#include "app/agent/AgentSessionExport.h"
#include "app/agent/AgentUsageStats.h"
#include "app/agent/AgentTranscriptStore.h"
#include "app/agent/AgentConversationView.h"
#include "app/agent/AgentHistoryDialog.h"
#include "app/agent/AgentPromptImages.h"
#include "app/agent/AgentScreenshotAnnotator.h"
#include "app/agent/AgentLauncher.h"
#include "app/DragDrop.h"
#include "app/ImageViewerDialog.h"

#include <algorithm>

namespace csdstudio::app::agent {

using namespace detail;

void AgentSessionDialog::dragEnterEvent(QDragEnterEvent* event) {
    if (!agentRunning() && mimeHasAttachableImage(event->mimeData())) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        return;
    }
    QWidget::dragEnterEvent(event);
}

void AgentSessionDialog::dragMoveEvent(QDragMoveEvent* event) {
    if (!agentRunning() && mimeHasAttachableImage(event->mimeData())) {
        event->setDropAction(Qt::CopyAction);
        event->accept();
        return;
    }
    QWidget::dragMoveEvent(event);
}

void AgentSessionDialog::dropEvent(QDropEvent* event) {
    const QMimeData* mime = event->mimeData();
    if (agentRunning() || !mimeHasAttachableImage(mime)) {
        QWidget::dropEvent(event);
        return;
    }
    event->setDropAction(Qt::CopyAction);
    event->accept();
    if (mime->hasImage()) {
        // Browsers and screenshot tools often supply pixels without a file.
        const QImage image = qvariant_cast<QImage>(mime->imageData());
        if (!image.isNull()) {
            addImageAttachment(image, QStringLiteral("拖入的图片"));
            return;
        }
    }
    for (const QString& path : localResourcePathsFromMime(mime)) {
        if (!QFileInfo(path).isFile() || !isImageFilePath(path)) continue;
        addImageAttachment(QImage(path), QFileInfo(path).fileName());
    }
}

void AgentSessionDialog::chooseImageAttachments() {
    const QStringList paths = QFileDialog::getOpenFileNames(
        this, QStringLiteral("添加图片附件"), QString(),
        QStringLiteral("图片 (*.png *.jpg *.jpeg *.webp *.bmp);;所有文件 (*)"));
    for (const QString& path : paths) {
        addImageAttachment(QImage(path), QFileInfo(path).fileName());
    }
}

void AgentSessionDialog::pasteImageAttachment() {
    const QMimeData* mime = QGuiApplication::clipboard()->mimeData();
    if (!mime || !mime->hasImage()) {
        appendLog(QStringLiteral("[%1] 剪贴板里没有图片。").arg(timestamp()));
        return;
    }
    addImageAttachment(qvariant_cast<QImage>(mime->imageData()),
                       QStringLiteral("剪贴板图片"));
}

bool AgentSessionDialog::addImageAttachment(const QImage& image,
                                            const QString& name) {
    // Guard the paste/drop paths: the buttons are disabled while a turn runs,
    // but Cmd/Ctrl+V and a drop event bypass them.
    if (agentRunning()) {
        appendLog(QStringLiteral("[%1] Agent 运行中，结束后再添加图片。").arg(timestamp()));
        return false;
    }
    if (image.isNull()) {
        appendLog(QStringLiteral("[%1] 无法读取图片「%2」。").arg(timestamp(), name));
        return false;
    }
    if (promptImages_.size() >= kMaxPromptImages) {
        appendLog(QStringLiteral("[%1] 最多附加 %2 张图片。")
                      .arg(timestamp())
                      .arg(kMaxPromptImages));
        return false;
    }
    QString mimeType;
    const QByteArray data = encodePromptImage(image, &mimeType);
    if (data.isEmpty()) {
        appendLog(QStringLiteral("[%1] 图片「%2」无法编码或压缩后仍超过单张上限，未添加。")
                      .arg(timestamp(), name));
        return false;
    }
    BuiltinAgent::PromptImage attachment;
    attachment.data = data;
    attachment.mimeType = mimeType;
    attachment.name = name.isEmpty() ? QStringLiteral("图片") : name;
    promptImages_.append(attachment);
    refreshAttachmentUi();
    appendLog(QStringLiteral("[%1] 已附加图片「%2」（%3 KB，%4）。")
                  .arg(timestamp(), attachment.name)
                  .arg(static_cast<qint64>(data.size()) / 1024)
                  .arg(mimeType));
    return true;
}

void AgentSessionDialog::removeImageAttachment(int index) {
    if (index < 0 || index >= promptImages_.size()) return;
    promptImages_.removeAt(index);
    refreshAttachmentUi();
}

bool AgentSessionDialog::replaceImageAttachment(int index, const QImage& image) {
    if (agentRunning()) {
        appendLog(QStringLiteral("[%1] Agent 运行中，结束后再修改图片。").arg(timestamp()));
        return false;
    }
    if (index < 0 || index >= promptImages_.size() || image.isNull()) return false;
    QString mimeType;
    const QByteArray data = encodePromptImage(image, &mimeType);
    if (data.isEmpty()) {
        appendLog(QStringLiteral("[%1] 标注后的图片「%2」无法编码或超过单张上限，未更新。")
                      .arg(timestamp(), promptImages_.at(index).name));
        return false;
    }
    promptImages_[index].data = data;
    promptImages_[index].mimeType = mimeType;
    refreshAttachmentUi();
    appendLog(QStringLiteral("[%1] 已更新标注图片「%2」（%3 KB，%4）。")
                  .arg(timestamp(), promptImages_.at(index).name)
                  .arg(static_cast<qint64>(data.size()) / 1024)
                  .arg(mimeType));
    return true;
}

void AgentSessionDialog::annotateImageAttachment(int index) {
    if (agentRunning()) {
        appendLog(QStringLiteral("[%1] Agent 运行中，结束后再标注图片。").arg(timestamp()));
        return;
    }
    if (index < 0 || index >= promptImages_.size()) return;
    const BuiltinAgent::PromptImage current = promptImages_.at(index);
    const QImage image = QImage::fromData(current.data);
    if (image.isNull()) {
        appendLog(QStringLiteral("[%1] 无法读取图片「%2」。").arg(timestamp(), current.name));
        return;
    }
    const auto annotated = ScreenshotAnnotatorDialog::annotateImage(
        image, QStringLiteral("标注：%1").arg(current.name), this);
    if (!annotated.has_value()) return;
    replaceImageAttachment(index, *annotated);
}

void AgentSessionDialog::captureScreenAttachment() {
    if (agentRunning()) {
        appendLog(QStringLiteral("[%1] Agent 运行中，结束后再截图。").arg(timestamp()));
        return;
    }
    if (activeCapture_) {
        appendLog(QStringLiteral("[%1] 已有截图正在进行中。").arg(timestamp()));
        return;
    }
    if (promptImages_.size() >= kMaxPromptImages) {
        appendLog(QStringLiteral("[%1] 最多附加 %2 张图片。")
                      .arg(timestamp())
                      .arg(kMaxPromptImages));
        return;
    }
    QPointer<AgentSessionDialog> self(this);
    activeCapture_ = startInteractiveScreenCapture(
        this, [self](const QImage& image, const QString& error) {
            if (!self) return;
            self->activeCapture_.clear();
            self->refreshAttachmentUi();
            if (!error.isEmpty()) {
                self->appendLog(
                    QStringLiteral("[%1] 屏幕截图失败：%2").arg(timestamp(), error));
                return;
            }
            if (image.isNull()) {
                // User pressed Esc or right-clicked to cancel.
                return;
            }
            if (QWidget* top = self->window()) {
                top->raise();
                top->activateWindow();
            }
            self->addImageAttachment(image, QStringLiteral("屏幕截图"));
        });
    refreshAttachmentUi();
}

void AgentSessionDialog::clearImageAttachments() {
    if (promptImages_.isEmpty()) return;
    promptImages_.clear();
    refreshAttachmentUi();
}

void AgentSessionDialog::applyDesignToUiWorkflow() {
    if (agentRunning()) {
        appendLog(QStringLiteral("[%1] Agent 运行中，结束后再使用设计图工作流。")
                      .arg(timestamp()));
        return;
    }
    int imageCount = 0;
    QString imagePath;
    bool stagedImages = false;
    if (!promptImages_.isEmpty()) {
        // Attachments work in both runtimes; a CLI turn stages them as files, so
        // the template points at "the paths at the end of this message".
        imageCount = static_cast<int>(promptImages_.size());
        stagedImages = !builtinMode();
    } else if (builtinMode()) {
        // The workflow starts from a picture: open the picker first, and only
        // proceed when the user actually chose one.
        chooseImageAttachments();
        if (promptImages_.isEmpty()) {
            appendLog(QStringLiteral("[%1] 请先添加设计图，再生成搭建指令。")
                          .arg(timestamp()));
            return;
        }
        imageCount = static_cast<int>(promptImages_.size());
    } else {
        // Nothing attached: point the CLI at a project file that
        // read_asset_image can open instead.
        bool ok = false;
        imagePath = QInputDialog::getText(
                        this, QStringLiteral("设计图 → UI"),
                        QStringLiteral("工程内设计图路径（相对资源根，例如 "
                                       "images/design.png；可留空）："),
                        QLineEdit::Normal, QString(), &ok)
                        .trimmed();
        if (!ok) return;
    }
    const QString current = promptEdit_->toPlainText().trimmed();
    const QString defaultText = QStringLiteral("总结当前工程，不要修改任何内容。");
    if (!current.isEmpty() && current != defaultText) {
        // Do not silently throw away a drafted instruction.
        const auto choice = QMessageBox::question(
            this, QStringLiteral("设计图 → UI"),
            QStringLiteral("指令框已有内容，是否替换为设计图模板？"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (choice != QMessageBox::Yes) return;
    }
    const QString docId = bridge_ ? bridge_->activeDocId() : QString();
    promptEdit_->setPlainText(
        designToUiPromptTemplate(docId, imageCount, imagePath, stagedImages));
    promptEdit_->setFocus();
    const QString source =
        !imagePath.isEmpty()
            ? QStringLiteral("设计图 %1").arg(imagePath)
        : stagedImages
            ? QStringLiteral("附图 %1 张（CLI 暂存）").arg(imageCount)
            : QStringLiteral("附图 %1 张").arg(imageCount);
    appendLog(QStringLiteral("[%1] 已填入设计图模板（%2，%3）。")
                  .arg(timestamp(),
                       docId.isEmpty() ? QStringLiteral("当前活动文档") : docId,
                       source));
}

void AgentSessionDialog::updateSendState() {
    if (!sendButton_) return;
    const bool hasText =
        promptEdit_ && !promptEdit_->toPlainText().trimmed().isEmpty();
    sendButton_->setEnabled(!agentRunning() && (hasText || !promptImages_.isEmpty()));
}

void AgentSessionDialog::refreshAttachmentUi() {
    if (!attachmentsLabel_) return;
    // The row is shared by both runtimes, so the only reason to disable it is a
    // run in progress.
    const bool canAttach = !agentRunning();
    if (addImageButton_) addImageButton_->setEnabled(canAttach);
    if (captureButton_) captureButton_->setEnabled(canAttach && !activeCapture_);
    if (pasteImageButton_) pasteImageButton_->setEnabled(canAttach);
    if (clearImagesButton_) {
        clearImagesButton_->setEnabled(canAttach && !promptImages_.isEmpty());
    }

    // Rebuild the thumbnail strip from the attachment list. The widgets are
    // recreated instead of patched so the × always removes the right index.
    if (attachmentThumbs_) {
        while (QLayoutItem* item = attachmentThumbs_->takeAt(0)) {
            if (QWidget* widget = item->widget()) {
                widget->hide();
                widget->deleteLater();
            }
            delete item;
        }
        // Large enough to recognise the picture at a glance; clicking opens the
        // full-size viewer (the panel itself is too narrow to show it inline).
        constexpr int kThumbSize = 88;
        constexpr int kPreviewSize = kThumbSize - 8;
        const int count = static_cast<int>(promptImages_.size());
        for (int i = 0; i < count; ++i) {
            const BuiltinAgent::PromptImage& attachment = promptImages_.at(i);
            auto* card = new QFrame(attachmentStrip_);
            card->setObjectName(QStringLiteral("attachmentThumb"));
            card->setFixedSize(kThumbSize, kThumbSize);
            auto* preview = new QToolButton(card);
            preview->setObjectName(QStringLiteral("thumbPreview"));
            preview->setToolButtonStyle(Qt::ToolButtonIconOnly);
            preview->setIconSize(QSize(kPreviewSize - 4, kPreviewSize - 4));
            preview->setGeometry(4, 4, kPreviewSize, kPreviewSize);
            const QImage image = QImage::fromData(attachment.data);
            if (image.isNull()) {
                preview->setText(QStringLiteral("?"));
                preview->setEnabled(false);
            } else {
                preview->setIcon(QIcon(QPixmap::fromImage(
                    image.scaled(kPreviewSize - 4, kPreviewSize - 4,
                                 Qt::KeepAspectRatio, Qt::SmoothTransformation))));
            }
            preview->setCursor(Qt::PointingHandCursor);
            preview->setToolTip(QStringLiteral("%1（%2）\n点击查看大图")
                                    .arg(attachment.name, attachment.mimeType));
            // Right-click gives the same actions as the viewer, including copy:
            // a screenshot is often re-used outside the app.
            preview->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(preview, &QToolButton::customContextMenuRequested, this,
                    [this, i, preview](const QPoint& pos) {
                        if (i < 0 || i >= promptImages_.size()) return;
                        QMenu menu(preview);
                        menu.addAction(QStringLiteral("复制图片"), this, [this, i]() {
                            if (i < 0 || i >= promptImages_.size()) return;
                            const QImage image =
                                QImage::fromData(promptImages_.at(i).data);
                            if (!image.isNull()) {
                                QGuiApplication::clipboard()->setImage(image);
                            }
                        });
                        menu.addAction(QStringLiteral("查看大图"), preview,
                                       &QToolButton::click);
                        menu.addAction(QStringLiteral("标注 / 裁剪"), this,
                                       [this, i]() { annotateImageAttachment(i); });
                        menu.addSeparator();
                        menu.addAction(QStringLiteral("移除"), this,
                                       [this, i]() { removeImageAttachment(i); });
                        menu.exec(preview->mapToGlobal(pos));
                    });
            connect(preview, &QToolButton::clicked, this, [this, i]() {
                if (i < 0 || i >= promptImages_.size()) return;
                const BuiltinAgent::PromptImage& current = promptImages_.at(i);
                const QImage full = QImage::fromData(current.data);
                if (full.isNull()) return;
                // Hash the bytes so a replaced attachment at the same index opens
                // its own viewer instead of raising a stale window.
                const QString digest = QString::fromLatin1(
                    QCryptographicHash::hash(current.data, QCryptographicHash::Sha1)
                        .toHex()
                        .left(12));
                showImagePreview(
                    full, current.name,
                    QStringLiteral("Agent 附件 · %1 · %2 KB")
                        .arg(current.mimeType)
                        .arg(static_cast<qint64>(current.data.size()) / 1024),
                    QStringLiteral("agent-attachment:%1:%2").arg(current.name, digest),
                    this);
            });
            auto* remove = new QToolButton(card);
            remove->setText(QStringLiteral("×"));
            remove->setObjectName(QStringLiteral("thumbRemove"));
            remove->setToolTip(QStringLiteral("移除这张图片"));
            remove->setCursor(Qt::PointingHandCursor);
            remove->setFixedSize(18, 18);
            remove->move(kThumbSize - 18, 0);
            connect(remove, &QToolButton::clicked, this,
                    [this, i]() { removeImageAttachment(i); });

            auto* annotate = new QToolButton(card);
            annotate->setText(QStringLiteral("标"));
            annotate->setObjectName(QStringLiteral("thumbAnnotate"));
            annotate->setToolTip(QStringLiteral("标注 / 裁剪这张图片"));
            annotate->setCursor(Qt::PointingHandCursor);
            annotate->setFixedSize(22, 18);
            annotate->move(kThumbSize - 22, kThumbSize - 18);
            annotate->setEnabled(canAttach && !image.isNull());
            connect(annotate, &QToolButton::clicked, this,
                    [this, i]() { annotateImageAttachment(i); });

            attachmentThumbs_->addWidget(card, 0, Qt::AlignLeft);
        }
        attachmentThumbs_->addStretch(1);
        attachmentStrip_->setVisible(count > 0);
    }

    if (promptImages_.isEmpty()) {
        // The thumbnails and button tooltips carry the details; an empty "无"
        // label would only add noise.
        attachmentsLabel_->clear();
        attachmentsLabel_->setVisible(false);
        updateSendState();
        return;
    }
    attachmentsLabel_->setText(
        QStringLiteral("%1 张").arg(static_cast<int>(promptImages_.size())));
    attachmentsLabel_->setVisible(true);
    updateSendState();
}

} // namespace csdstudio::app::agent
