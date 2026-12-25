#include "app/agent/AgentBridgeSupport.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>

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

QString redactInlineSecrets(const QString& text) {
    QString out = text;
    static const QRegularExpression anthropicKey(
        QStringLiteral("\\bsk-ant-[A-Za-z0-9_-]{8,}\\b"));
    out.replace(anthropicKey, QStringLiteral("sk-ant-***"));
    // Authorization headers carry any scheme (Bearer, Basic, or a raw token).
    static const QRegularExpression authHeader(
        QStringLiteral("(?i)\\b(authorization)\\s*[:=]\\s*(?:(?:bearer|basic)\\s+)?"
                       "[A-Za-z0-9._~+/=.-]+"));
    out.replace(authHeader, QStringLiteral("Authorization: ***"));
    static const QRegularExpression bearer(
        QStringLiteral("\\bBearer\\s+[A-Za-z0-9._~+/-]{8,}=*"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(bearer, QStringLiteral("Bearer ***"));
    static const QRegularExpression basicAuth(
        QStringLiteral("\\bBasic\\s+[A-Za-z0-9+/=]{8,}"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(basicAuth, QStringLiteral("Basic ***"));

    // --flag=value / --flag value forms: a leading dash is what makes a bare
    // word like `grep token file` stay readable.
    static const QRegularExpression flagAssignment(
        QStringLiteral("(?i)(--?(?:password|passwd|token|secret|api[-_]?key))"
                       "\\s*([=:]\\s*|\\s+)(\"[^\"]*\"|'[^']*'|\\S+)"));
    // key=value / key: value forms without a dash require an explicit separator
    // so ordinary prose containing "token" is not masked.
    static const QRegularExpression keyAssignment(
        QStringLiteral("(?i)\\b(password|passwd|token|secret|api[-_]?key)"
                       "\\s*([=:])\\s*(\"[^\"]*\"|'[^']*'|\\S+)"));
    auto mask = [&out](const QRegularExpression& pattern) {
        QString masked;
        qsizetype last = 0;
        QRegularExpressionMatchIterator it = pattern.globalMatch(out);
        while (it.hasNext()) {
            const QRegularExpressionMatch match = it.next();
            masked += out.mid(last, match.capturedStart() - last);
            masked += match.captured(1) + match.captured(2) + QStringLiteral("***");
            last = match.capturedEnd();
        }
        if (last > 0) {
            masked += out.mid(last);
            out = masked;
        }
    };
    mask(flagAssignment);
    mask(keyAssignment);
    return out;
}

QString cliPermissionTarget(const QJsonObject& arguments) {
    return arguments.value(QStringLiteral("tool_name")).toString().trimmed();
}

QString cliPermissionSummary(const QJsonObject& arguments) {
    const QString target = cliPermissionTarget(arguments);
    const QJsonObject input = arguments.value(QStringLiteral("input")).toObject();
    QString detail;
    if (target == QLatin1String("Bash") || input.contains(QStringLiteral("command"))) {
        const QString command = input.value(QStringLiteral("command")).toString();
        const QString description = input.value(QStringLiteral("description")).toString();
        detail = description.isEmpty() ? command
                                       : description + QStringLiteral(": ") + command;
    } else if (input.contains(QStringLiteral("file_path"))) {
        detail = input.value(QStringLiteral("file_path")).toString();
    } else if (input.contains(QStringLiteral("pattern"))) {
        detail = input.value(QStringLiteral("pattern")).toString();
        const QString path = input.value(QStringLiteral("path")).toString();
        if (!path.isEmpty()) detail += QStringLiteral(" in ") + path;
    } else if (input.contains(QStringLiteral("url"))) {
        detail = input.value(QStringLiteral("url")).toString();
    } else {
        detail = QString::fromUtf8(compactJson(redactValue(input, 0).toObject()));
    }
    return boundedText(redactInlineSecrets(detail));
}

void addCliPermissionAuditFields(QJsonObject& entry, const QJsonObject& arguments) {
    const QString target = cliPermissionTarget(arguments);
    if (target.isEmpty()) return;
    entry.insert(QStringLiteral("cliTool"), target);
    entry.insert(QStringLiteral("cliSummary"), cliPermissionSummary(arguments));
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
