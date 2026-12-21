#include "app/panels/OutputPanel.h"

#include <QAbstractItemModel>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QPushButton>
#include <QStandardPaths>
#include <QTextStream>
#include <QVBoxLayout>

namespace csdstudio::app {

namespace {
constexpr int kRoleIsLint = Qt::UserRole;
constexpr int kRoleIssueNodeName = Qt::UserRole + 1;
}

OutputPanel::OutputPanel(QWidget* parent) : QWidget(parent) {
    // Auto-flushed log file. On Windows next to the exe (portable-friendly);
    // elsewhere in the user app-data dir. Truncated on each app start so the
    // file always reflects the current session.
#ifdef Q_OS_WIN
    const QString logDir = QCoreApplication::applicationDirPath();
#else
    const QString logDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    QDir().mkpath(logDir);
#endif
    logPath_ = QDir(logDir).filePath(QStringLiteral("CSDStudio-运行日志.txt"));
    {
        QFile f(logPath_);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            QTextStream ts(&f);  // Qt6 QTextStream 默认 UTF-8
            ts << QStringLiteral("CSD Studio 运行日志  ") << QDateTime::currentDateTime().toString(Qt::ISODate)
               << QStringLiteral("\n============================================================\n");
        }
    }

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(3);

    list_ = new QListWidget(this);
    list_->setAlternatingRowColors(false);

    auto* topBar = new QHBoxLayout();
    topBar->setContentsMargins(0, 0, 0, 0);
    topBar->addStretch(1);
    auto* saveButton = new QPushButton(QStringLiteral("导出日志"), this);
    saveButton->setObjectName(QStringLiteral("outputSaveButton"));
    saveButton->setFixedHeight(22);
    saveButton->setToolTip(QStringLiteral("把全部输出日志保存为文本文件（同时也在程序目录实时记录 CSDStudio-运行日志.txt）"));
    connect(saveButton, &QPushButton::clicked, this, &OutputPanel::saveLogToFile);
    topBar->addWidget(saveButton);
    auto* clearButton = new QPushButton(QStringLiteral("清除"), this);
    clearButton->setObjectName(QStringLiteral("outputClearButton"));
    clearButton->setFixedHeight(22);
    clearButton->setToolTip(QStringLiteral("清除全部输出日志与静态检查结果"));
    connect(clearButton, &QPushButton::clicked, this, &OutputPanel::clearLogs);
    topBar->addWidget(clearButton);
    layout->addLayout(topBar);
    layout->addWidget(list_, 1);

    // Nothing to clear on an empty log; dim the button until something is logged.
    auto updateClearEnabled = [this, clearButton] {
        clearButton->setEnabled(list_->count() > 0);
    };
    connect(list_->model(), &QAbstractItemModel::rowsInserted, this, updateClearEnabled);
    connect(list_->model(), &QAbstractItemModel::rowsRemoved, this, updateClearEnabled);
    connect(list_->model(), &QAbstractItemModel::modelReset, this, updateClearEnabled);
    updateClearEnabled();

    connect(list_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        const QString nodeName = item->data(kRoleIssueNodeName).toString();
        if (!nodeName.isEmpty() && nodeName != QLatin1String("<Animation>")) {
            emit jumpToNodeByName(nodeName);
        }
    });
}

void OutputPanel::clearLintIssues() {
    // Remove previous [检查] items while preserving recent build/export logs
    for (int i = list_->count() - 1; i >= 0; --i) {
        if (list_->item(i)->data(kRoleIsLint).toBool()) {
            delete list_->takeItem(i);
        }
    }
}

void OutputPanel::setLintIssues(const QString& docName,
                                const std::vector<csd2csb::LintIssue>& issues,
                                bool logWhenClean) {
    clearLintIssues();

    if (issues.empty()) {
        if (logWhenClean) {
            appendLog(QStringLiteral("[静态检查] %1：0 项警告，符合 Cocos Studio 3.10 与原生 CSB 规范")
                          .arg(docName));
        }
        return;
    }

    for (const auto& issue : issues) {
        const bool hasFile = !issue.file.empty();
        const QString location = hasFile ? QString::fromStdString(issue.file) : docName;
        const QString suffix = hasFile ? QString() : QStringLiteral("  (点击定位)");
        const QString text = QStringLiteral("⚠ [%1] %2 · 节点 %3 (%4)：%5%6")
                                 .arg(QString::fromStdString(issue.rule),
                                      location,
                                      QString::fromStdString(issue.nodeName),
                                      QString::fromStdString(issue.ctype),
                                      QString::fromStdString(issue.message),
                                      suffix);
        auto* item = new QListWidgetItem(text, list_);
        item->setForeground(QColor(235, 180, 65));
        item->setData(kRoleIsLint, true);
        if (!hasFile) {
            item->setData(kRoleIssueNodeName, QString::fromStdString(issue.nodeName));
        }
        writeLogLine(QStringLiteral("[WARN ] %1").arg(text));
    }
    list_->scrollToBottom();
}

void OutputPanel::writeLogLine(const QString& line) {
    if (logPath_.isEmpty()) return;
    QFile f(logPath_);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Append)) return;
    QTextStream ts(&f);  // Qt6 默认 UTF-8
    ts << line << QStringLiteral("\n");
}

void OutputPanel::appendLog(const QString& message, bool isError) {
    const QString ts = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
    const QString line = QStringLiteral("[%1] %2").arg(ts, message);
    auto* item = new QListWidgetItem(line, list_);
    item->setForeground(isError ? QColor(235, 95, 90) : QColor(165, 175, 190));
    list_->scrollToBottom();
    writeLogLine(QStringLiteral("%1 %2").arg(isError ? QStringLiteral("[ERROR]") : QStringLiteral("[INFO ]"), line));
}

void OutputPanel::clearLogs() {
    list_->clear();
}

QString OutputPanel::logFilePath() const {
    return logPath_;
}

void OutputPanel::saveLogToFile() {
    const QString suggested =
        QDir(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation))
            .filePath(QStringLiteral("CSDStudio-运行日志.txt"));
    const QString path = QFileDialog::getSaveFileName(
        this, QStringLiteral("导出日志"), suggested,
        QStringLiteral("文本文件 (*.txt);;所有文件 (*)"));
    if (path.isEmpty()) return;
    QFile src(logPath_);
    if (!src.open(QIODevice::ReadOnly)) {
        QMessageBox::warning(this, QStringLiteral("导出日志"),
                             QStringLiteral("无法读取运行日志文件：%1").arg(logPath_));
        return;
    }
    QFile dst(path);
    if (!dst.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::warning(this, QStringLiteral("导出日志"),
                             QStringLiteral("无法写入：%1").arg(path));
        return;
    }
    dst.write(src.readAll());
    QMessageBox::information(this, QStringLiteral("导出日志"),
                             QStringLiteral("日志已保存到：\n%1").arg(path));
}

} // namespace csdstudio::app
