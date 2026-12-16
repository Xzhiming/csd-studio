#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>

#include <cassert>
#include <iostream>
#include <memory>

#include "app/EditorDocument.h"
#include "app/workspace/WorkspaceController.h"

using namespace csdstudio::app;

namespace {

const char* kCsd = R"(<GameProjectFile>
  <Content ctype="GameProjectContent"><Content>
    <ObjectData Name="Root" ctype="GameNodeObjectData">
      <Children/>
    </ObjectData>
  </Content></Content>
</GameProjectFile>)";

void writeFile(const QString& path) {
    QFile file(path);
    assert(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(kCsd);
    file.close();
}

std::unique_ptr<EditorDocument> open(const QString& path) {
    auto document = std::make_unique<EditorDocument>();
    QString error;
    assert(document->openFile(path, &error));
    return document;
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);

    QTemporaryDir temporary;
    assert(temporary.isValid());
    const QString firstPath = temporary.path() + QStringLiteral("/First.csd");
    const QString secondPath = temporary.path() + QStringLiteral("/Second.csd");
    const QString thirdPath = temporary.path() + QStringLiteral("/Third.csd");
    writeFile(firstPath);
    writeFile(secondPath);
    writeFile(thirdPath);

    WorkspaceController workspace;
    assert(workspace.isEmpty());
    assert(workspace.active() == nullptr);

    const int firstIndex = workspace.add(open(firstPath));
    assert(firstIndex == 0);
    assert(workspace.count() == 1);
    assert(workspace.activeIndex() == 0);
    assert(workspace.active() != nullptr);

    const int secondIndex = workspace.add(open(secondPath));
    assert(secondIndex == 1);
    assert(workspace.count() == 2);
    assert(workspace.activeIndex() == 1);

    assert(workspace.indexOfPath(firstPath) == 0);
    assert(workspace.indexOfPath(secondPath) == 1);
    assert(workspace.indexOfPath(temporary.path() + QStringLiteral("/Missing.csd")) == -1);
    assert(workspace.at(2) == nullptr);

    const int thirdIndex = workspace.add(open(thirdPath));
    assert(thirdIndex == 2);
    workspace.setActiveIndex(1);
    EditorDocument* activeBeforeMove = workspace.active();
    assert(workspace.move(0, 2));
    assert(workspace.at(0)->filePath() == secondPath);
    assert(workspace.at(1)->filePath() == thirdPath);
    assert(workspace.at(2)->filePath() == firstPath);
    assert(workspace.active() == activeBeforeMove);
    assert(workspace.activeIndex() == 0);
    assert(workspace.move(2, 0));
    assert(workspace.at(0)->filePath() == firstPath);
    assert(workspace.at(1)->filePath() == secondPath);
    assert(workspace.at(2)->filePath() == thirdPath);
    assert(workspace.active() == activeBeforeMove);
    assert(workspace.activeIndex() == 1);
    assert(workspace.move(1, 1));
    assert(!workspace.move(-1, 0));
    assert(!workspace.move(0, 3));
    assert(workspace.at(1)->filePath() == secondPath);
    std::unique_ptr<EditorDocument> third = workspace.takeAt(2);
    assert(third && third->filePath() == thirdPath);
    third.reset();
    assert(workspace.count() == 2);
    assert(workspace.activeIndex() == 1);

    workspace.setActiveIndex(0);
    assert(workspace.activeIndex() == 0);
    assert(workspace.at(-1) == nullptr);
    assert(workspace.at(2) == nullptr);

    // Removing the active document clamps the active index to what remains.
    std::unique_ptr<EditorDocument> removed = workspace.takeAt(0);
    assert(removed != nullptr);
    assert(workspace.count() == 1);
    assert(workspace.activeIndex() == 0);
    assert(workspace.at(0) != nullptr);
    assert(workspace.at(0)->filePath() == secondPath);
    removed.reset();
    assert(workspace.indexOfPath(firstPath) == -1);

    // Saving an unknown index fails without crashing.
    QString error;
    assert(!workspace.saveAt(5, &error));
    assert(!error.isEmpty());

    std::cout << "test_workspace_controller: all checks passed\n";
    return 0;
}
