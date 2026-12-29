#pragma once

#include <QDialog>
#include <QString>
#include <QStringList>
#include <QVector>

#include "app/atlas/SpriteSheetDocument.h"

class QCheckBox;
class QComboBox;
class QDragEnterEvent;
class QDragMoveEvent;
class QDropEvent;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;

namespace csdstudio::core {
class WorkspacePaths;
}

namespace csdstudio::app {

class AtlasImageTable;
class AtlasPreviewWidget;

class SpriteSheetEditorDialog : public QDialog {
    Q_OBJECT

public:
    explicit SpriteSheetEditorDialog(const core::WorkspacePaths& paths,
                                     const QString& filePath,
                                     QWidget* parent = nullptr);

    bool isValid() const { return valid_; }
    QString filePath() const { return document_.filePath(); }

    // Saves unsaved edits before workspace-wide operations. Returns false on failure.
    bool saveIfDirty();
    // Re-reads the .csi and its source images after a directory refresh. Unsaved
    // edits are preserved; only thumbnails/preview caches are reloaded in that case.
    void reloadFromDisk();

signals:
    void statusMessage(const QString& text);
    void atlasGenerated(const QString& plistPath);
    // Emitted after the .csi is saved or regenerated, so the resource tree can refresh
    // its "atlas source image" badges.
    void atlasChanged(const QString& csiPath);

protected:
    void closeEvent(QCloseEvent* event) override;
    void reject() override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    void buildUi();
    void populateForm();
    void refreshTable();
    void refreshPreview();
    void applyOverflowHighlight();
    void refreshStatus();
    void updateTitle();
    void updateButtons();

    void addImagesFromDialog();
    void addPaths(const QStringList& paths);
    void removeSelectedImages();
    void moveSelectedImage(int delta);
    QVector<int> selectedRows() const;

    bool saveDocument(bool showErrors);
    bool maybeSave();
    bool generateAtlas();
    void setPinned(bool pinned);

    struct Snapshot {
        QVector<QString> images;
        CsiProperties properties;
    };
    void pushUndoSnapshot();
    void applySnapshot(const Snapshot& snapshot);
    void undo();
    void redo();
    void updateUndoButtons();
    Snapshot currentSnapshot() const;

    const core::WorkspacePaths& paths_;
    SpriteSheetDocument document_;
    bool valid_ = false;
    QVector<Snapshot> undoStack_;
    QVector<Snapshot> redoStack_;

    QLineEdit* nameEdit_ = nullptr;
    QComboBox* exportTypeCombo_ = nullptr;
    QComboBox* sortAlgorithmCombo_ = nullptr;
    QSpinBox* paddingSpin_ = nullptr;
    QComboBox* maxWidthCombo_ = nullptr;
    QComboBox* maxHeightCombo_ = nullptr;
    QCheckBox* allowRotationCheck_ = nullptr;
    QCheckBox* allowAnySizeCheck_ = nullptr;
    QCheckBox* allowTrimCheck_ = nullptr;
    QLabel* idLabel_ = nullptr;
    QLabel* versionLabel_ = nullptr;
    QLabel* pathLabel_ = nullptr;
    QLabel* statusLabel_ = nullptr;
    AtlasImageTable* imageTable_ = nullptr;
    AtlasPreviewWidget* preview_ = nullptr;
    QPushButton* saveButton_ = nullptr;
    QPushButton* pinButton_ = nullptr;
    QPushButton* undoButton_ = nullptr;
    QPushButton* redoButton_ = nullptr;
    QPushButton* removeButton_ = nullptr;
    QPushButton* upButton_ = nullptr;
    QPushButton* downButton_ = nullptr;
};

} // namespace csdstudio::app
