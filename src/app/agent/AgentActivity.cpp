#include "app/agent/AgentActivity.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QList>

#include <algorithm>

namespace csdstudio::app::agent {

QJsonArray readActivityEvents(const QString& filePath, int maxEntries) {
    QJsonArray result;
    if (filePath.isEmpty() || maxEntries <= 0) return result;

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) return result;

    QList<QJsonObject> tail;
    tail.reserve(std::min(maxEntries, 512));
    while (!file.atEnd()) {
        const QByteArray line = file.readLine().trimmed();
        if (line.isEmpty()) continue;
        QJsonParseError parseError;
        const QJsonDocument document = QJsonDocument::fromJson(line, &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
            continue;
        }
        tail.append(document.object());
        if (tail.size() > maxEntries) tail.removeFirst();
    }

    for (const QJsonObject& entry : tail) result.append(entry);
    return result;
}

} // namespace csdstudio::app::agent
