#include "app/agent/AgentHistoryDialog.h"

#include <QAbstractItemView>
#include <QDate>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QTime>
#include <QTimeZone>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QVector>

#include <utility>

#include "app/agent/AgentTranscriptStore.h"
#include "app/agent/AgentUsageStats.h"

namespace csdstudio::app::agent {

namespace {

constexpr int kMaxHistorySessions = 100;
constexpr int kTitleRole = Qt::UserRole + 1;
constexpr int kSearchRole = Qt::UserRole + 2;
// Index into entries_, so filtering can reach the full usage record even if
// the tree is ever sorted.
constexpr int kEntryRole = Qt::UserRole + 2;
// 时间 / 会话 / 状态 / 条数 / 用量 / 费用
constexpr int kColumnCount = 6;

struct HistoryEntry {
    QString sessionDir;
    QString title;
    QString firstUserText;
    // Conversation body, for full-text search in the picker.
    QString searchText;
    QString timeText;
    QString statusText;
    QString reason;
    SessionUsage usage;
    int entryCount = 0;
    bool canContinue = false;
    bool currentSession = false;
    bool protectedSession = false;
};

QString fallbackTimeText(const QString& sessionDir) {
    const QString name = QFileInfo(sessionDir).fileName();
    const QString stamp = name.section(QLatin1Char('-'), 1, 2);
    if (stamp.isEmpty()) return name;
    const QDate date = QDate::fromString(stamp.left(8), QStringLiteral("yyyyMMdd"));
    const QTime time = QTime::fromString(stamp.mid(9), QStringLiteral("HHmmss"));
    if (!date.isValid() || !time.isValid()) return stamp;
    const QDateTime when(date, time, QTimeZone::UTC);
    return when.toLocalTime().toString(QStringLiteral("MM-dd HH:mm"));
}

class HistoryDialog : public QDialog {
public:
    HistoryDialog(QWidget* parent, QString auditDirectory, QString projectRoot,
                  QString sessionPrefix, QString toolFingerprint,
                  QString currentSessionDir, QStringList protectedDirs)
        : QDialog(parent),
          auditDirectory_(std::move(auditDirectory)),
          projectRoot_(std::move(projectRoot)),
          sessionPrefix_(std::move(sessionPrefix)),
          toolFingerprint_(std::move(toolFingerprint)),
          currentSessionDir_(std::move(currentSessionDir)),
          protectedDirs_(std::move(protectedDirs)) {
        setWindowTitle(QStringLiteral("历史会话"));
        setMinimumSize(820, 460);
        resize(940, 540);

        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(16, 14, 16, 14);
        layout->setSpacing(10);

        search_ = new QLineEdit(this);
        search_->setClearButtonEnabled(true);
        search_->setPlaceholderText(
            QStringLiteral("搜索标题、对话正文、时间、状态、用量或会话 id…"));
        layout->addWidget(search_);

        tree_ = new QTreeWidget(this);
        tree_->setRootIsDecorated(false);
        tree_->setAlternatingRowColors(true);
        tree_->setUniformRowHeights(true);
        tree_->setSelectionMode(QAbstractItemView::SingleSelection);
        tree_->setHeaderLabels(
            {QStringLiteral("时间"), QStringLiteral("会话"),
             QStringLiteral("状态"), QStringLiteral("条数"),
             QStringLiteral("用量（入/出）"), QStringLiteral("费用")});
        tree_->header()->setSectionResizeMode(1, QHeaderView::Stretch);
        tree_->header()->resizeSection(0, 96);
        tree_->header()->resizeSection(2, 140);
        tree_->header()->resizeSection(3, 60);
        tree_->header()->resizeSection(4, 116);
        tree_->header()->resizeSection(5, 96);
        layout->addWidget(tree_, 1);

        emptyLabel_ = new QLabel(QStringLiteral("没有匹配的会话。"), this);
        emptyLabel_->setAlignment(Qt::AlignCenter);
        emptyLabel_->setObjectName(QStringLiteral("mutedLabel"));
        layout->addWidget(emptyLabel_);

        summaryLabel_ = new QLabel(this);
        summaryLabel_->setObjectName(QStringLiteral("mutedLabel"));
        summaryLabel_->setTextFormat(Qt::PlainText);
        summaryLabel_->setWordWrap(true);
        summaryLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        layout->addWidget(summaryLabel_);

        auto* buttons = new QHBoxLayout();
        buttons->setSpacing(8);
        continueButton_ = new QPushButton(QStringLiteral("继续此会话"), this);
        continueButton_->setDefault(true);
        replayButton_ = new QPushButton(QStringLiteral("仅回看"), this);
        renameButton_ = new QPushButton(QStringLiteral("重命名"), this);
        deleteButton_ = new QPushButton(QStringLiteral("删除"), this);
        clearButton_ = new QPushButton(QStringLiteral("清空本工程会话"), this);
        auto* closeButton = new QPushButton(QStringLiteral("关闭"), this);
        buttons->addWidget(continueButton_);
        buttons->addWidget(replayButton_);
        buttons->addWidget(renameButton_);
        buttons->addWidget(deleteButton_);
        buttons->addStretch(1);
        buttons->addWidget(clearButton_);
        buttons->addWidget(closeButton);
        layout->addLayout(buttons);

        connect(search_, &QLineEdit::textChanged, this,
                [this](const QString&) { applyFilter(); });
        connect(tree_, &QTreeWidget::itemSelectionChanged, this,
                [this] { updateButtons(); });
        connect(tree_, &QTreeWidget::itemDoubleClicked, this,
                [this](QTreeWidgetItem*, int) { activateSelected(); });
        connect(continueButton_, &QPushButton::clicked, this, [this] {
            acceptAction(AgentHistoryResult::Action::Continue);
        });
        connect(replayButton_, &QPushButton::clicked, this, [this] {
            acceptAction(AgentHistoryResult::Action::Replay);
        });
        connect(renameButton_, &QPushButton::clicked, this,
                [this] { renameSelected(); });
        connect(deleteButton_, &QPushButton::clicked, this,
                [this] { deleteSelected(); });
        connect(clearButton_, &QPushButton::clicked, this,
                [this] { clearAllSessions(); });
        connect(closeButton, &QPushButton::clicked, this, &QDialog::reject);

        reload();
    }

    const AgentHistoryResult& result() const { return result_; }

private:
    const HistoryEntry* selectedEntry() const {
        const QTreeWidgetItem* item = tree_->currentItem();
        if (!item) return nullptr;
        const QString dir = item->data(0, Qt::UserRole).toString();
        for (const HistoryEntry& entry : entries_) {
            if (entry.sessionDir == dir) return &entry;
        }
        return nullptr;
    }

    void reload(const QString& selectDir = QString()) {
        const QString preferred =
            selectDir.isEmpty()
                ? (selectedEntry() ? selectedEntry()->sessionDir : QString())
                : selectDir;
        entries_.clear();

        const QStringList dirs = AgentTranscriptStore::transcriptSessionDirs(
            auditDirectory_, kMaxHistorySessions, sessionPrefix_);
        for (const QString& dir : dirs) {
            bool metaFound = false;
            const QJsonObject meta = AgentTranscriptStore::loadSessionMeta(dir, &metaFound);
            const AgentTranscriptStore::SessionSummary summary =
                AgentTranscriptStore::sessionSummary(dir);

            HistoryEntry entry;
            entry.sessionDir = dir;
            entry.firstUserText = summary.firstUserText;
            entry.searchText = summary.searchText;
            entry.entryCount = summary.entryCount;
            entry.usage = sessionUsageFromMeta(meta);
            entry.timeText = summary.updatedAt.isValid()
                                 ? summary.updatedAt.toLocalTime().toString(
                                       QStringLiteral("MM-dd HH:mm"))
                                 : fallbackTimeText(dir);
            const QString customTitle =
                meta.value(QStringLiteral("title")).toString().trimmed();
            entry.title = !customTitle.isEmpty()
                              ? customTitle
                              : (entry.firstUserText.isEmpty()
                                     ? QStringLiteral("（无用户指令）")
                                     : entry.firstUserText);

            QString reason;
            entry.canContinue =
                metaFound && AgentTranscriptStore::canResumeSession(
                                 meta, projectRoot_, toolFingerprint_, &reason, dir);
            if (!metaFound) reason = QStringLiteral("没有会话元数据");
            entry.reason = reason;
            entry.currentSession =
                !currentSessionDir_.isEmpty() && dir == currentSessionDir_;
            entry.protectedSession = protectedDirs_.contains(dir);
            if (entry.currentSession) {
                entry.statusText =
                    entry.canContinue ? QStringLiteral("当前会话")
                                      : QStringLiteral("当前会话 · 仅回看");
            } else if (entry.protectedSession) {
                entry.statusText =
                    entry.canContinue
                        ? QStringLiteral("已打开 · 可继续")
                        : QStringLiteral("已打开 · 仅回看");
            } else {
                entry.statusText = entry.canContinue ? QStringLiteral("可继续")
                                                     : QStringLiteral("仅回看");
            }
            entries_.append(entry);
        }

        rebuild();
        selectSession(preferred);
    }

    void rebuild() {
        tree_->clear();
        for (int index = 0; index < entries_.size(); ++index) {
            const HistoryEntry& entry = entries_[index];
            auto* item = new QTreeWidgetItem(tree_);
            item->setText(0, entry.timeText);
            item->setText(1, entry.title);
            item->setText(2, entry.statusText);
            item->setText(3, QStringLiteral("%1 条").arg(entry.entryCount));
            item->setText(4, sessionTokensText(entry.usage));
            item->setText(5, sessionCostText(entry.usage));
            item->setData(0, Qt::UserRole, entry.sessionDir);
            // Keep the usage lookup explicit instead of assuming row order
            // matches entries_; sorting the tree would break that assumption.
            item->setData(0, kEntryRole, index);
            item->setData(0, kTitleRole,
                          entry.firstUserText + QLatin1Char('\n') + entry.reason);
            item->setData(0, kSearchRole, entry.searchText);
            // Numbers read better right-aligned in a fixed-width column.
            for (int column = 3; column < kColumnCount; ++column) {
                item->setTextAlignment(column, Qt::AlignRight | Qt::AlignVCenter);
            }
            QString tip = entry.firstUserText;
            if (!tip.isEmpty()) tip += QLatin1Char('\n');
            tip += QFileInfo(entry.sessionDir).fileName();
            if (entry.usage.hasUsage) {
                tip += QLatin1Char('\n') + sessionUsageDetail(entry.usage);
            }
            if (!entry.canContinue && !entry.reason.isEmpty()) {
                tip += QLatin1Char('\n') + entry.reason;
            }
            for (int column = 0; column < kColumnCount; ++column) {
                item->setToolTip(column, tip);
            }
        }
        applyFilter();
    }

    void applyFilter() {
        const QString needle = search_->text().trimmed();
        bool visible = false;
        QTreeWidgetItem* firstVisible = nullptr;
        // Totals follow the visible rows, so a search narrows the money and
        // token counts together with the list instead of leaving a footer that
        // describes rows the user cannot see.
        QVector<SessionUsage> visibleUsages;
        visibleUsages.reserve(entries_.size());
        for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
            QTreeWidgetItem* item = tree_->topLevelItem(i);
            bool match = needle.isEmpty();
            if (!match) {
                for (int column = 0; column < kColumnCount && !match; ++column) {
                    match = item->text(column).contains(needle, Qt::CaseInsensitive);
                }
                if (!match) {
                    match = item->data(0, Qt::UserRole)
                                .toString()
                                .contains(needle, Qt::CaseInsensitive);
                }
                if (!match) {
                    match = item->data(0, kTitleRole)
                                .toString()
                                .contains(needle, Qt::CaseInsensitive);
                }
                if (!match) {
                    match = item->data(0, kSearchRole)
                                .toString()
                                .contains(needle, Qt::CaseInsensitive);
                }
            }
            item->setHidden(!match);
            if (match) {
                visible = true;
                if (!firstVisible) firstVisible = item;
                const int entryIndex = item->data(0, kEntryRole).toInt();
                if (entryIndex >= 0 && entryIndex < entries_.size()) {
                    visibleUsages.append(entries_[entryIndex].usage);
                }
            }
        }
        // With no sessions at all the empty label already says so; a second
        // "暂无会话。" line would just repeat it.
        summaryLabel_->setVisible(!entries_.isEmpty());
        summaryLabel_->setText(usageSummaryText(
            aggregateUsage(visibleUsages), entries_.size(),
            kMaxHistorySessions));
        emptyLabel_->setVisible(!visible);
        if (!visible) {
            tree_->setCurrentItem(nullptr);
        } else if (!tree_->currentItem() || tree_->currentItem()->isHidden()) {
            tree_->setCurrentItem(firstVisible);
        }
        updateButtons();
    }

    void selectSession(const QString& sessionDir) {
        if (tree_->topLevelItemCount() == 0) return;
        QTreeWidgetItem* firstVisible = nullptr;
        for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
            QTreeWidgetItem* item = tree_->topLevelItem(i);
            if (item->isHidden()) continue;
            if (!firstVisible) firstVisible = item;
            if (!sessionDir.isEmpty() &&
                item->data(0, Qt::UserRole).toString() == sessionDir) {
                tree_->setCurrentItem(item);
                return;
            }
        }
        if (firstVisible) tree_->setCurrentItem(firstVisible);
    }

    void updateButtons() {
        const HistoryEntry* entry = selectedEntry();
        const bool has = entry != nullptr;
        continueButton_->setEnabled(has && entry->canContinue && !entry->currentSession);
        continueButton_->setToolTip(
            has && entry->currentSession
                ? QStringLiteral("这个会话已经打开。")
                : QStringLiteral("用 --resume 接续该会话，下一轮继续原上下文。"));
        replayButton_->setEnabled(has);
        renameButton_->setEnabled(has);
        deleteButton_->setEnabled(has && !entry->protectedSession);
        deleteButton_->setToolTip(
            has && entry->protectedSession
                ? QStringLiteral("当前打开或回看的会话不能从历史里删除。")
                : QStringLiteral("删除会话记录、Review 与元数据，无法恢复。"));
        clearButton_->setToolTip(
            QStringLiteral("删除本工程的全部会话记录（当前打开或回看的会话除外）。"));
    }

    void activateSelected() {
        const HistoryEntry* entry = selectedEntry();
        if (!entry) return;
        acceptAction(entry->canContinue && !entry->currentSession
                        ? AgentHistoryResult::Action::Continue
                        : AgentHistoryResult::Action::Replay);
    }

    void acceptAction(AgentHistoryResult::Action action) {
        const HistoryEntry* entry = selectedEntry();
        if (!entry || entry->sessionDir.isEmpty()) return;
        if (action == AgentHistoryResult::Action::Continue &&
            (!entry->canContinue || entry->currentSession)) {
            return;
        }
        result_.action = action;
        result_.sessionDir = entry->sessionDir;
        accept();
    }

    void renameSelected() {
        const HistoryEntry* entry = selectedEntry();
        if (!entry) return;
        bool ok = false;
        const QString currentTitle =
            entry->title == QStringLiteral("（无用户指令）") ? QString()
                                                           : entry->title;
        const QString text = QInputDialog::getText(
            this, QStringLiteral("重命名会话"),
            QStringLiteral("会话标题（留空恢复为默认）："), QLineEdit::Normal,
            currentTitle, &ok);
        if (!ok) return;

        const QString dir = entry->sessionDir;
        bool metaFound = false;
        QJsonObject meta = AgentTranscriptStore::loadSessionMeta(dir, &metaFound);
        if (!metaFound) meta = QJsonObject();
        // Keep the key even when empty: an explicit clear must not be mistaken
        // for "no title yet" and re-inherit the restored session's title.
        meta.insert(QStringLiteral("title"), text.trimmed().left(80));
        AgentTranscriptStore::saveSessionMeta(dir, meta);
        reload(dir);
    }

    void deleteSelected() {
        const HistoryEntry* entry = selectedEntry();
        if (!entry || entry->protectedSession) return;

        QMessageBox box(this);
        box.setWindowTitle(QStringLiteral("删除会话"));
        box.setIcon(QMessageBox::Warning);
        // Titles come from user prompts; never let one turn into rich text.
        box.setTextFormat(Qt::PlainText);
        box.setText(QStringLiteral("删除会话“%1”？").arg(entry->title));
        box.setInformativeText(
            QStringLiteral("对话记录、Review 快照和会话元数据都会被删除，无法恢复。"));
        QPushButton* removeButton =
            box.addButton(QStringLiteral("删除"), QMessageBox::DestructiveRole);
        QPushButton* cancelButton =
            box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
        box.setDefaultButton(cancelButton);
        box.exec();
        if (box.clickedButton() != removeButton) return;

        const QString dir = entry->sessionDir;
        if (!QDir(dir).removeRecursively()) {
            QMessageBox::warning(
                this, QStringLiteral("删除会话"),
                QStringLiteral("无法删除 %1，请检查文件权限。").arg(dir));
            return;
        }
        reload();
    }

    // "Delete all session data" (design doc 5.5): the one place that removes
    // history the user did not ask about one session at a time. It scans every
    // session of this project (not just the 100 rows the table shows) so the
    // confirmation quotes the real amount, and it always keeps the sessions this
    // panel still has open — their files are in use.
    void clearAllSessions() {
        // currentSessionDir_ is normally also in protectedDirs_, but the panel is
        // the last line of defence: deleting the session it is writing to would
        // truncate the audit trail mid-turn.
        QStringList keep = protectedDirs_;
        if (!currentSessionDir_.isEmpty() && !keep.contains(currentSessionDir_)) {
            keep.append(currentSessionDir_);
        }
        const QVector<SessionRecord> all =
            AgentTranscriptStore::sessionRecords(auditDirectory_, sessionPrefix_, keep);
        const QVector<SessionRecord> targets = clearableSessions(all);
        if (targets.isEmpty()) {
            QMessageBox::information(
                this, QStringLiteral("清空本工程会话"),
                all.isEmpty() ? QStringLiteral("本工程还没有会话记录。")
                              : QStringLiteral("只有当前打开的会话，无法清空。"));
            return;
        }

        QMessageBox box(this);
        box.setWindowTitle(QStringLiteral("清空本工程会话"));
        box.setIcon(QMessageBox::Warning);
        box.setTextFormat(Qt::PlainText);
        box.setText(cleanupConfirmText(targets));
        box.setInformativeText(
            QStringLiteral("对话记录、Review 快照与审计日志都会被删除，无法恢复。"));
        QPushButton* clearButton =
            box.addButton(QStringLiteral("全部删除"), QMessageBox::DestructiveRole);
        QPushButton* cancelButton =
            box.addButton(QStringLiteral("取消"), QMessageBox::RejectRole);
        box.setDefaultButton(cancelButton);
        box.exec();
        if (box.clickedButton() != clearButton) return;

        QStringList dirs;
        dirs.reserve(targets.size());
        for (const SessionRecord& target : targets) dirs.append(target.sessionDir);
        const int removed = AgentTranscriptStore::removeSessionDirs(dirs);
        if (removed != dirs.size()) {
            QMessageBox::warning(
                this, QStringLiteral("清空本工程会话"),
                QStringLiteral("有 %1 个会话未能删除，请检查文件权限。")
                    .arg(dirs.size() - removed));
        }
        reload();
    }

    QString auditDirectory_;
    QString projectRoot_;
    QString sessionPrefix_;
    QString toolFingerprint_;
    QString currentSessionDir_;
    QStringList protectedDirs_;
    QVector<HistoryEntry> entries_;
    AgentHistoryResult result_;

    QLineEdit* search_ = nullptr;
    QTreeWidget* tree_ = nullptr;
    QLabel* emptyLabel_ = nullptr;
    QLabel* summaryLabel_ = nullptr;
    QPushButton* continueButton_ = nullptr;
    QPushButton* replayButton_ = nullptr;
    QPushButton* renameButton_ = nullptr;
    QPushButton* deleteButton_ = nullptr;
    QPushButton* clearButton_ = nullptr;
};

} // namespace

AgentHistoryResult showAgentHistoryDialog(
    QWidget* parent, const QString& auditDirectory, const QString& projectRoot,
    const QString& sessionPrefix, const QString& toolFingerprint,
    const QString& currentSessionDir, const QStringList& protectedDirs) {
    HistoryDialog dialog(parent, auditDirectory, projectRoot, sessionPrefix,
                         toolFingerprint, currentSessionDir, protectedDirs);
    dialog.exec();
    return dialog.result();
}

} // namespace csdstudio::app::agent
