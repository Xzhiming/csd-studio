// Paths in agent messages arrive in several shapes: CSD-root relative, project
// relative ("cocosstudio/…"), absolute, file:// URLs, or a bare file name from
// an old transcript. The resolver must turn each into a file the editor can
// open, and must not invent a path for a missing file.
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QUrl>
#include <cstdio>

#include "app/agent/AgentPathResolution.h"

using namespace csdstudio::app::agent;

namespace {

int failures = 0;

void check(bool ok, const char* label) {
    if (ok) return;
    ++failures;
    std::fprintf(stderr, "FAIL: %s\n", label);
}

void expectEq(const QString& actual, const QString& expected, const char* label) {
    if (actual == expected) return;
    ++failures;
    std::fprintf(stderr, "FAIL: %s\n  expected: %s\n  actual:   %s\n", label,
                 expected.toUtf8().constData(), actual.toUtf8().constData());
}

bool writeFile(const QString& path) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return false;
    file.write("<GameFile/>\n");
    return true;
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    QTemporaryDir tmp;
    if (!tmp.isValid()) {
        std::fprintf(stderr, "FAIL: temporary dir\n");
        return 1;
    }
    const QString project = tmp.path();
    const QString csdRoot = project + QStringLiteral("/cocosstudio");
    const QString resRoot = project + QStringLiteral("/res");
    const QString mainCsd = csdRoot + QStringLiteral("/ui/Main.csd");
    const QString nestedCsd =
        csdRoot + QStringLiteral("/fishing/a/DepartureSupport.csd");
    const QString prefixedCsd =
        csdRoot + QStringLiteral("/fishing/a/Prefixed.csd");
    const QString spacedDir = project + QStringLiteral("/My Project");
    const QString spacedCsd = spacedDir + QStringLiteral("/Scene.csd");
    check(writeFile(mainCsd), "create main.csd");
    check(writeFile(nestedCsd), "create nested.csd");
    check(writeFile(prefixedCsd), "create prefixed.csd");
    check(writeFile(spacedCsd), "create spaced.csd");
    check(QDir().mkpath(csdRoot + QStringLiteral("/emptyDir")), "create dir");

    const QStringList bases = {csdRoot, project, resRoot};

    expectEq(resolveConversationPath(QStringLiteral("ui/Main.csd"), bases), mainCsd,
             "CSD-root relative");
    expectEq(resolveConversationPath(QStringLiteral("./ui/Main.csd"), bases), mainCsd,
             "dot-prefixed relative");
    // Models write both "fishing/…" and "cocosstudio/fishing/…"; the latter is
    // relative to the project, not the CSD root.
    expectEq(resolveConversationPath(
                 QStringLiteral("cocosstudio/fishing/a/Prefixed.csd"), bases),
             prefixedCsd, "project relative with cocosstudio prefix");
    expectEq(resolveConversationPath(mainCsd, bases), mainCsd, "absolute path");
    expectEq(
        resolveConversationPath(QUrl::fromLocalFile(mainCsd).toString(), bases),
        mainCsd, "file:// URL");
    expectEq(
        resolveConversationPath(QUrl::fromLocalFile(spacedCsd).toString(), bases),
        spacedCsd, "percent-encoded file URL");
    expectEq(resolveConversationPath(QStringLiteral("ui/Missing.csd"), bases),
             QString(), "missing relative");
    expectEq(resolveConversationPath(QStringLiteral("emptyDir"), bases), QString(),
             "directories are not opened");

    // Bare names: an open document wins over a same-named file at the CSD root,
    // and a closed document is found by searching the CSD root.
    const QString rootCopy = csdRoot + QStringLiteral("/DepartureSupport.csd");
    check(writeFile(rootCopy), "create root copy");
    const QStringList openFiles = {nestedCsd};
    expectEq(resolveConversationPath(QStringLiteral("DepartureSupport.csd"), bases,
                                     openFiles, csdRoot),
             nestedCsd, "bare name prefers an open document");
    check(QFile::remove(rootCopy), "remove root copy");
    const QString otherCopy = project + QStringLiteral("/other/DepartureSupport.csd");
    check(writeFile(otherCopy), "create other copy");
    expectEq(resolveConversationPath(QStringLiteral("DepartureSupport.csd"), bases,
                                     QStringList(), csdRoot),
             nestedCsd, "bare name searches the CSD root");
    expectEq(resolveConversationPath(QStringLiteral("Missing.csd"), bases,
                                     QStringList(), csdRoot),
             QString(), "bare missing name");

    if (failures == 0) std::printf("test_agent_path_resolution: OK\n");
    return failures == 0 ? 0 : 1;
}