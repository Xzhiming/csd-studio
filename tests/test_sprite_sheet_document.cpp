#include "app/atlas/SpriteSheetDocument.h"

#include <QDebug>
#include <QFile>
#include <QTemporaryDir>

using csdstudio::app::SpriteSheetDocument;

namespace {

bool writeFile(const QString& path, const QString& text) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    return file.write(text.toUtf8()) == text.toUtf8().size();
}

bool expect(bool condition, const char* message) {
    if (!condition) qCritical().noquote() << "FAILED:" << message;
    return condition;
}

} // namespace

int main() {
    QTemporaryDir tempDir;
    if (!expect(tempDir.isValid(), "temporary directory")) return 1;

    const QString sourcePath = tempDir.filePath(QStringLiteral("atlas.csi"));
    const QString xml = QStringLiteral(
        "<PlistInfoProjectFile>\n"
        "  <PropertyGroup Name=\"UIAtlas\" Type=\"Plist\" ID=\"atlas-id\" Version=\"3.10.0.0\" />\n"
        "  <Content ExportType=\"Png\" SortAlgorithm=\"MaxRects\" PicturePadding=\"2\" "
        "AllowRotation=\"True\" AllowAnySize=\"False\" AllowTrim=\"True\" "
        "ctype=\"PlistInfoData\">\n"
        "    <ImageFiles>\n"
        "      <FilePathData Path=\"ui/a.png\" />\n"
        "      <FilePathData Path=\"ui/b.png\" />\n"
        "    </ImageFiles>\n"
        "    <MaxSize Width=\"1024\" Height=\"512\" />\n"
        "  </Content>\n"
        "</PlistInfoProjectFile>\n");
    if (!expect(writeFile(sourcePath, xml), "write source csi")) return 1;

    SpriteSheetDocument document;
    QString error;
    if (!expect(document.loadFromFile(sourcePath, &error), "load csi")) {
        qCritical().noquote() << error;
        return 1;
    }
    if (!expect(!document.isDirty(), "fresh document is clean")) return 1;
    if (!expect(document.name() == QStringLiteral("UIAtlas"), "name")) return 1;
    if (!expect(document.id() == QStringLiteral("atlas-id"), "id")) return 1;
    if (!expect(document.version() == QStringLiteral("3.10.0.0"), "version")) return 1;
    if (!expect(document.images().size() == 2, "image count")) return 1;
    if (!expect(document.images().at(0) == QStringLiteral("ui/a.png"), "first image")) return 1;
    if (!expect(document.properties().picturePadding == 2, "padding")) return 1;
    if (!expect(document.properties().allowRotation, "rotation")) return 1;
    if (!expect(!document.properties().allowAnySize, "any size")) return 1;
    if (!expect(document.properties().allowTrim, "trim")) return 1;
    if (!expect(document.properties().maxWidth == 1024, "max width")) return 1;
    if (!expect(document.properties().maxHeight == 512, "non-square max height kept")) return 1;

    if (!expect(document.addImage(QStringLiteral("ui/c.png")), "add image")) return 1;
    if (!expect(document.isDirty(), "add marks dirty")) return 1;
    if (!expect(!document.addImage(QStringLiteral("ui/c.png")), "duplicate rejected")) return 1;
    if (!expect(document.moveImage(2, 0), "move image")) return 1;
    if (!expect(document.images().at(0) == QStringLiteral("ui/c.png"), "moved image")) return 1;
    if (!expect(document.removeImages(QVector<int>{1}), "remove image")) return 1;
    if (!expect(document.images().size() == 2, "image count after remove")) return 1;
    if (!expect(document.images().at(0) == QStringLiteral("ui/c.png"), "first after remove")) return 1;
    if (!expect(document.images().at(1) == QStringLiteral("ui/b.png"), "second after remove")) return 1;

    document.setName(QStringLiteral("Renamed Atlas"));
    document.properties().picturePadding = 4;
    document.properties().allowRotation = false;
    document.properties().maxWidth = 2048;
    document.properties().maxHeight = 2048;

    const QString savedPath = tempDir.filePath(QStringLiteral("saved.csi"));
    if (!expect(document.saveToFile(savedPath, &error), "save csi")) {
        qCritical().noquote() << error;
        return 1;
    }
    if (!expect(!document.isDirty(), "save clears dirty")) return 1;

    SpriteSheetDocument reloaded;
    if (!expect(reloaded.loadFromFile(savedPath, &error), "reload csi")) {
        qCritical().noquote() << error;
        return 1;
    }
    if (!expect(reloaded.name() == QStringLiteral("Renamed Atlas"), "reloaded name")) return 1;
    if (!expect(reloaded.properties().picturePadding == 4, "reloaded padding")) return 1;
    if (!expect(!reloaded.properties().allowRotation, "reloaded rotation")) return 1;
    if (!expect(reloaded.properties().maxWidth == 2048, "reloaded max width")) return 1;
    if (!expect(reloaded.images().size() == 2, "reloaded image count")) return 1;
    if (!expect(reloaded.images().at(0) == QStringLiteral("ui/c.png"), "reloaded first image")) return 1;
    if (!expect(reloaded.images().at(1) == QStringLiteral("ui/b.png"), "reloaded second image")) return 1;

    const QString serialized = reloaded.toXml();
    if (!expect(serialized.contains(QStringLiteral("<FilePathData Path=\"ui/c.png\" />")),
                "serialized image path")) {
        return 1;
    }
    if (!expect(serialized.contains(QStringLiteral("PicturePadding=\"4\"")),
                "serialized padding")) {
        return 1;
    }

    const QString missingImagesPath = tempDir.filePath(QStringLiteral("empty.csi"));
    const QString emptyXml = QStringLiteral(
        "<PlistInfoProjectFile>\n"
        "  <PropertyGroup Name=\"Empty\" Type=\"Plist\" ID=\"empty-id\" Version=\"3.10.0.0\" />\n"
        "  <Content ExportType=\"Png\" SortAlgorithm=\"MaxRects\" PicturePadding=\"0\" "
        "AllowRotation=\"False\" AllowAnySize=\"True\" AllowTrim=\"False\" "
        "ctype=\"PlistInfoData\">\n"
        "    <MaxSize Width=\"256\" Height=\"256\" />\n"
        "  </Content>\n"
        "</PlistInfoProjectFile>\n");
    if (!expect(writeFile(missingImagesPath, emptyXml), "write empty csi")) return 1;
    SpriteSheetDocument empty;
    if (!expect(empty.loadFromFile(missingImagesPath, &error), "load csi without ImageFiles")) {
        qCritical().noquote() << error;
        return 1;
    }
    if (!expect(empty.images().isEmpty(), "missing ImageFiles => empty list")) return 1;
    if (!expect(empty.properties().allowAnySize, "empty any size")) return 1;
    if (!expect(empty.properties().maxWidth == 256 && empty.properties().maxHeight == 256,
                "empty square size")) {
        return 1;
    }

    const QString oddSizePath = tempDir.filePath(QStringLiteral("odd.csi"));
    const QString oddXml = QStringLiteral(
        "<PlistInfoProjectFile>\n"
        "  <PropertyGroup Name=\"Odd\" Type=\"Plist\" ID=\"odd-id\" Version=\"3.10.0.0\" />\n"
        "  <Content ExportType=\"Png\" SortAlgorithm=\"MaxRects\" PicturePadding=\"0\" "
        "AllowRotation=\"False\" AllowAnySize=\"False\" AllowTrim=\"False\" "
        "ctype=\"PlistInfoData\">\n"
        "    <MaxSize Width=\"300\" Height=\"200\" />\n"
        "  </Content>\n"
        "</PlistInfoProjectFile>\n");
    if (!expect(writeFile(oddSizePath, oddXml), "write odd csi")) return 1;
    SpriteSheetDocument odd;
    if (!expect(odd.loadFromFile(oddSizePath, &error), "load odd csi")) return 1;
    if (!expect(odd.properties().maxWidth == 512 && odd.properties().maxHeight == 256,
                "odd size rounded up per axis to powers of two")) {
        return 1;
    }

    const QString hugeSizePath = tempDir.filePath(QStringLiteral("huge.csi"));
    const QString hugeXml = QStringLiteral(
        "<PlistInfoProjectFile>\n"
        "  <PropertyGroup Name=\"Huge\" Type=\"Plist\" ID=\"huge-id\" Version=\"3.10.0.0\" />\n"
        "  <Content ExportType=\"Png\" SortAlgorithm=\"MaxRects\" PicturePadding=\"0\" "
        "AllowRotation=\"False\" AllowAnySize=\"False\" AllowTrim=\"False\" "
        "ctype=\"PlistInfoData\">\n"
        "    <MaxSize Width=\"8192\" Height=\"8192\" />\n"
        "  </Content>\n"
        "</PlistInfoProjectFile>\n");
    if (!expect(writeFile(hugeSizePath, hugeXml), "write huge csi")) return 1;
    SpriteSheetDocument huge;
    if (!expect(huge.loadFromFile(hugeSizePath, &error), "load huge csi")) return 1;
    if (!expect(huge.properties().maxWidth == 4096 && huge.properties().maxHeight == 4096,
                "size clamped to 4096 square")) {
        return 1;
    }

    const QString malformedPath = tempDir.filePath(QStringLiteral("bad.csi"));
    if (!expect(writeFile(malformedPath, QStringLiteral("<NotAnAtlas/>\n")), "write bad csi")) {
        return 1;
    }
    SpriteSheetDocument malformed;
    if (!expect(!malformed.loadFromFile(malformedPath, &error), "reject non-atlas root")) return 1;

    return 0;
}
