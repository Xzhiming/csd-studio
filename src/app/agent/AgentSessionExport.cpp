#include "app/agent/AgentSessionExport.h"

#include <QDir>
#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>
#include <QStringList>

#include "app/agent/AgentUsageStats.h"
#include "app/agent/AgentTypes.h"

namespace csdstudio::app::agent::AgentSessionExport {

namespace {

QString singleLine(const QString& text) {
    return text.simplified();
}

QString timeText(const QString& iso, const QDateTime& fallback) {
    QDateTime when = QDateTime::fromString(iso, Qt::ISODate);
    if (!when.isValid()) when = fallback;
    return when.toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"));
}

QString inlineCode(const QString& text) {
    QString value = text;
    value.replace(QLatin1Char('\n'), QLatin1Char(' '));
    if (!value.contains(QLatin1Char('`'))) {
        return QLatin1Char('`') + value + QLatin1Char('`');
    }
    return QStringLiteral("`` %1 ``").arg(value);
}

QString indented(const QString& text) {
    QString out;
    const QStringList lines = text.split(QLatin1Char('\n'));
    for (const QString& line : lines) {
        out += QStringLiteral("    ") + line + QLatin1Char('\n');
    }
    return out;
}

QString formatValue(const QJsonValue& value) {
    if (value.isString()) return value.toString();
    if (value.isBool()) return value.toBool() ? QStringLiteral("true")
                                              : QStringLiteral("false");
    if (value.isDouble()) {
        const double number = value.toDouble();
        return number == static_cast<qint64>(number)
                   ? QString::number(static_cast<qint64>(number))
                   : QString::number(number);
    }
    if (value.isNull() || value.isUndefined()) return QStringLiteral("null");
    if (value.isArray()) {
        return QString::fromUtf8(
            QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact));
    }
    if (value.isObject()) {
        return QString::fromUtf8(
            QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));
    }
    return QString();
}

// An export leaves the machine, so strip the two things that are private but
// not part of the conversation: the user's home directory and obvious API
// tokens. Applied to the rendered document as a whole, so paths quoted by tool
// results and system lines are covered too, not just the metadata header.
QString redactText(const QString& text) {
    QString out = text;
    const QString home = QDir::homePath();
    if (home.size() > 1) {
        // Both separators, because a Windows session can be exported and read
        // elsewhere. Windows is also case-insensitive: a path the user typed
        // in different case still names the same home directory.
        const QStringList variants = {home, QDir::toNativeSeparators(home)};
        for (const QString& variant : variants) {
            if (variant.isEmpty()) continue;
#if defined(Q_OS_WIN)
            out.replace(QRegularExpression(
                            QRegularExpression::escape(variant),
                            QRegularExpression::CaseInsensitiveOption),
                        QStringLiteral("~"));
#else
            out.replace(variant, QStringLiteral("~"));
#endif
        }
    }
    static const QRegularExpression anthropicKey(
        QStringLiteral("\\bsk-ant-[A-Za-z0-9_-]{8,}\\b"));
    // Plain text markers: "***" would open/close Markdown emphasis and could
    // restyle the rest of the exported document.
    out.replace(anthropicKey, QStringLiteral("sk-ant-REDACTED"));
    static const QRegularExpression bearerToken(
        QStringLiteral("\\bBearer\\s+[A-Za-z0-9._~+/-]{20,}=*"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(bearerToken, QStringLiteral("Bearer REDACTED"));
    return out;
}

QString runModeLabel(const QString& mode) {
    if (mode == QLatin1String("cli")) return QStringLiteral("Claude Code CLI");
    if (mode == QLatin1String("builtin")) return QStringLiteral("内置 Agent");
    return mode;
}

QString profileLabel(const QString& profile) {
    // Unknown values (a transcript written by a newer build) pass through
    // verbatim rather than being mislabelled as 只读. Fully qualified because
    // this namespace has its own profileLabel.
    const csdstudio::app::agent::Profile parsed =
        csdstudio::app::agent::profileFromName(profile,
                                               csdstudio::app::agent::Profile::Read);
    if (csdstudio::app::agent::profileName(parsed) != profile.trimmed().toLower()) {
        return profile;
    }
    return csdstudio::app::agent::profileLabel(parsed);
}

QString usageText(const QJsonObject& usage) {
    // Share the panel's wording so the exported line matches what the session
    // actually showed, including "费用未定价" for sessions whose cost was never
    // reported (omitting it would read as free).
    QJsonObject meta;
    meta.insert(QStringLiteral("usage"), usage);
    return sessionUsageDetail(sessionUsageFromMeta(meta));
}

QString toolStatus(const QJsonObject& entry) {
    if (!entry.value(QStringLiteral("settled")).toBool()) {
        return QStringLiteral("未完成");
    }
    QString status = entry.value(QStringLiteral("ok")).toBool()
                         ? QStringLiteral("OK")
                         : QStringLiteral("失败");
    const qint64 duration =
        entry.value(QStringLiteral("durationMs")).toInteger(-1);
    if (duration >= 0) status += QStringLiteral(" · %1 ms").arg(duration);
    return status;
}

QString transcriptMarkdown(const QJsonArray& entries) {
    QString out;
    for (const QJsonValue& value : entries) {
        if (!value.isObject()) continue;
        const QJsonObject entry = value.toObject();
        const QString kind = entry.value(QStringLiteral("kind")).toString();
        const QString text = entry.value(QStringLiteral("text")).toString();
        if (kind == QLatin1String("user")) {
            if (text.trimmed().isEmpty()) continue;
            out += QStringLiteral("### 用户\n\n%1\n\n").arg(text.trimmed());
        } else if (kind == QLatin1String("assistant")) {
            if (text.trimmed().isEmpty()) continue;
            out += QStringLiteral("### Agent\n\n%1\n\n").arg(text.trimmed());
        } else if (kind == QLatin1String("system")) {
            if (text.trimmed().isEmpty()) continue;
            QStringList quoted;
            const QStringList lines = text.split(QLatin1Char('\n'));
            for (const QString& line : lines) {
                quoted << QStringLiteral("> ") + line;
            }
            out += quoted.join(QLatin1Char('\n')) + QStringLiteral("\n\n");
        } else if (kind == QLatin1String("tool")) {
            const QString tool = entry.value(QStringLiteral("tool")).toString();
            out += QStringLiteral("### 工具 %1 · %2\n\n")
                       .arg(inlineCode(tool), toolStatus(entry));
            const QString input =
                entry.value(QStringLiteral("inputText")).toString();
            if (!input.isEmpty()) {
                out += QStringLiteral("参数：\n\n") + indented(input) + QLatin1Char('\n');
            }
            const QString summary =
                entry.value(QStringLiteral("summary")).toString();
            if (!summary.isEmpty()) {
                out += QStringLiteral("结果：\n\n") + indented(summary) + QLatin1Char('\n');
            }
            if (entry.value(QStringLiteral("hasImage")).toBool()) {
                out += QStringLiteral("（截图/图片未随会话保存）\n\n");
            }
        }
    }
    return out;
}

QString reviewMarkdown(const QJsonObject& review) {
    if (review.isEmpty()) {
        return QStringLiteral("## Review\n\n本轮没有 Review 快照。\n");
    }
    QString out = QStringLiteral("## Review\n\n");
    QString header = QStringLiteral("- 轮次：%1 · 状态：%2")
                         .arg(review.value(QStringLiteral("turnId")).toString(),
                              review.value(QStringLiteral("status")).toString());
    const qint64 duration =
        review.value(QStringLiteral("durationMs")).toInteger(-1);
    if (duration >= 0) header += QStringLiteral(" · 耗时 %1 ms").arg(duration);
    out += header + QLatin1Char('\n');

    const QJsonArray changes =
        review.value(QStringLiteral("nodeChanges")).toArray();
    if (!changes.isEmpty()) {
        out += QStringLiteral("\n### 节点变更\n\n");
        QStringList docOrder;
        QMap<QString, QStringList> rowsByDoc;
        for (const QJsonValue& value : changes) {
            const QJsonObject change = value.toObject();
            const QString docId =
                change.value(QStringLiteral("docId")).toString();
            if (!rowsByDoc.contains(docId)) docOrder << docId;
            QString nodeLine = QStringLiteral("  - %1 · %2")
                                   .arg(change.value(QStringLiteral("nodeName"))
                                            .toString(),
                                        change.value(QStringLiteral("action"))
                                            .toString());
            rowsByDoc[docId] << nodeLine;
            for (const QJsonValue& propertyValue :
                 change.value(QStringLiteral("changes")).toArray()) {
                const QJsonObject property = propertyValue.toObject();
                rowsByDoc[docId] << QStringLiteral("    - %1: %2 → %3")
                                        .arg(inlineCode(property.value(
                                                 QStringLiteral("property"))
                                                 .toString()),
                                             inlineCode(formatValue(
                                                 property.value(QStringLiteral("before")))),
                                             inlineCode(formatValue(
                                                 property.value(QStringLiteral("after")))));
            }
        }
        for (const QString& docId : docOrder) {
            out += QStringLiteral("- **%1**\n")
                       .arg(docId.isEmpty() ? QStringLiteral("文件 / 资源")
                                            : singleLine(docId));
            out += rowsByDoc.value(docId).join(QLatin1Char('\n')) + QLatin1Char('\n');
        }
    }

    const QJsonArray calls = review.value(QStringLiteral("toolCalls")).toArray();
    if (!calls.isEmpty()) {
        out += QStringLiteral("\n### 工具调用\n\n");
        for (const QJsonValue& value : calls) {
            const QJsonObject call = value.toObject();
            const bool ok = call.value(QStringLiteral("ok")).toBool();
            QString line = QStringLiteral("- %1 · %2")
                               .arg(inlineCode(call.value(QStringLiteral("tool"))
                                                   .toString()),
                                    ok ? QStringLiteral("OK")
                                       : QStringLiteral("失败 %1").arg(
                                             call.value(QStringLiteral("errorCode"))
                                                 .toString()));
            const qint64 ms =
                call.value(QStringLiteral("durationMs")).toInteger(-1);
            if (ms >= 0) line += QStringLiteral(" · %1 ms").arg(ms);
            const QString summary =
                singleLine(call.value(QStringLiteral("summary")).toString());
            if (!summary.isEmpty()) line += QStringLiteral(" · %1").arg(summary);
            out += line + QLatin1Char('\n');
        }
    }
    return out;
}

} // namespace

QString suggestedFileName(const QDateTime& when) {
    return QStringLiteral("agent-session-%1.md")
        .arg(when.toString(QStringLiteral("yyyyMMdd-HHmmss")));
}

QString toMarkdown(const SessionInfo& info, const QJsonArray& entries,
                   const QJsonObject& review) {
    QString out = QStringLiteral("# CSD Studio Agent 会话\n\n");
    if (!info.sessionLabel.isEmpty()) {
        out += QStringLiteral("- 会话：%1\n").arg(singleLine(info.sessionLabel));
    }
    if (!info.projectRoot.isEmpty()) {
        out += QStringLiteral("- 项目：%1\n").arg(singleLine(info.projectRoot));
    }
    out += QStringLiteral("- 时间：%1\n")
               .arg(timeText(info.updatedAt, QDateTime::currentDateTime()));
    if (!info.runMode.isEmpty()) {
        out += QStringLiteral("- 运行方式：%1\n").arg(runModeLabel(info.runMode));
    }
    if (!info.model.isEmpty()) {
        out += QStringLiteral("- 模型：%1\n").arg(singleLine(info.model));
    }
    if (!info.profile.isEmpty()) {
        out += QStringLiteral("- 权限：%1\n").arg(profileLabel(info.profile));
    }
    const QString usage = usageText(info.usage);
    if (!usage.isEmpty()) out += QStringLiteral("- 用量：%1\n").arg(usage);

    out += QStringLiteral("\n## 对话\n\n");
    const QString transcript = transcriptMarkdown(entries);
    out += transcript.isEmpty() ? QStringLiteral("（没有对话记录）\n\n")
                                : transcript;

    out += QStringLiteral("---\n\n");
    out += reviewMarkdown(review);
    return redactText(out);
}

} // namespace csdstudio::app::agent::AgentSessionExport
