#include "app/agent/AgentSkillsDialog.h"

#include "app/agent/AgentSkills.h"

#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QUrl>
#include <QVBoxLayout>

#include <functional>

namespace csdstudio::app::agent {

namespace {

enum Column { NameColumn, SourceColumn, StatusColumn, RevisionColumn, IndexColumn,
              ColumnCount };

QString sourceLabel(const QString& source) {
    if (source == QLatin1String("project")) return QStringLiteral("工程");
    if (source == QLatin1String("user")) return QStringLiteral("用户");
    return QStringLiteral("内置");
}

QString statusText(const AgentSkill& skill) {
    if (skill.shadowed) return QStringLiteral("已被更高优先级覆盖");
    if (!skill.available) {
        return skill.unavailableReason.isEmpty() ? QStringLiteral("不可用")
                                                 : QStringLiteral("不可用：%1")
                                                       .arg(skill.unavailableReason);
    }
    return skill.requiresShell ? QStringLiteral("可用 · 仅 CLI")
                               : QStringLiteral("可用");
}

// Rows always mirror AgentSkillLibrary::skills() one-to-one; the search box only
// hides rows, so a row index stays a valid index into that vector.
void populate(QTableWidget* table) {
    AgentSkillLibrary& library = AgentSkillLibrary::instance();
    library.refresh();
    const std::vector<AgentSkill>& skills = library.skills();
    const QStringList disabled = skillIndexDisabledNames();
    const QSignalBlocker blocker(table);

    table->setRowCount(static_cast<int>(skills.size()));
    for (int row = 0; row < static_cast<int>(skills.size()); ++row) {
        const AgentSkill& skill = skills[static_cast<size_t>(row)];
        auto makeItem = [](const QString& text) {
            auto* item = new QTableWidgetItem(text);
            item->setFlags(item->flags() & ~Qt::ItemIsEditable);
            return item;
        };
        QTableWidgetItem* name = makeItem(skill.name);
        name->setToolTip(skill.description.isEmpty() ? skill.sourcePath
                                                     : skill.description);
        table->setItem(row, NameColumn, name);
        table->setItem(row, SourceColumn, makeItem(sourceLabel(skill.source)));
        QTableWidgetItem* status = makeItem(statusText(skill));
        if (!skill.shadowed && !skill.available) status->setForeground(Qt::red);
        table->setItem(row, StatusColumn, status);
        table->setItem(row, RevisionColumn, makeItem(QString::number(skill.revision)));
        QTableWidgetItem* indexed = makeItem(QString());
        indexed->setFlags((indexed->flags() & ~Qt::ItemIsEditable) |
                          Qt::ItemIsUserCheckable);
        indexed->setCheckState(disabled.contains(skill.name) ? Qt::Unchecked
                                                             : Qt::Checked);
        if (skill.shadowed) {
            // Shadowed entries never reach the index, so the toggle is moot.
            indexed->setFlags(indexed->flags() & ~Qt::ItemIsUserCheckable);
            indexed->setCheckState(Qt::Unchecked);
        }
        table->setItem(row, IndexColumn, indexed);
    }
    table->resizeColumnsToContents();
    table->horizontalHeader()->setStretchLastSection(true);
}

void applyFilter(QTableWidget* table, const QString& needle) {
    const QString query = needle.trimmed();
    for (int row = 0; row < table->rowCount(); ++row) {
        if (query.isEmpty()) {
            table->setRowHidden(row, false);
            continue;
        }
        QString haystack;
        for (int column = 0; column < ColumnCount; ++column) {
            if (const QTableWidgetItem* item = table->item(row, column)) {
                haystack += item->text() + QLatin1Char(' ') + item->toolTip() +
                            QLatin1Char(' ');
            }
        }
        table->setRowHidden(row, !haystack.contains(query, Qt::CaseInsensitive));
    }
}

QString detailText(const AgentSkill& skill) {
    QStringList lines;
    lines << QStringLiteral("%1 · %2 · revision %3")
                 .arg(skill.name, sourceLabel(skill.source))
                 .arg(skill.revision);
    if (!skill.description.isEmpty()) lines << skill.description;
    lines << QStringLiteral("路径：%1").arg(skill.sourcePath);
    if (!skill.tools.isEmpty()) {
        lines << QStringLiteral("可用工具：%1").arg(skill.tools.join(QStringLiteral(", ")));
    }
    if (skill.requiresShell && skill.available) {
        lines << QStringLiteral("流程需要 shell（git/Python 等），内置 Agent 无法执行，"
                                "只能在 CLI 运行时使用。");
    }
    if (skill.shadowed) {
        lines << QStringLiteral("同名 Skill 已被更高优先级来源覆盖，此条目不会被模型看到。");
    } else if (!skill.available) {
        lines << QStringLiteral("不可用：%1")
                     .arg(skill.unavailableReason.isEmpty()
                              ? QStringLiteral("未知原因")
                              : skill.unavailableReason);
    }
    return lines.join(QLatin1Char('\n'));
}

// Opens the Skill in the editor. A read-only built-in is copied into the user
// directory first, so editing never mutates the packaged app.
QString resolveEditablePath(const AgentSkill& skill, QString* errorOut) {
    if (skill.editable) return skill.sourcePath;
    QString copied;
    if (!copySkillToUserDir(skill, &copied, errorOut)) return QString();
    return copied;
}

// The row's Skill, or null when nothing (visible) is selected. Rows are kept in
// library order by populate(), so the row index is the library index.
const AgentSkill* skillAtRow(QTableWidget* table) {
    const int row = table->currentRow();
    const std::vector<AgentSkill>& skills = AgentSkillLibrary::instance().skills();
    if (row < 0 || row >= static_cast<int>(skills.size())) return nullptr;
    if (table->isRowHidden(row)) return nullptr;
    return &skills[static_cast<size_t>(row)];
}

} // namespace

QDialog* createAgentSkillsDialog(QWidget* parent) {
    auto* dialog = new QDialog(parent);
    dialog->setWindowTitle(QStringLiteral("Skill 管理"));
    dialog->resize(820, 540);

    auto* layout = new QVBoxLayout(dialog);

    // Search first, like the Skill / plugin lists in Claude and Codex apps.
    auto* searchRow = new QHBoxLayout();
    auto* searchEdit = new QLineEdit(dialog);
    searchEdit->setPlaceholderText(QStringLiteral("搜索名称、描述、来源或路径…"));
    searchEdit->setClearButtonEnabled(true);
    auto* refreshButton = new QPushButton(QStringLiteral("刷新"), dialog);
    refreshButton->setObjectName(QStringLiteral("ghostButton"));
    searchRow->addWidget(searchEdit, 1);
    searchRow->addWidget(refreshButton);
    layout->addLayout(searchRow);

    auto* table = new QTableWidget(dialog);
    table->setColumnCount(ColumnCount);
    table->setHorizontalHeaderLabels({QStringLiteral("名称"), QStringLiteral("来源"),
                                      QStringLiteral("状态"), QStringLiteral("版本"),
                                      QStringLiteral("索引")});
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->verticalHeader()->setVisible(false);
    layout->addWidget(table, 1);

    auto* detail = new QLabel(dialog);
    detail->setObjectName(QStringLiteral("mutedLabel"));
    detail->setWordWrap(true);
    detail->setTextInteractionFlags(Qt::TextSelectableByMouse);
    detail->setMinimumHeight(54);
    detail->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    layout->addWidget(detail);

    auto* hint = new QLabel(
        QStringLiteral("用户目录：%1\n默认优先级：工程 > 用户 > 内置；同名条目可用"
                       "「优先使用」改选来源，再点一次恢复默认。\n"
                       "工程 Skill 可直接编辑，改完点「更新哈希」写回 manifest；"
                       "删除工程 Skill 会同时从 manifest 移除该条目。\n"
                       "内置 Skill 在编辑前会复制到用户目录，安装包保持只读。\n"
                       "取消「索引」后该 Skill 仍可手动读取，但不再注入模型索引。")
            .arg(userSkillsWriteDir()),
        dialog);
    hint->setObjectName(QStringLiteral("mutedLabel"));
    hint->setWordWrap(true);
    layout->addWidget(hint);

    auto* buttons = new QHBoxLayout();
    auto* newButton = new QPushButton(QStringLiteral("新建"), dialog);
    auto* openButton = new QPushButton(QStringLiteral("编辑"), dialog);
    // Priority is per name: pin this entry over a same-named one from another
    // source without deleting either copy.
    auto* priorityButton = new QPushButton(QStringLiteral("优先使用"), dialog);
    priorityButton->setToolTip(
        QStringLiteral("默认优先级 工程 > 用户 > 内置。这里可以指定这个同名 Skill "
                       "用哪个来源的版本；再点一次恢复默认。"));
    auto* repairButton = new QPushButton(QStringLiteral("更新哈希"), dialog);
    repairButton->setToolTip(
        QStringLiteral("工程 Skill 的 SKILL.md 被改过后，把新的 sha256 写回工程 "
                       "manifest 并递增 revision。"));
    auto* deleteButton = new QPushButton(QStringLiteral("删除"), dialog);
    deleteButton->setObjectName(QStringLiteral("dangerButton"));
    auto* closeButton = new QPushButton(QStringLiteral("关闭"), dialog);
    buttons->addWidget(newButton);
    buttons->addWidget(openButton);
    buttons->addWidget(priorityButton);
    buttons->addWidget(repairButton);
    buttons->addWidget(deleteButton);
    buttons->addStretch(1);
    buttons->addWidget(closeButton);
    layout->addLayout(buttons);

    // The dialog can outlive this function (the smoke runner shows it without
    // exec()), so every handler captures the widgets it needs by value. Capturing
    // locals by reference here left dangling pointers behind each signal.
    auto refreshDetail = [table, detail, openButton, priorityButton, repairButton,
                          deleteButton]() {
        const AgentSkill* skill = skillAtRow(table);
        detail->setText(skill ? detailText(*skill)
                              : QStringLiteral("选择一个 Skill 查看详情。"));
        openButton->setEnabled(skill != nullptr);
        if (skill) {
            const bool pinned = skillSourceOverride(skill->name) == skill->source;
            priorityButton->setEnabled(true);
            priorityButton->setText(pinned ? QStringLiteral("恢复默认优先级")
                                           : QStringLiteral("优先使用"));
        } else {
            priorityButton->setEnabled(false);
            priorityButton->setText(QStringLiteral("优先使用"));
        }
        // A project Skill edited in place no longer matches its manifest hash;
        // this rewrites that one entry instead of leaving it unavailable.
        const bool hashStale = skill != nullptr &&
                               skill->source == QLatin1String("project") &&
                               !skill->available &&
                               skill->unavailableReason.contains(
                                   QStringLiteral("sha256"));
        repairButton->setVisible(hashStale);
        repairButton->setEnabled(hashStale);
        // Built-ins live in the read-only bundle: editing copies them first, and
        // deleting them would only break the packaged tree.
        deleteButton->setEnabled(skill != nullptr &&
                                 skill->source != QLatin1String("builtin"));
    };

    auto openSelected = [table, searchEdit, dialog, refreshDetail]() {
        const AgentSkill* skill = skillAtRow(table);
        if (!skill) return;
        QString error;
        const QString path = resolveEditablePath(*skill, &error);
        if (path.isEmpty()) {
            QMessageBox::warning(dialog, QStringLiteral("无法打开"),
                                 error.isEmpty() ? QStringLiteral("未知错误") : error);
            return;
        }
        QDesktopServices::openUrl(QUrl::fromLocalFile(path));
        populate(table); // a built-in became a user Skill: show both now
        applyFilter(table, searchEdit->text());
        refreshDetail();
    };

    auto deleteSelected = [table, searchEdit, dialog, refreshDetail]() {
        const AgentSkill* skill = skillAtRow(table);
        if (!skill || skill->source == QLatin1String("builtin")) return;
        const AgentSkill target = *skill;
        const auto answer = QMessageBox::question(
            dialog, QStringLiteral("删除 Skill"),
            QStringLiteral("删除「%1」及其目录？\n%2\n此操作不可撤销。")
                .arg(target.name, QFileInfo(target.sourcePath).absolutePath()),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (answer != QMessageBox::Yes) return;
        QString error;
        if (!deleteSkill(target, &error)) {
            QMessageBox::warning(dialog, QStringLiteral("删除失败"),
                                 error.isEmpty() ? QStringLiteral("未知错误") : error);
            return;
        }
        setSkillIndexEnabled(target.name, true); // drop a stale index override
        populate(table);
        applyFilter(table, searchEdit->text());
        refreshDetail();
    };

    auto prioritySelected = [table, searchEdit, refreshDetail]() {
        const AgentSkill* skill = skillAtRow(table);
        if (!skill) return;
        const QString name = skill->name;
        const QString source = skill->source;
        setSkillSourceOverride(name, skillSourceOverride(name) == source
                                         ? QString()
                                         : source);
        populate(table);
        applyFilter(table, searchEdit->text());
        refreshDetail();
    };

    auto repairSelected = [table, searchEdit, dialog, refreshDetail]() {
        const AgentSkill* skill = skillAtRow(table);
        if (!skill) return;
        QString error;
        if (!updateProjectSkillHash(*skill, &error)) {
            QMessageBox::warning(dialog, QStringLiteral("更新失败"),
                                 error.isEmpty() ? QStringLiteral("未知错误") : error);
            return;
        }
        populate(table);
        applyFilter(table, searchEdit->text());
        refreshDetail();
    };

    QObject::connect(priorityButton, &QPushButton::clicked, dialog, prioritySelected);
    QObject::connect(repairButton, &QPushButton::clicked, dialog, repairSelected);
    QObject::connect(table, &QTableWidget::itemSelectionChanged, dialog,
                     [refreshDetail]() { refreshDetail(); });
    QObject::connect(searchEdit, &QLineEdit::textChanged, dialog,
                     [table](const QString& text) { applyFilter(table, text); });
    QObject::connect(openButton, &QPushButton::clicked, dialog, openSelected);
    QObject::connect(deleteButton, &QPushButton::clicked, dialog, deleteSelected);
    QObject::connect(table, &QTableWidget::cellDoubleClicked, dialog,
                     [openSelected](int, int) { openSelected(); });
    QObject::connect(refreshButton, &QPushButton::clicked, dialog,
                     [table, searchEdit, refreshDetail]() {
                         populate(table);
                         applyFilter(table, searchEdit->text());
                         refreshDetail();
                     });
    QObject::connect(table, &QTableWidget::itemChanged, dialog,
                     [](QTableWidgetItem* item) {
                         if (item->column() != IndexColumn) return;
                         AgentSkillLibrary& library = AgentSkillLibrary::instance();
                         const std::vector<AgentSkill>& skills = library.skills();
                         const int row = item->row();
                         if (row < 0 || row >= static_cast<int>(skills.size())) return;
                         setSkillIndexEnabled(skills[static_cast<size_t>(row)].name,
                                              item->checkState() == Qt::Checked);
                     });
    QObject::connect(closeButton, &QPushButton::clicked, dialog, &QDialog::accept);
    QObject::connect(newButton, &QPushButton::clicked, dialog,
                     [table, searchEdit, dialog, refreshDetail]() {
        bool ok = false;
        const QString name = QInputDialog::getText(
                                 dialog, QStringLiteral("新建用户 Skill"),
                                 QStringLiteral("名称（字母、数字、连字符）："),
                                 QLineEdit::Normal, QString(), &ok)
                                 .trimmed();
        if (!ok || name.isEmpty()) return;
        for (const QChar ch : name) {
            if (!(ch.isLetterOrNumber() || ch == QLatin1Char('-') || ch == QLatin1Char('_'))) {
                QMessageBox::warning(dialog, QStringLiteral("名称无效"),
                                     QStringLiteral("只用字母、数字、- 和 _。"));
                return;
            }
        }
        const QString dir = userSkillsWriteDir() + QLatin1Char('/') + name;
        if (QFileInfo::exists(dir + QStringLiteral("/SKILL.md"))) {
            QMessageBox::warning(dialog, QStringLiteral("已存在"),
                                 QStringLiteral("用户目录里已有同名 Skill。"));
            return;
        }
        if (!QDir().mkpath(dir)) {
            QMessageBox::warning(dialog, QStringLiteral("创建失败"),
                                 QStringLiteral("无法创建 %1").arg(dir));
            return;
        }
        QFile file(dir + QStringLiteral("/SKILL.md"));
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            QMessageBox::warning(dialog, QStringLiteral("创建失败"),
                                 QStringLiteral("无法写入 SKILL.md"));
            return;
        }
        file.write(QStringLiteral("---\nname: %1\ndescription: 一句话说明这个 Skill "
                                  "什么时候用。\n---\n\n# %1\n\n（在这里写 Skill 内容。）\n")
                       .arg(name)
                       .toUtf8());
        file.close();
        populate(table);
        applyFilter(table, searchEdit->text());
        refreshDetail();
        QDesktopServices::openUrl(QUrl::fromLocalFile(file.fileName()));
    });

    populate(table);
    refreshDetail();
    return dialog;
}

void showAgentSkillsDialog(QWidget* parent) {
    QDialog* dialog = createAgentSkillsDialog(parent);
    dialog->exec();
    dialog->deleteLater();
}

} // namespace csdstudio::app::agent
