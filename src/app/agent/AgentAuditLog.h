#pragma once

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QString>

#include <utility>

#include "app/agent/AgentBridgeSupport.h"

namespace csdstudio::app::agent {

// Append-only JSONL audit sink with size-based rotation. Shared by the bridge
// constructor and the turn/audit implementation units.
class AgentAuditLog {
public:
    explicit AgentAuditLog(QString filePath) : filePath_(std::move(filePath)) {}

    void log(const QJsonObject& entry) {
        if (filePath_.isEmpty()) return;
        QFileInfo info(filePath_);
        if (!info.dir().exists() && !info.dir().mkpath(QStringLiteral("."))) return;

        if (info.exists() && info.size() > detail::kAuditRotateBytes) {
            const QString rotated = filePath_ + QStringLiteral(".1");
            QFile::remove(rotated);
            QFile::rename(filePath_, rotated);
        }

        QFile file(filePath_);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Append)) return;
        file.write(detail::compactJson(entry));
        file.write("\n");
    }

private:
    QString filePath_;
};

} // namespace csdstudio::app::agent
