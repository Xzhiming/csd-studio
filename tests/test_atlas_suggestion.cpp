// The atlas suggester is pure: callers probe image sizes, this test feeds them
// in and checks the grouping, naming and side estimation the tool exposes.
#include <QCoreApplication>
#include <QString>
#include <QStringList>
#include <cmath>
#include <cstdio>

#include "app/atlas/AtlasSuggestion.h"

using namespace csdstudio::app;

namespace {

AtlasCandidateImage image(const QString& path, int width, int height) {
    AtlasCandidateImage out;
    out.path = path;
    out.width = width;
    out.height = height;
    return out;
}

int failures = 0;

void expect(bool condition, const char* message) {
    if (condition) return;
    ++failures;
    std::fprintf(stderr, "FAIL: %s\n", message);
}

void expectPath(const QStringList& values, const QStringList& expected,
                const char* message) {
    expect(values == expected, message);
}

const AtlasSuggestionGroup* findGroup(const AtlasSuggestionResult& result,
                                      const QString& csiPath) {
    for (const AtlasSuggestionGroup& group : result.groups) {
        if (group.csiPath == csiPath) return &group;
    }
    return nullptr;
}

void testDirectoryAndPrefixGrouping() {
    AtlasSuggestionOptions options;
    options.sideCap = 1024;
    const AtlasSuggestionResult result = suggestAtlases(
        {image(QStringLiteral("ui/btn_ok.png"), 64, 32),
         image(QStringLiteral("ui/btn_cancel.png"), 64, 32),
         image(QStringLiteral("ui/icon_home.png"), 32, 32),
         image(QStringLiteral("ui/icon_back.png"), 32, 32),
         image(QStringLiteral("ui/single.png"), 128, 128)},
        options);

    expect(result.totalGroups == 2, "two prefix clusters");
    const AtlasSuggestionGroup* buttons =
        findGroup(result, QStringLiteral("ui/btn.csi"));
    const AtlasSuggestionGroup* icons =
        findGroup(result, QStringLiteral("ui/icon.csi"));
    expect(buttons != nullptr, "buttons atlas");
    expect(icons != nullptr, "icons atlas");
    if (buttons) {
        expectPath(buttons->images,
                   {QStringLiteral("ui/btn_cancel.png"),
                    QStringLiteral("ui/btn_ok.png")},
                   "button image order");
        expect(buttons->suggestedSide == 128, "button side");
        expect(buttons->totalPixels == 4096, "button pixels");
        expect(buttons->largestWidth == 64 && buttons->largestHeight == 32,
               "button largest");
        expect(std::abs(buttons->estimatedFill - (4896.0 / 16384.0)) < 0.001,
               "button fill");
        expect(buttons->reason.contains(QStringLiteral("padding=2")) &&
                   buttons->reason.contains(QStringLiteral("允许旋转")),
               "button reason");
    }
    if (icons) {
        expectPath(icons->images,
                   {QStringLiteral("ui/icon_back.png"),
                    QStringLiteral("ui/icon_home.png")},
                   "icon image order");
        expect(icons->suggestedSide == 128, "icon side");
    }
    expect(result.skipped.size() == 1 &&
               result.skipped.first().path == QStringLiteral("ui/single.png"),
           "single image skipped");
}

void testSharedPrefixWithNumbers() {
    const AtlasSuggestionResult result = suggestAtlases(
        {image(QStringLiteral("ui/icon_16.png"), 16, 16),
         image(QStringLiteral("ui/icon_32.png"), 16, 16)},
        AtlasSuggestionOptions{});
    expect(result.groups.size() == 1, "numeric prefix group");
    if (!result.groups.isEmpty()) {
        expect(result.groups.first().csiPath == QStringLiteral("ui/icon.csi"),
               "numeric prefix name");
    }
}

void testDirectoryFallbackAndUniqueNames() {
    AtlasSuggestionOptions options;
    options.minImagesPerGroup = 1;
    const AtlasSuggestionResult result = suggestAtlases(
        {image(QStringLiteral("ui/a1.png"), 16, 16),
         image(QStringLiteral("ui/a2.png"), 16, 16)},
        options);
    expect(result.groups.size() == 2, "two one-image clusters");
    if (result.groups.size() == 2) {
        expect(result.groups.at(0).csiPath == QStringLiteral("ui/ui.csi"),
               "directory fallback name");
        expect(result.groups.at(1).csiPath == QStringLiteral("ui/ui-2.csi"),
               "unique fallback name");
    }
}

void testSeparatorOnlyPrefix() {
    const AtlasSuggestionResult result = suggestAtlases(
        {image(QStringLiteral("ui/a_1.png"), 16, 16),
         image(QStringLiteral("ui/a_2.png"), 16, 16)},
        AtlasSuggestionOptions{});
    expect(result.groups.size() == 1, "separator-only prefix group");
    if (!result.groups.isEmpty()) {
        expect(result.groups.first().csiPath == QStringLiteral("ui/ui.csi"),
               "separator-only prefix falls back to directory name");
    }
}

void testSideCapSplitsClusters() {
    QVector<AtlasCandidateImage> images;
    for (int i = 1; i <= 5; ++i) {
        images.append(image(QStringLiteral("ui/sheet_%1.png").arg(i), 256, 256));
    }
    AtlasSuggestionOptions options;
    options.sideCap = 512;
    const AtlasSuggestionResult result = suggestAtlases(images, options);
    expect(result.totalGroups == 3, "three size-capped atlases");
    expect(result.groups.size() == 3, "three returned groups");
    if (result.groups.size() == 3) {
        expect(result.groups.at(0).csiPath == QStringLiteral("ui/sheet-1.csi"),
               "split name 1");
        expect(result.groups.at(1).images.size() == 2, "split chunk 2 size");
        expect(result.groups.at(2).images.size() == 1, "split chunk 3 size");
        expect(result.groups.at(0).suggestedSide == 512, "split side");
    }
}

void testOversizedImagesAreSkipped() {
    AtlasSuggestionOptions options;
    options.sideCap = 2048;
    const AtlasSuggestionResult result = suggestAtlases(
        {image(QStringLiteral("ui/huge.png"), 2048, 2048),
         image(QStringLiteral("ui/button_ok.png"), 32, 32),
         image(QStringLiteral("ui/button_cancel.png"), 32, 32)},
        options);
    expect(result.skipped.size() == 1 &&
               result.skipped.first().path == QStringLiteral("ui/huge.png"),
           "oversized image skipped");
    expect(result.groups.size() == 1 &&
               result.groups.first().csiPath == QStringLiteral("ui/button.csi"),
           "remaining cluster kept");
}

void testGroupCap() {
    QVector<AtlasCandidateImage> images;
    for (const QString& dir : {QStringLiteral("a"), QStringLiteral("b"),
                               QStringLiteral("c")}) {
        images.append(image(dir + QStringLiteral("/btn_1.png"), 16, 16));
        images.append(image(dir + QStringLiteral("/btn_2.png"), 16, 16));
    }
    AtlasSuggestionOptions options;
    options.maxGroups = 2;
    const AtlasSuggestionResult result = suggestAtlases(images, options);
    expect(result.totalGroups == 3, "total groups before cap");
    expect(result.groups.size() == 2, "returned groups capped");
    if (result.groups.size() == 2) {
        expect(result.groups.at(0).csiPath == QStringLiteral("a/btn.csi"),
               "cap keeps first group");
        expect(result.groups.at(1).csiPath == QStringLiteral("b/btn.csi"),
               "cap keeps second group");
    }
}

void testEmptyInput() {
    const AtlasSuggestionResult result =
        suggestAtlases({}, AtlasSuggestionOptions{});
    expect(result.groups.isEmpty(), "empty input has no groups");
    expect(result.skipped.isEmpty(), "empty input has no skips");
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);

    testDirectoryAndPrefixGrouping();
    testSharedPrefixWithNumbers();
    testDirectoryFallbackAndUniqueNames();
    testSeparatorOnlyPrefix();
    testSideCapSplitsClusters();
    testOversizedImagesAreSkipped();
    testGroupCap();
    testEmptyInput();

    if (failures == 0) {
        std::printf("test_atlas_suggestion: OK\n");
    }
    return failures == 0 ? 0 : 1;
}
