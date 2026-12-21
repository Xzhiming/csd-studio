#pragma once

#include <QListWidget>
#include <QString>
#include <QWidget>
#include <vector>

#include "csd2csb/CsdLinter.h"

namespace csdstudio::app {

class OutputPanel : public QWidget {
    Q_OBJECT

public:
    explicit OutputPanel(QWidget* parent = nullptr);

    void setLintIssues(const QString& docName, const std::vector<csd2csb::LintIssue>& issues,
                       bool logWhenClean = true);
    void clearLintIssues();
    void appendLog(const QString& message, bool isError = false);
    void clearLogs();

    // Write the full current log (with timestamps) to a text file chosen by
    // the user. Also exposes the auto-flushed log file path.
    void saveLogToFile();
    QString logFilePath() const;

signals:
    void jumpToNodeByName(const QString& nodeName);

private:
    void writeLogLine(const QString& line);
    QListWidget* list_ = nullptr;
    QString logPath_;
};

} // namespace csdstudio::app
