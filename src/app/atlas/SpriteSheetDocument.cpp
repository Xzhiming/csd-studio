#include "app/atlas/SpriteSheetDocument.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QXmlStreamReader>

#include <algorithm>
#include <functional>

namespace csdstudio::app {

namespace {

QString normalizedRelativePath(const QString& path) {
    QString result = QDir::fromNativeSeparators(path.trimmed());
    while (result.startsWith(QLatin1Char('/'))) result.remove(0, 1);
    return result;
}

bool parseBool(const QString& value) {
    const QString lowered = value.trimmed().toLower();
    return lowered == QLatin1String("true") || lowered == QLatin1String("1") ||
        lowered == QLatin1String("yes");
}

// Cocos Studio 图集的宽高各自取 2 的幂次（允许宽高不相等，例如 1024 × 512），
// 编辑器限制在 128..4096；非 2 的幂次向上取整。
int normalizedSide(int value) {
    if (value <= 0) return 1024;
    value = std::clamp(value, 128, 4096);
    int result = 128;
    while (result < value) result <<= 1;
    return std::min(result, 4096);
}

QString boolText(bool value) {
    return value ? QStringLiteral("True") : QStringLiteral("False");
}

QString xmlAttributeEscape(const QString& value) {
    QString escaped = value;
    escaped.replace(QLatin1Char('&'), QLatin1String("&amp;"));
    escaped.replace(QLatin1Char('"'), QLatin1String("&quot;"));
    escaped.replace(QLatin1Char('<'), QLatin1String("&lt;"));
    escaped.replace(QLatin1Char('>'), QLatin1String("&gt;"));
    return escaped;
}

} // namespace

QString SpriteSheetDocument::displayName() const {
    if (filePath_.isEmpty()) {
        return name_.isEmpty() ? QStringLiteral("未命名图集") : name_;
    }
    return QFileInfo(filePath_).fileName();
}

void SpriteSheetDocument::setName(const QString& name) {
    if (name_ == name) return;
    name_ = name;
    dirty_ = true;
}

void SpriteSheetDocument::setImages(const QVector<QString>& images) {
    QVector<QString> normalized;
    normalized.reserve(images.size());
    for (const QString& image : images) {
        const QString path = normalizedRelativePath(image);
        if (!path.isEmpty() && !normalized.contains(path)) normalized.push_back(path);
    }
    if (images_ == normalized) return;
    images_ = normalized;
    dirty_ = true;
}

void SpriteSheetDocument::setProperties(const CsiProperties& properties) {
    CsiProperties next = properties;
    next.maxWidth = normalizedSide(next.maxWidth);
    next.maxHeight = normalizedSide(next.maxHeight);
    properties_ = next;
    dirty_ = true;
}

bool SpriteSheetDocument::loadFromFile(const QString& filePath, QString* errorOut) {
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (errorOut) {
            *errorOut = QStringLiteral("无法读取图集工程：%1").arg(file.errorString());
        }
        return false;
    }

    QString name;
    QString id;
    QString version = QStringLiteral("3.10.0.0");
    CsiProperties properties;
    QVector<QString> images;

    QXmlStreamReader reader(&file);
    bool sawRoot = false;
    while (!reader.atEnd()) {
        reader.readNext();
        if (!reader.isStartElement()) continue;

        const auto element = reader.name();
        if (element == QLatin1String("PlistInfoProjectFile")) {
            sawRoot = true;
            continue;
        }
        if (element == QLatin1String("PropertyGroup")) {
            const QXmlStreamAttributes attrs = reader.attributes();
            name = attrs.value(QLatin1String("Name")).toString();
            id = attrs.value(QLatin1String("ID")).toString();
            const QString loadedVersion = attrs.value(QLatin1String("Version")).toString();
            if (!loadedVersion.isEmpty()) version = loadedVersion;
            continue;
        }
        if (element == QLatin1String("Content")) {
            const QXmlStreamAttributes attrs = reader.attributes();
            const QString exportType = attrs.value(QLatin1String("ExportType")).toString();
            const QString sortAlgorithm = attrs.value(QLatin1String("SortAlgorithm")).toString();
            if (!exportType.isEmpty()) properties.exportType = exportType;
            if (!sortAlgorithm.isEmpty()) properties.sortAlgorithm = sortAlgorithm;

            bool ok = false;
            const int padding = attrs.value(QLatin1String("PicturePadding")).toInt(&ok);
            if (ok) properties.picturePadding = padding;
            properties.allowRotation = parseBool(attrs.value(QLatin1String("AllowRotation")).toString());
            properties.allowAnySize = parseBool(attrs.value(QLatin1String("AllowAnySize")).toString());
            properties.allowTrim = parseBool(attrs.value(QLatin1String("AllowTrim")).toString());
            continue;
        }
        if (element == QLatin1String("MaxSize")) {
            const QXmlStreamAttributes attrs = reader.attributes();
            bool ok = false;
            const int width = attrs.value(QLatin1String("Width")).toInt(&ok);
            if (ok) properties.maxWidth = width;
            const int height = attrs.value(QLatin1String("Height")).toInt(&ok);
            if (ok) properties.maxHeight = height;
            continue;
        }
        if (element == QLatin1String("FilePathData")) {
            const QString path = normalizedRelativePath(
                reader.attributes().value(QLatin1String("Path")).toString());
            if (!path.isEmpty() && !images.contains(path)) images.push_back(path);
        }
    }

    if (reader.hasError()) {
        if (errorOut) {
            *errorOut = QStringLiteral("图集工程 XML 解析失败（第 %1 行）：%2")
                            .arg(reader.lineNumber())
                            .arg(reader.errorString());
        }
        return false;
    }
    if (!sawRoot) {
        if (errorOut) {
            *errorOut = QStringLiteral("不是有效的 Cocos Studio 图集工程（缺少 PlistInfoProjectFile）。");
        }
        return false;
    }

    filePath_ = filePath;
    name_ = name.isEmpty() ? QFileInfo(filePath).completeBaseName() : name;
    id_ = id;
    version_ = version;
    properties.maxWidth = normalizedSide(properties.maxWidth);
    properties.maxHeight = normalizedSide(properties.maxHeight);
    properties_ = properties;
    images_ = images;
    dirty_ = false;
    return true;
}

bool SpriteSheetDocument::saveToFile(const QString& targetPath, QString* errorOut) {
    const QString path = targetPath.isEmpty() ? filePath_ : targetPath;
    if (path.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("图集工程路径为空。");
        return false;
    }

    QDir dir = QFileInfo(path).absoluteDir();
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
        if (errorOut) {
            *errorOut = QStringLiteral("无法创建目录：%1").arg(QDir::toNativeSeparators(dir.absolutePath()));
        }
        return false;
    }

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut) {
            *errorOut = QStringLiteral("无法写入图集工程：%1").arg(file.errorString());
        }
        return false;
    }
    const QByteArray xml = toXml().toUtf8();
    if (file.write(xml) != xml.size() || !file.commit()) {
        if (errorOut) {
            *errorOut = QStringLiteral("保存图集工程失败：%1").arg(file.errorString());
        }
        return false;
    }

    filePath_ = path;
    dirty_ = false;
    return true;
}

bool SpriteSheetDocument::addImage(const QString& relativePath) {
    const QString path = normalizedRelativePath(relativePath);
    if (path.isEmpty() || images_.contains(path)) return false;
    images_.push_back(path);
    dirty_ = true;
    return true;
}

bool SpriteSheetDocument::removeImages(const QVector<int>& rows) {
    if (rows.isEmpty()) return false;
    QVector<int> sorted = rows;
    std::sort(sorted.begin(), sorted.end(), std::greater<int>());
    bool removed = false;
    for (int row : sorted) {
        if (row < 0 || row >= images_.size()) continue;
        images_.remove(row);
        removed = true;
    }
    if (removed) dirty_ = true;
    return removed;
}

bool SpriteSheetDocument::moveImage(int from, int to) {
    if (from == to || from < 0 || from >= images_.size() || to < 0 || to >= images_.size()) {
        return false;
    }
    const QString path = images_.at(from);
    images_.remove(from);
    images_.insert(to, path);
    dirty_ = true;
    return true;
}

QString SpriteSheetDocument::toXml() const {
    QString xml;
    xml.reserve(256 + images_.size() * 96);
    xml += QStringLiteral("<PlistInfoProjectFile>\n");
    xml += QStringLiteral("  <PropertyGroup Name=\"%1\" Type=\"Plist\" ID=\"%2\" Version=\"%3\" />\n")
               .arg(xmlAttributeEscape(name_), xmlAttributeEscape(id_), xmlAttributeEscape(version_));
    xml += QStringLiteral("  <Content ExportType=\"%1\" SortAlgorithm=\"%2\" PicturePadding=\"%3\" "
                          "AllowRotation=\"%4\" AllowAnySize=\"%5\" AllowTrim=\"%6\" "
                          "ctype=\"PlistInfoData\">\n")
               .arg(xmlAttributeEscape(properties_.exportType),
                    xmlAttributeEscape(properties_.sortAlgorithm),
                    QString::number(properties_.picturePadding),
                    boolText(properties_.allowRotation),
                    boolText(properties_.allowAnySize),
                    boolText(properties_.allowTrim));
    xml += QStringLiteral("    <ImageFiles>\n");
    for (const QString& image : images_) {
        xml += QStringLiteral("      <FilePathData Path=\"%1\" />\n").arg(xmlAttributeEscape(image));
    }
    xml += QStringLiteral("    </ImageFiles>\n");
    xml += QStringLiteral("    <MaxSize Width=\"%1\" Height=\"%2\" />\n")
               .arg(properties_.maxWidth)
               .arg(properties_.maxHeight);
    xml += QStringLiteral("  </Content>\n");
    xml += QStringLiteral("</PlistInfoProjectFile>\n");
    return xml;
}

} // namespace csdstudio::app
