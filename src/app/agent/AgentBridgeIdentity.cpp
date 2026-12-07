#include "app/agent/AgentBridge.h"
#include "app/agent/AgentBridgeSupport.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRandomGenerator>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QUuid>
#include <algorithm>
#include <functional>

#include "app/EditorDocument.h"
#include "app/agent/AgentHost.h"
#include "app/agent/AgentTools.h"
#include "core/scene/SceneModel.h"

#ifndef CSDSTUDIO_APP_VERSION
#define CSDSTUDIO_APP_VERSION "0.0.0"
#endif


namespace csdstudio::app::agent {

using namespace detail;

namespace {

} // namespace

void AgentBridge::refreshDocIds() {
    if (!host_) return;
    QSet<EditorDocument*> live;
    QSet<QString> liveIds;
    const int count = host_->documentCount();
    for (int i = 0; i < count; ++i) {
        EditorDocument* document = host_->documentAt(i);
        if (!document) continue;
        live.insert(document);
        // stableId is process-unique and never reused, so the docId survives the
        // document being closed and another one opening at the same heap address.
        const QString id = QStringLiteral("doc_%1").arg(document->stableId());
        liveIds.insert(id);
        docIds_.insert(document, id);
        docsById_.insert(id, document);
    }
    for (auto it = docIds_.begin(); it != docIds_.end();) {
        if (live.contains(it.key())) {
            ++it;
        } else {
            it = docIds_.erase(it);
        }
    }
    for (auto it = docsById_.begin(); it != docsById_.end();) {
        if (liveIds.contains(it.key())) {
            ++it;
        } else {
            it = docsById_.erase(it);
        }
    }
}

QString AgentBridge::docId(EditorDocument* document) {
    if (!document) return QString();
    refreshDocIds();
    return docIds_.value(document);
}

EditorDocument* AgentBridge::document(const QString& docId) {
    if (docId.isEmpty()) return nullptr;
    refreshDocIds();
    return docsById_.value(docId, nullptr);
}

QString AgentBridge::activeDocId() {
    if (!host_) return QString();
    const int index = host_->activeDocumentIndex();
    if (index < 0 || index >= host_->documentCount()) return QString();
    return docId(host_->documentAt(index));
}

QString AgentBridge::displayPath(const QString& absolutePath) const {
    if (absolutePath.isEmpty()) return QString();
    const QString absolute = QDir::cleanPath(absolutePath);
    if (!host_) return QFileInfo(absolute).fileName();

    const QString roots[] = {trimTrailingSlash(QDir::cleanPath(host_->csdRoot())),
                             trimTrailingSlash(QDir::cleanPath(host_->csbRoot()))};
    for (const QString& root : roots) {
        if (root.isEmpty()) continue;
        if (absolute.compare(root, Qt::CaseInsensitive) == 0) {
            return QFileInfo(absolute).fileName();
        }
        if (absolute.startsWith(root + QLatin1Char('/'), Qt::CaseInsensitive)) {
            return absolute.mid(root.size() + 1);
        }
    }
    return QFileInfo(absolute).fileName();
}

QString AgentBridge::pathKey(const std::vector<int>& scenePath) {
    QStringList parts;
    parts.reserve(static_cast<int>(scenePath.size()));
    for (const int index : scenePath) parts.append(QString::number(index));
    return parts.join(QLatin1Char('/'));
}

AgentBridge::NodeIndex AgentBridge::buildNodeIndex(const core::SceneNode& root) const {
    NodeIndex index;

    QHash<int, int> tagCounts;
    QHash<qint64, int> actionTagCounts;
    std::function<void(const core::SceneNode&)> count =
        [&](const core::SceneNode& node) {
            if (node.tag != 0) tagCounts[node.tag] += 1;
            if (node.actionTag != 0) {
                actionTagCounts[static_cast<qint64>(node.actionTag)] += 1;
            }
            for (const auto& child : node.children) {
                if (child) count(*child);
            }
        };
    count(root);

    std::function<void(const core::SceneNode&, bool)> assign =
        [&](const core::SceneNode& node, bool isRoot) {
            QString id;
            if (isRoot) {
                id = QStringLiteral("root");
            } else if (node.tag != 0 && tagCounts.value(node.tag) == 1) {
                id = QStringLiteral("tag:%1").arg(node.tag);
            } else if (node.actionTag != 0 &&
                       actionTagCounts.value(static_cast<qint64>(node.actionTag)) == 1) {
                id = QStringLiteral("action:%1").arg(static_cast<qint64>(node.actionTag));
            } else {
                id = QStringLiteral("path:") + pathKey(node.scenePath);
            }

            index.byId.insert(id, node.scenePath);
            index.byPath.insert(pathKey(node.scenePath), id);
            for (const auto& child : node.children) {
                if (child) assign(*child, false);
            }
        };
    assign(root, true);
    return index;
}

QString AgentBridge::nodeIdFor(const NodeIndex& index,
                               const std::vector<int>& scenePath) const {
    return index.byPath.value(pathKey(scenePath));
}

bool AgentBridge::resolveNodeId(const NodeIndex& index, const QString& nodeId,
                                std::vector<int>* scenePath) const {
    const auto it = index.byId.find(nodeId);
    if (it == index.byId.end()) return false;
    if (scenePath) *scenePath = it.value();
    return true;
}

bool AgentBridge::resolveNodeId(EditorDocument& document, const QString& nodeId,
                                std::vector<int>* scenePath) const {
    const core::SceneNode* root = document.session().sceneRoot();
    if (!root) return false;
    return resolveNodeId(buildNodeIndex(*root), nodeId, scenePath);
}

} // namespace csdstudio::app::agent
