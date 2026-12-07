#pragma once

#include <QJsonArray>
#include <QString>

namespace csdstudio::app::agent {

// Reads the tail of an audit JSONL file for the Activity timeline (design doc
// 12.3). Each line is one audit entry; malformed or partially written lines are
// skipped so a crash mid-append cannot break the view. Entries are returned in
// file order (oldest first) and capped at `maxEntries`.
QJsonArray readActivityEvents(const QString& filePath, int maxEntries = 500);

} // namespace csdstudio::app::agent
