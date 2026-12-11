#include "app/agent/AgentBridgeSupport.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>

#include "core/scene/SceneModel.h"

namespace csdstudio::app::agent::detail {

QString projectTag(const QString& projectRoot) {
    if (projectRoot.isEmpty()) return QStringLiteral("noproj");
    const QByteArray digest =
        QCryptographicHash::hash(projectRoot.toUtf8(), QCryptographicHash::Sha1).toHex();
    return QString::fromLatin1(digest.left(8));
}

bool looksSecretKey(const QString& key) {
    const QString lower = key.toLower();
    return lower.contains(QStringLiteral("token")) ||
           lower.contains(QStringLiteral("secret")) ||
           lower.contains(QStringLiteral("password")) ||
           lower.contains(QStringLiteral("api_key")) ||
           lower.contains(QStringLiteral("apikey")) ||
           lower.contains(QStringLiteral("authorization")) ||
           lower.contains(QStringLiteral("credential"));
}

QJsonValue redactValue(const QJsonValue& value, int depth) {
    if (depth > 6) return QStringLiteral("<too deep>");
    if (value.isObject()) {
        QJsonObject object;
        const QJsonObject source = value.toObject();
        for (auto it = source.begin(); it != source.end(); ++it) {
            object.insert(it.key(),
                          looksSecretKey(it.key()) ? QJsonValue(QStringLiteral("***"))
                                                   : redactValue(it.value(), depth + 1));
        }
        return object;
    }
    if (value.isArray()) {
        QJsonArray array;
        for (const QJsonValue& item : value.toArray()) {
            array.append(redactValue(item, depth + 1));
        }
        return array;
    }
    if (value.isString()) {
        const QString text = value.toString();
        // Bearer tokens sometimes appear inside otherwise innocuous strings.
        if (text.startsWith(QStringLiteral("Bearer "), Qt::CaseInsensitive)) {
            return QStringLiteral("Bearer ***");
        }
    }
    return value;
}

QString boundedText(const QString& text) {
    const QString compact = text.simplified();
    return compact.size() > kAuditTextLimit
               ? compact.left(kAuditTextLimit) + QStringLiteral("…")
               : compact;
}

QByteArray compactJson(const QJsonObject& object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QJsonObject rpcError(const QJsonValue& id, int code, const QString& message,
                     const QJsonObject& data) {
    QJsonObject error;
    error.insert(QStringLiteral("code"), code);
    error.insert(QStringLiteral("message"), message);
    if (!data.isEmpty()) error.insert(QStringLiteral("data"), data);

    QJsonObject response;
    response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    response.insert(QStringLiteral("id"), id);
    response.insert(QStringLiteral("error"), error);
    return response;
}

QJsonObject rpcResult(const QJsonValue& id, const QJsonObject& result) {
    QJsonObject response;
    response.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    response.insert(QStringLiteral("id"), id);
    response.insert(QStringLiteral("result"), result);
    return response;
}

bool constantTimeEquals(const QByteArray& a, const QByteArray& b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (int i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a.at(i)) ^ static_cast<unsigned char>(b.at(i));
    }
    return diff == 0;
}

QString bearerToken(const HttpRequest& request) {
    const QString authorization = request.headers.value(QStringLiteral("authorization"));
    if (!authorization.startsWith(QStringLiteral("Bearer "), Qt::CaseInsensitive)) {
        return QString();
    }
    return authorization.mid(7).trimmed();
}

QJsonObject vec2Json(const core::Vec2f& value, const QString& xKey, const QString& yKey) {
    QJsonObject object;
    object.insert(xKey, static_cast<double>(value.x));
    object.insert(yKey, static_cast<double>(value.y));
    return object;
}

QJsonObject colorJson(const core::ColorRGBA& color) {
    QJsonObject object;
    object.insert(QStringLiteral("r"), static_cast<int>(color.r));
    object.insert(QStringLiteral("g"), static_cast<int>(color.g));
    object.insert(QStringLiteral("b"), static_cast<int>(color.b));
    object.insert(QStringLiteral("a"), static_cast<int>(color.a));
    return object;
}

QJsonObject resourceJson(const core::ResourceSpec& resource) {
    QJsonObject object;
    object.insert(QStringLiteral("type"), QString::fromStdString(resource.type));
    object.insert(QStringLiteral("path"), QString::fromStdString(resource.path));
    object.insert(QStringLiteral("plist"), QString::fromStdString(resource.plist));
    return object;
}

void addResource(QJsonObject& resources, const QString& tag,
                 const core::ResourceSpec& resource) {
    if (resource.path.empty() && resource.plist.empty()) return;
    resources.insert(tag, resourceJson(resource));
}

QString trimTrailingSlash(QString path) {
    while (path.size() > 1 && path.endsWith(QLatin1Char('/'))) path.chop(1);
    return path;
}

QString toolResultText(const ToolResult& result) {
    const QString marker = untrustedDataMarker();
    if (result.ok) {
        const QString summary =
            result.summary.isEmpty() ? QStringLiteral("OK") : result.summary;
        return marker + QLatin1Char(' ') + summary;
    }
    QString text = marker + QLatin1Char(' ') +
                   QStringLiteral("[%1] %2").arg(result.errorCode, result.errorMessage);
    if (!result.hint.isEmpty()) text += QStringLiteral("\n") + result.hint;
    return text;
}

QJsonObject boundedStructuredContent(const QJsonObject& structured, int maxChars) {
    const QByteArray encoded =
        QJsonDocument(structured).toJson(QJsonDocument::Compact);
    if (maxChars <= 0 || encoded.size() <= maxChars) return structured;

    // Keep the envelope and error fields: they are small and tell the model what
    // failed. Only the payload is replaced with an excerpt, so the JSON handed to
    // the model never becomes a multi-hundred-kilobyte context item.
    QJsonObject bounded;
    for (const char* key : {"ok", "tool", "callId", "turnId", "timestamp", "summary",
                            "warnings", "error", "untrusted"}) {
        const QJsonValue value = structured.value(QLatin1String(key));
        if (!value.isUndefined()) bounded.insert(QLatin1String(key), value);
    }

    QString payload;
    const QJsonValue data = structured.value(QStringLiteral("data"));
    if (data.isObject()) {
        payload = QString::fromUtf8(
            QJsonDocument(data.toObject()).toJson(QJsonDocument::Compact));
    } else if (data.isArray()) {
        payload = QString::fromUtf8(
            QJsonDocument(data.toArray()).toJson(QJsonDocument::Compact));
    } else if (data.isString()) {
        payload = data.toString();
    }
    // Roughly a third of the ceiling is enough to show the shape of the result
    // (ids, names, the first page of children) without encouraging a retry that
    // asks for the same oversized dump again.
    const int excerptChars = std::max(2000, maxChars / 3);
    bounded.insert(QStringLiteral("truncated"), true);
    bounded.insert(QStringLiteral("originalChars"), static_cast<qint64>(encoded.size()));
    bounded.insert(QStringLiteral("dataExcerpt"),
                   payload.left(excerptChars) +
                       (payload.size() > excerptChars ? QStringLiteral("…")
                                                      : QString()));
    bounded.insert(
        QStringLiteral("hint"),
        QStringLiteral("结果过大，仅返回开头片段。请缩小 depth/limit、用 offset 分页，"
                       "或按 nodeId / nodeIds 精确读取，不要重复同样的调用。"));
    return bounded;
}

} // namespace csdstudio::app::agent::detail
