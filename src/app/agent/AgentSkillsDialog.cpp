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
    return QStringLiteral("可用");
}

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
        name->setToolTip(skill.sourcePath);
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

// Opens the Skill in the editor. A read-only built-in is copied into the user
// directory first, so editing never mutates the packaged app.
QString resolveEditablePath(const AgentSkill& skill, QString* errorOut) {
    if (skill.editable) return skill.sourcePath;
    QString copied;
    if (!copySkillToUserDir(skill, &copied, errorOut)) return QString();
    return copied;
}

} // namespace

void showAgentSkillsDialog(QWidget* parent) {
    QDialog dialog(parent);
    dialog.setWindowTitle(QStringLiteral("Skill 管理"));
    dialog.resize(760, 460);

    auto* layout = new QVBoxLayout(&dialog);
    auto* table = new QTableWidget(&dialog);
    table->setColumnCount(ColumnCount);
    table->setHorizontalHeaderLabels({QStringLiteral("名称"), QStringLiteral("来源"),
                                      QStringLiteral("状态"), QStringLiteral("版本"),
                                      QStringLiteral("索引")});
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->verticalHeader()->setVisible(false);
    layout->addWidget(table, 1);

    auto* hint = new QLabel(
        QStringLiteral("用户目录：%1\n内置 Skill 在编辑前会复制到用户目录，"
                       "不会修改安装包。\n取消「索引」后该 Skill 仍可手动读取，"
                       "但不再注入模型索引，每轮省下它的描述 token。")
            .arg(userSkillsWriteDir()),
        &dialog);
    hint->setObjectName(QStringLiteral("mutedLabel"));
    hint->setWordWrap(true);
    layout->addWidget(hint);

    auto* buttons = new QHBoxLayout();
    auto* openButton = new QPushButton(QStringLiteral("打开 / 编辑"), &dialog);
    auto* newButton = new QPushButton(QStringLiteral("新建用户 Skill"), &dialog);
    auto* refreshButton = new QPushButton(QStringLiteral("刷新"), &dialog);
    auto* closeButton = new QPushButton(QStringLiteral("关闭"), &dialog);
    buttons->addWidget(openButton);
    buttons->addWidget(newButton);
    buttons->addStretch();
    buttons->addWidget(refreshButton);
    buttons->addWidget(closeButton);
    layout->addLayout(buttons);

    auto openSelected = [&]() {
        const int row = table->currentRow();
        AgentSkillLibrary& library = AgentSkillLibrary::instance();
        const std::vector<AgentSkill>& skills = library.skills();
        if (row < 0 || row >= static_cast<int>(skills.size())) return;
        const AgentSkill skill = skills[static_cast<size_t>(row)];
        QString error;
        const QString path = resolveEditablePath(skill, &error);
        if (path.isEmpty()) {
            QMessageBox::warning(&dialog, QStringLiteral("无法打开"),
                                 error.isEmpty() ? QStringLiteral("未知错误") : error);
            return;
        }
        QDesktopServices::openUrl(QUrl::fromLocalFile(path));
        populate(table); // a built-in became a user Skill: show both now
    };

    QObject::connect(openButton, &QPushButton::clicked, &dialog, openSelected);
    QObject::connect(table, &QTableWidget::cellDoubleClicked, &dialog,
                     [&openSelected](int, int) { openSelected(); });
    QObject::connect(refreshButton, &QPushButton::clicked, &dialog,
                     [table]() { populate(table); });
    QObject::connect(table, &QTableWidget::itemChanged, &dialog,
                     [](QTableWidgetItem* item) {
                         if (item->column() != IndexColumn) return;
                         AgentSkillLibrary& library = AgentSkillLibrary::instance();
                         const std::vector<AgentSkill>& skills = library.skills();
                         const int row = item->row();
                         if (row < 0 || row >= static_cast<int>(skills.size())) return;
                         setSkillIndexEnabled(skills[static_cast<size_t>(row)].name,
                                              item->checkState() == Qt::Checked);
                     });
    QObject::connect(closeButton, &QPushButton::clicked, &dialog, &QDialog::accept);
    QObject::connect(newButton, &QPushButton::clicked, &dialog, [&]() {
        bool ok = false;
        const QString name = QInputDialog::getText(
                                 &dialog, QStringLiteral("新建用户 Skill"),
                                 QStringLiteral("名称（字母、数字、连字符）："),
                                 QLineEdit::Normal, QString(), &ok)
                                 .trimmed();
        if (!ok || name.isEmpty()) return;
        for (const QChar ch : name) {
            if (!(ch.isLetterOrNumber() || ch == QLatin1Char('-') || ch == QLatin1Char('_'))) {
                QMessageBox::warning(&dialog, QStringLiteral("名称无效"),
                                     QStringLiteral("只用字母、数字、- 和 _。"));
                return;
            }
        }
        const QString dir = userSkillsWriteDir() + QLatin1Char('/') + name;
        if (QFileInfo::exists(dir + QStringLiteral("/SKILL.md"))) {
            QMessageBox::warning(&dialog, QStringLiteral("已存在"),
                                 QStringLiteral("用户目录里已有同名 Skill。"));
            return;
        }
        if (!QDir().mkpath(dir)) {
            QMessageBox::warning(&dialog, QStringLiteral("创建失败"),
                                 QStringLiteral("无法创建 %1").arg(dir));
            return;
        }
        QFile file(dir + QStringLiteral("/SKILL.md"));
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            QMessageBox::warning(&dialog, QStringLiteral("创建失败"),
                                 QStringLiteral("无法写入 SKILL.md"));
            return;
        }
        file.write(QStringLiteral("---\nname: %1\ndescription: 一句话说明这个 Skill "
                                  "什么时候用。\n---\n\n# %1\n\n（在这里写 Skill 内容。）\n")
                       .arg(name)
                       .toUtf8());
        file.close();
        populate(table);
        QDesktopServices::openUrl(QUrl::fromLocalFile(file.fileName()));
    });

    populate(table);
    dialog.exec();
}

} // namespace csdstudio::app::agent
