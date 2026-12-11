#include "app/agent/AgentSessionDialogSupport.h"

#include <QBuffer>
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QMimeData>
#include <QTime>

#include "app/DragDrop.h"

namespace csdstudio::app::agent::detail {

QString formatDurationText(qint64 ms) {
    const qint64 seconds = qMax<qint64>(0, ms) / 1000;
    if (seconds < 60) return QStringLiteral("%1s").arg(seconds);
    if (seconds < 3600) {
        return QStringLiteral("%1m %2s").arg(seconds / 60).arg(seconds % 60);
    }
    return QStringLiteral("%1h %2m").arg(seconds / 3600).arg((seconds % 3600) / 60);
}

QString timestamp() {
    return QTime::currentTime().toString(QStringLiteral("HH:mm:ss"));
}

QString shortToolName(const QString& name) {
    const QString prefix = QStringLiteral("mcp__csdstudio__");
    return name.startsWith(prefix) ? name.mid(prefix.size()) : name;
}

QString activityEventLabel(const QString& event) {
    if (event == QLatin1String("turn.begin")) return QStringLiteral("轮次开始");
    if (event == QLatin1String("turn.end")) return QStringLiteral("轮次结束");
    if (event == QLatin1String("tool.call")) return QStringLiteral("工具调用");
    if (event == QLatin1String("tool.confirm")) return QStringLiteral("危险操作确认");
    if (event == QLatin1String("turn.undo")) return QStringLiteral("撤销本轮");
    if (event == QLatin1String("turn.redo")) return QStringLiteral("重做本轮");
    if (event == QLatin1String("turn.undo_document")) return QStringLiteral("撤销文档变更");
    if (event == QLatin1String("turn.force_rollback")) return QStringLiteral("强制回滚");
    return event;
}

QString joiningServers(const QJsonObject& initEvent) {
    QStringList summaries;
    for (const QJsonValue& value :
         initEvent.value(QStringLiteral("mcp_servers")).toArray()) {
        if (!value.isObject()) continue;
        const QJsonObject server = value.toObject();
        summaries.append(QStringLiteral("%1=%2")
                             .arg(server.value(QStringLiteral("name")).toString(),
                                  server.value(QStringLiteral("status")).toString()));
    }
    return summaries.join(QStringLiteral(", "));
}

QString formatJsonValue(const QJsonValue& value) {
    if (value.isDouble()) {
        const double d = value.toDouble();
        return QString::number(d, 'f', (d == static_cast<qint64>(d)) ? 0 : 2);
    }
    if (value.isBool()) return value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (value.isString()) return value.toString();
    if (value.isObject()) {
        QStringList parts;
        const QJsonObject object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it) {
            parts.append(QStringLiteral("%1=%2").arg(it.key(), formatJsonValue(it.value())));
        }
        return parts.join(QStringLiteral(", "));
    }
    if (value.isArray()) {
        QStringList parts;
        for (const QJsonValue& item : value.toArray()) parts.append(formatJsonValue(item));
        return QStringLiteral("[%1]").arg(parts.join(QStringLiteral(", ")));
    }
    return QString();
}

QString promptPlaceholder() {
    static const QString text = QStringLiteral(
        "描述要完成的修改，回车发送，Shift+回车换行；"
        "可将资源图片拖入，或截图、粘贴");
    return text;
}

QByteArray encodePromptImage(const QImage& source, QString* mimeOut) {
    if (source.isNull()) return {};
    QImage image = source;
    if (image.width() > kMaxPromptImageEdge || image.height() > kMaxPromptImageEdge) {
        image = image.scaled(kMaxPromptImageEdge, kMaxPromptImageEdge,
                             Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    const bool hasAlpha = image.hasAlphaChannel();
    for (int attempt = 0; attempt < 4; ++attempt) {
        QByteArray bytes;
        QBuffer buffer(&bytes);
        buffer.open(QIODevice::WriteOnly);
        if (hasAlpha) {
            image.save(&buffer, "PNG");
            *mimeOut = QStringLiteral("image/png");
        } else {
            image.save(&buffer, "JPEG", 85);
            *mimeOut = QStringLiteral("image/jpeg");
        }
        if (!bytes.isEmpty() && bytes.size() <= kMaxPromptImageBytes) return bytes;
        image = image.scaled(image.width() * 3 / 4, image.height() * 3 / 4,
                             Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    return {};
}

QString stagedImageReference(const QStringList& paths,
                             const QVector<BuiltinAgent::PromptImage>& images) {
    QString text = QStringLiteral(
        "\n\n附图（本轮附件已暂存为工程外的临时文件，按顺序编号；"
        "用 read_asset_image 读取下列绝对路径）：");
    for (int i = 0; i < paths.size(); ++i) {
        text += QStringLiteral("\n%1. %2").arg(i + 1).arg(paths.at(i));
        if (i < images.size() && !images.at(i).name.isEmpty()) {
            text += QStringLiteral("（%1）").arg(images.at(i).name);
        }
    }
    return text;
}

bool isImageFilePath(const QString& path) {
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("png") || suffix == QLatin1String("jpg") ||
           suffix == QLatin1String("jpeg") || suffix == QLatin1String("webp") ||
           suffix == QLatin1String("bmp");
}

bool mimeHasAttachableImage(const QMimeData* mime) {
    if (!mime) return false;
    if (mime->hasImage()) return true;
    for (const QString& path : localResourcePathsFromMime(mime)) {
        if (QFileInfo(path).isFile() && isImageFilePath(path)) return true;
    }
    return false;
}

} // namespace csdstudio::app::agent::detail
