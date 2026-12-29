#include "app/atlas/SpriteSheetEditorDialog.h"
#include "app/PlatformText.h"

#include "app/DragDrop.h"
#include "app/ImageViewerDialog.h"
#include "app/PathUtils.h"
#include "app/atlas/AtlasExporter.h"
#include "app/atlas/AtlasPreviewWidget.h"
#include "core/workspace/WorkspacePaths.h"

#include <QCheckBox>
#include <QCloseEvent>
#include <QColor>
#include <QComboBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QImage>
#include <QImageReader>
#include <QItemSelection>
#include <QItemSelectionModel>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPixmap>
#include <QPushButton>
#include <QSettings>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSet>
#include <QSplitter>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <filesystem>
#include <functional>

namespace csdstudio::app {

class AtlasImageTable : public QTableWidget {
public:
    explicit AtlasImageTable(QWidget* parent = nullptr) : QTableWidget(parent) {
        setAcceptDrops(true);
        viewport()->setAcceptDrops(true);
        setDragDropMode(QAbstractItemView::DropOnly);
        setDefaultDropAction(Qt::CopyAction);
        setDropIndicatorShown(true);
        setDragDropOverwriteMode(false);
    }

    std::function<void(const QStringList&)> filesDropped;

protected:
    void dragEnterEvent(QDragEnterEvent* event) override {
        if (!localResourcePathsFromMime(event->mimeData()).isEmpty()) {
            event->acceptProposedAction();
            return;
        }
        QTableWidget::dragEnterEvent(event);
    }

    void dragMoveEvent(QDragMoveEvent* event) override {
        if (!localResourcePathsFromMime(event->mimeData()).isEmpty()) {
            event->acceptProposedAction();
            return;
        }
        QTableWidget::dragMoveEvent(event);
    }

    void dropEvent(QDropEvent* event) override {
        const QStringList paths = localResourcePathsFromMime(event->mimeData());
        if (!paths.isEmpty()) {
            if (filesDropped) filesDropped(paths);
            event->acceptProposedAction();
            return;
        }
        QTableWidget::dropEvent(event);
    }
};

namespace {

QString resolvedPath(const core::WorkspacePaths& paths, const QString& relativePath) {
    const std::filesystem::path resolved = paths.resolveAsset(relativePath.toStdString());
    return resolved.empty() ? QString() : pathToQString(resolved);
}

QStringList droppedAtlasImages(const QMimeData* mime) {
    QStringList images;
    for (const QString& path : localResourcePathsFromMime(mime)) {
        const QFileInfo info(path);
        if (!info.isFile()) continue;
        const QString suffix = info.suffix().toLower();
        if (suffix == QLatin1String("png") || suffix == QLatin1String("jpg") ||
            suffix == QLatin1String("jpeg")) {
            images.push_back(path);
        }
    }
    return images;
}

QIcon thumbnailIcon(const QString& absolutePath, QSize* imageSize) {
    QImageReader reader(absolutePath);
    reader.setAutoTransform(true);
    const QSize sourceSize = reader.size();
    if (!sourceSize.isValid()) return {};

    if (imageSize) *imageSize = sourceSize;
    QSize targetSize = sourceSize.scaled(44, 28, Qt::KeepAspectRatio);
    targetSize = targetSize.expandedTo(QSize(1, 1));
    reader.setScaledSize(targetSize);
    const QImage image = reader.read();
    if (image.isNull()) return {};
    return QIcon(QPixmap::fromImage(image));
}

} // namespace

SpriteSheetEditorDialog::SpriteSheetEditorDialog(const core::WorkspacePaths& paths,
                                                 const QString& filePath,
                                                 QWidget* parent)
    : QDialog(parent), paths_(paths) {
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowModality(Qt::NonModal);
    setWindowTitle(QStringLiteral("图集编辑器"));
    setAcceptDrops(true);
    // Remember the user's pin preference across atlas editor sessions.
    setWindowFlag(Qt::WindowStaysOnTopHint,
                  QSettings().value(QStringLiteral("atlasEditor/alwaysOnTop"), false).toBool());
    resize(1120, 720);

    buildUi();

    QString error;
    if (!document_.loadFromFile(filePath, &error)) {
        QMessageBox::warning(this, QStringLiteral("无法打开图集"), error);
        return;
    }

    valid_ = true;
    populateForm();
    refreshTable();
    refreshPreview();
    updateTitle();
}

void SpriteSheetEditorDialog::buildUi() {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    auto* header = new QHBoxLayout();
    header->setSpacing(8);
    pathLabel_ = new QLabel(this);
    pathLabel_->setStyleSheet(QStringLiteral("color: #9aa0ab; font-size: 11px;"));
    pathLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    header->addWidget(pathLabel_, 1);

    pinButton_ = new QPushButton(this);
    pinButton_->setObjectName(QStringLiteral("atlas-pin"));
    pinButton_->setCheckable(true);
    const bool pinned = windowFlags().testFlag(Qt::WindowStaysOnTopHint);
    pinButton_->setChecked(pinned);
    pinButton_->setText(pinned ? QStringLiteral("已置顶") : QStringLiteral("置顶"));
    pinButton_->setToolTip(
        QStringLiteral("窗口保持在其它窗口之上，方便从资源树连续拖入素材（会记住设置）"));
    connect(pinButton_, &QPushButton::toggled, this,
            [this](bool checked) { setPinned(checked); });
    header->addWidget(pinButton_);
    root->addLayout(header);

    auto* splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);

    auto* left = new QWidget(splitter);
    auto* leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    leftLayout->setSpacing(8);

    auto* propertyGroup = new QGroupBox(QStringLiteral("图集属性"), this);
    auto* propertyForm = new QFormLayout(propertyGroup);
    propertyForm->setContentsMargins(10, 12, 10, 10);
    propertyForm->setSpacing(6);
    propertyForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    nameEdit_ = new QLineEdit(propertyGroup);
    propertyForm->addRow(QStringLiteral("工程名称"), nameEdit_);

    exportTypeCombo_ = new QComboBox(propertyGroup);
    exportTypeCombo_->setEditable(true);
    exportTypeCombo_->addItems({QStringLiteral("Png"), QStringLiteral("Jpg")});
    exportTypeCombo_->setToolTip(QStringLiteral("写入 Content/@ExportType，Cocos Studio 3.10 常用 Png"));
    propertyForm->addRow(QStringLiteral("导出格式"), exportTypeCombo_);

    sortAlgorithmCombo_ = new QComboBox(propertyGroup);
    sortAlgorithmCombo_->setEditable(true);
    sortAlgorithmCombo_->addItem(QStringLiteral("MaxRects"));
    sortAlgorithmCombo_->setToolTip(QStringLiteral("写入 Content/@SortAlgorithm；预览始终按 MaxRects 估算"));
    propertyForm->addRow(QStringLiteral("排序算法"), sortAlgorithmCombo_);

    paddingSpin_ = new QSpinBox(propertyGroup);
    paddingSpin_->setRange(0, 64);
    paddingSpin_->setSuffix(QStringLiteral(" px"));
    paddingSpin_->setToolTip(
        QStringLiteral("不同纹理之间的间隔，同时保留图集四周留白；对应 Content/@PicturePadding"));
    propertyForm->addRow(QStringLiteral("纹理间隔"), paddingSpin_);

    auto* sizeRow = new QWidget(propertyGroup);
    auto* sizeLayout = new QHBoxLayout(sizeRow);
    sizeLayout->setContentsMargins(0, 0, 0, 0);
    sizeLayout->setSpacing(6);
    maxWidthCombo_ = new QComboBox(sizeRow);
    maxWidthCombo_->setObjectName(QStringLiteral("atlas-max-width"));
    maxHeightCombo_ = new QComboBox(sizeRow);
    maxHeightCombo_->setObjectName(QStringLiteral("atlas-max-height"));
    for (int side = 128; side <= 4096; side *= 2) {
        maxWidthCombo_->addItem(QString::number(side), side);
        maxHeightCombo_->addItem(QString::number(side), side);
    }
    const QString sizeToolTip =
        QStringLiteral("2D 纹理宽高各自为 2 的幂次（128..4096），可不相等，"
                       "例如 512 × 256；最大 4096 × 4096");
    maxWidthCombo_->setToolTip(sizeToolTip);
    maxHeightCombo_->setToolTip(sizeToolTip);
    sizeLayout->addWidget(maxWidthCombo_);
    auto* sizeTimes = new QLabel(QStringLiteral("×"), sizeRow);
    sizeLayout->addWidget(sizeTimes);
    sizeLayout->addWidget(maxHeightCombo_);
    sizeLayout->addStretch(1);
    propertyForm->addRow(QStringLiteral("图集尺寸"), sizeRow);

    auto* flagsRow = new QWidget(propertyGroup);
    auto* flagsLayout = new QHBoxLayout(flagsRow);
    flagsLayout->setContentsMargins(0, 0, 0, 0);
    flagsLayout->setSpacing(10);
    allowRotationCheck_ = new QCheckBox(QStringLiteral("允许旋转"), flagsRow);
    allowAnySizeCheck_ = new QCheckBox(QStringLiteral("允许任意尺寸"), flagsRow);
    allowTrimCheck_ = new QCheckBox(QStringLiteral("裁剪透明边 (Alpha)"), flagsRow);
    allowRotationCheck_->setToolTip(
        QStringLiteral("允许 MaxRects 将纹理旋转 90° 以更紧凑地打包"));
    allowAnySizeCheck_->setToolTip(
        QStringLiteral("写入 .csi 的 AllowAnySize；预览/生成使用上方宽高（各自 2 的幂次）"));
    allowTrimCheck_->setToolTip(
        QStringLiteral("打包前裁剪透明边缘，并在 plist 中写入 offset 与 sourceSize"));
    flagsLayout->addWidget(allowRotationCheck_);
    flagsLayout->addWidget(allowAnySizeCheck_);
    flagsLayout->addWidget(allowTrimCheck_);
    flagsLayout->addStretch(1);
    propertyForm->addRow(QStringLiteral("打包选项"), flagsRow);

    idLabel_ = new QLabel(propertyGroup);
    idLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    idLabel_->setStyleSheet(QStringLiteral("color: #9aa0ab; font-size: 11px;"));
    propertyForm->addRow(QStringLiteral("工程 ID"), idLabel_);

    versionLabel_ = new QLabel(propertyGroup);
    versionLabel_->setStyleSheet(QStringLiteral("color: #9aa0ab; font-size: 11px;"));
    propertyForm->addRow(QStringLiteral("格式版本"), versionLabel_);

    auto* imageGroup = new QGroupBox(QStringLiteral("子图 (ImageFiles)"), left);
    auto* imageLayout = new QVBoxLayout(imageGroup);
    imageLayout->setContentsMargins(10, 12, 10, 10);
    imageLayout->setSpacing(6);

    imageTable_ = new AtlasImageTable(imageGroup);
    imageTable_->setColumnCount(4);
    imageTable_->setHorizontalHeaderLabels(
        {QStringLiteral("子图"), QStringLiteral("尺寸"), QStringLiteral("状态"),
         QStringLiteral("相对路径")});
    imageTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    imageTable_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    imageTable_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    imageTable_->setAlternatingRowColors(true);
    imageTable_->setShowGrid(false);
    imageTable_->setIconSize(QSize(44, 28));
    imageTable_->verticalHeader()->setVisible(false);
    imageTable_->verticalHeader()->setDefaultSectionSize(32);
    imageTable_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    imageTable_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    imageTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    imageTable_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    imageLayout->addWidget(imageTable_, 1);

    auto* buttonRow = new QHBoxLayout();
    buttonRow->setSpacing(6);
    auto* addButton = new QPushButton(QStringLiteral("添加子图…"), imageGroup);
    removeButton_ = new QPushButton(QStringLiteral("删除选中"), imageGroup);
    upButton_ = new QPushButton(QStringLiteral("上移"), imageGroup);
    downButton_ = new QPushButton(QStringLiteral("下移"), imageGroup);
    buttonRow->addWidget(addButton);
    buttonRow->addWidget(removeButton_);
    buttonRow->addWidget(upButton_);
    buttonRow->addWidget(downButton_);
    buttonRow->addStretch(1);
    imageLayout->addLayout(buttonRow);

    auto* hint = new QLabel(
        QStringLiteral("可从左侧资源树或文件管理器把 PNG/JPG 拖入子图列表（也可拖到窗口任意位置）；资源树支持 %1/Shift 多选后一次拖入。窗口顶部「置顶」可保持浮在其它窗口上方。")
            .arg(modifierKeyLabel()), imageGroup);
    hint->setWordWrap(true);
    hint->setStyleSheet(QStringLiteral("color: #8b909b; font-size: 11px;"));
    imageLayout->addWidget(hint);

    leftLayout->addWidget(imageGroup, 1);
    splitter->addWidget(left);

    auto* previewGroup = new QGroupBox(QStringLiteral("预览"), splitter);
    auto* previewLayout = new QVBoxLayout(previewGroup);
    previewLayout->setContentsMargins(10, 12, 10, 10);
    preview_ = new AtlasPreviewWidget(paths_, previewGroup);
    previewLayout->addWidget(preview_, 1);
    splitter->addWidget(previewGroup);

    // Atlas properties live in a dedicated right-hand column; the subimage list stays
    // on the left with the live preview in the middle.
    auto* right = new QWidget(splitter);
    auto* rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(8);
    rightLayout->addWidget(propertyGroup);
    rightLayout->addStretch(1);
    splitter->addWidget(right);

    splitter->setStretchFactor(0, 1); // subimage list
    splitter->setStretchFactor(1, 1); // preview
    splitter->setStretchFactor(2, 0); // properties
    splitter->setSizes({430, 420, 290});
    root->addWidget(splitter, 1);

    auto* footer = new QHBoxLayout();
    footer->setSpacing(8);
    statusLabel_ = new QLabel(this);
    statusLabel_->setWordWrap(true);
    statusLabel_->setStyleSheet(QStringLiteral("color: #9aa0ab; font-size: 11px;"));
    footer->addWidget(statusLabel_, 1);
    undoButton_ = new QPushButton(QStringLiteral("撤销"), this);
    redoButton_ = new QPushButton(QStringLiteral("重做"), this);
    undoButton_->setToolTip(QStringLiteral("撤销子图/图集属性修改 (%1)").arg(shortcutText(QKeySequence::Undo)));
    redoButton_->setToolTip(QStringLiteral("重做 (%1)").arg(shortcutText(QKeySequence::Redo)));
    undoButton_->setEnabled(false);
    redoButton_->setEnabled(false);
    saveButton_ = new QPushButton(QStringLiteral("保存"), this);
    auto* generateButton = new QPushButton(QStringLiteral("生成图集"), this);
    generateButton->setToolTip(
        QStringLiteral("按当前属性打包 PNG + plist，输出到工程的 res 对应目录"));
    auto* closeButton = new QPushButton(QStringLiteral("关闭"), this);
    footer->addWidget(undoButton_);
    footer->addWidget(redoButton_);
    footer->addWidget(saveButton_);
    footer->addWidget(generateButton);
    footer->addWidget(closeButton);
    root->addLayout(footer);

    auto* saveShortcut = new QShortcut(QKeySequence::Save, this);
    connect(saveShortcut, &QShortcut::activated, this, [this]() { saveDocument(true); });
    auto* generateShortcut = new QShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+G")), this);
    connect(generateShortcut, &QShortcut::activated, this,
            [this]() { generateAtlas(); });
    auto* undoShortcut = new QShortcut(QKeySequence::Undo, imageTable_);
    undoShortcut->setContext(Qt::WidgetShortcut);
    connect(undoShortcut, &QShortcut::activated, this, [this]() { undo(); });
    auto* redoShortcut = new QShortcut(QKeySequence::Redo, imageTable_);
    redoShortcut->setContext(Qt::WidgetShortcut);
    connect(redoShortcut, &QShortcut::activated, this, [this]() { redo(); });
    auto* deleteShortcut = new QShortcut(QKeySequence::Delete, imageTable_);
    deleteShortcut->setContext(Qt::WidgetShortcut);
    connect(deleteShortcut, &QShortcut::activated, this,
            &SpriteSheetEditorDialog::removeSelectedImages);

    connect(closeButton, &QPushButton::clicked, this, &QDialog::close);
    connect(undoButton_, &QPushButton::clicked, this, [this]() { undo(); });
    connect(redoButton_, &QPushButton::clicked, this, [this]() { redo(); });
    saveButton_->setToolTip(QStringLiteral("保存图集工程 (%1)").arg(shortcutText(QKeySequence::Save)));
    connect(saveButton_, &QPushButton::clicked, this, [this]() { saveDocument(true); });
    connect(generateButton, &QPushButton::clicked, this, [this]() { generateAtlas(); });
    connect(addButton, &QPushButton::clicked, this,
            &SpriteSheetEditorDialog::addImagesFromDialog);
    connect(removeButton_, &QPushButton::clicked, this,
            &SpriteSheetEditorDialog::removeSelectedImages);
    connect(upButton_, &QPushButton::clicked, this, [this]() { moveSelectedImage(-1); });
    connect(downButton_, &QPushButton::clicked, this, [this]() { moveSelectedImage(1); });

    connect(imageTable_, &QTableWidget::itemSelectionChanged, this, [this]() {
        preview_->setSelectedRows(selectedRows());
        updateButtons();
    });
    preview_->imageClicked = [this](int row, Qt::KeyboardModifiers modifiers) {
        if (!imageTable_ || !imageTable_->selectionModel() || imageTable_->rowCount() == 0) return;
        QItemSelectionModel* selection = imageTable_->selectionModel();
        auto* model = imageTable_->model();
        const int lastColumn = imageTable_->columnCount() - 1;

        if (row < 0) {
            if (!(modifiers & (Qt::ControlModifier | Qt::MetaModifier | Qt::ShiftModifier))) {
                selection->clearSelection();
                imageTable_->setCurrentCell(-1, -1);
            }
            return;
        }
        if (row >= imageTable_->rowCount()) return;

        if (modifiers & Qt::ShiftModifier) {
            const int anchor = imageTable_->currentRow() >= 0 ? imageTable_->currentRow() : row;
            const int lo = std::min(anchor, row);
            const int hi = std::max(anchor, row);
            const QItemSelection range(model->index(lo, 0), model->index(hi, lastColumn));
            selection->select(range, QItemSelectionModel::ClearAndSelect |
                                         QItemSelectionModel::Rows);
        } else if (modifiers & (Qt::ControlModifier | Qt::MetaModifier)) {
            const QItemSelection item(model->index(row, 0), model->index(row, lastColumn));
            selection->select(item, QItemSelectionModel::Toggle | QItemSelectionModel::Rows);
        } else {
            const QItemSelection item(model->index(row, 0), model->index(row, lastColumn));
            selection->select(item, QItemSelectionModel::ClearAndSelect |
                                         QItemSelectionModel::Rows);
        }
        imageTable_->setCurrentCell(row, 0);
        if (QTableWidgetItem* item = imageTable_->item(row, 0)) imageTable_->scrollToItem(item);
    };
    imageTable_->filesDropped = [this](const QStringList& paths) { addPaths(paths); };

    // Double-click a row to open the large image preview.
    connect(imageTable_, &QTableWidget::cellDoubleClicked, this,
            [this](int row, int /*column*/) {
                if (row < 0 || row >= document_.images().size()) return;
                const QString absolutePath = resolvedPath(paths_, document_.images().at(row));
                if (absolutePath.isEmpty()) return;
                showImagePreview(absolutePath, this);
            });

    // Double-click a packed sprite in the preview to open the large image preview.
    preview_->imageDoubleClicked = [this](int row) {
        if (row < 0 || row >= document_.images().size()) return;
        const QString absolutePath = resolvedPath(paths_, document_.images().at(row));
        if (absolutePath.isEmpty()) return;
        showImagePreview(absolutePath, this);
    };

    connect(nameEdit_, &QLineEdit::textEdited, this, [this](const QString& text) {
        document_.setName(text);
        updateTitle();
    });

    auto markPropertyChanged = [this]() {
        document_.markDirty();
        updateTitle();
        refreshPreview();
    };
    connect(exportTypeCombo_, &QComboBox::currentTextChanged, this,
            [this, markPropertyChanged](const QString& text) {
                if (text.trimmed().isEmpty()) return;
                pushUndoSnapshot();
                document_.properties().exportType = text.trimmed();
                markPropertyChanged();
            });
    connect(sortAlgorithmCombo_, &QComboBox::currentTextChanged, this,
            [this, markPropertyChanged](const QString& text) {
                if (text.trimmed().isEmpty()) return;
                pushUndoSnapshot();
                document_.properties().sortAlgorithm = text.trimmed();
                markPropertyChanged();
            });
    connect(paddingSpin_, qOverload<int>(&QSpinBox::valueChanged), this,
            [this, markPropertyChanged](int value) {
                pushUndoSnapshot();
                document_.properties().picturePadding = value;
                markPropertyChanged();
            });
    connect(maxWidthCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this, markPropertyChanged](int index) {
                const int width = maxWidthCombo_->itemData(index).toInt();
                if (width <= 0) return;
                pushUndoSnapshot();
                document_.properties().maxWidth = width;
                markPropertyChanged();
            });
    connect(maxHeightCombo_, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this, markPropertyChanged](int index) {
                const int height = maxHeightCombo_->itemData(index).toInt();
                if (height <= 0) return;
                pushUndoSnapshot();
                document_.properties().maxHeight = height;
                markPropertyChanged();
            });
    connect(allowRotationCheck_, &QCheckBox::toggled, this,
            [this, markPropertyChanged](bool checked) {
                pushUndoSnapshot();
                document_.properties().allowRotation = checked;
                markPropertyChanged();
            });
    connect(allowAnySizeCheck_, &QCheckBox::toggled, this,
            [this, markPropertyChanged](bool checked) {
                pushUndoSnapshot();
                document_.properties().allowAnySize = checked;
                markPropertyChanged();
            });
    connect(allowTrimCheck_, &QCheckBox::toggled, this,
            [this, markPropertyChanged](bool checked) {
                pushUndoSnapshot();
                document_.properties().allowTrim = checked;
                markPropertyChanged();
            });

    updateButtons();
}

void SpriteSheetEditorDialog::populateForm() {
    const QSignalBlocker blockName(nameEdit_);
    const QSignalBlocker blockExport(exportTypeCombo_);
    const QSignalBlocker blockSort(sortAlgorithmCombo_);
    const QSignalBlocker blockPadding(paddingSpin_);
    const QSignalBlocker blockMaxWidth(maxWidthCombo_);
    const QSignalBlocker blockMaxHeight(maxHeightCombo_);
    const QSignalBlocker blockRotation(allowRotationCheck_);
    const QSignalBlocker blockAnySize(allowAnySizeCheck_);
    const QSignalBlocker blockTrim(allowTrimCheck_);

    nameEdit_->setText(document_.name());
    exportTypeCombo_->setCurrentText(document_.properties().exportType);
    sortAlgorithmCombo_->setCurrentText(document_.properties().sortAlgorithm);
    paddingSpin_->setValue(document_.properties().picturePadding);
    auto selectSize = [](QComboBox* combo, int value) {
        int index = combo->findData(value);
        if (index < 0) {
            combo->addItem(QString::number(value), value);
            index = combo->count() - 1;
        }
        combo->setCurrentIndex(index);
    };
    selectSize(maxWidthCombo_, document_.properties().maxWidth);
    selectSize(maxHeightCombo_, document_.properties().maxHeight);
    allowRotationCheck_->setChecked(document_.properties().allowRotation);
    allowAnySizeCheck_->setChecked(document_.properties().allowAnySize);
    allowTrimCheck_->setChecked(document_.properties().allowTrim);

    idLabel_->setText(document_.id().isEmpty() ? QStringLiteral("—") : document_.id());
    versionLabel_->setText(document_.version());
    pathLabel_->setText(QDir::toNativeSeparators(document_.filePath()));
    pathLabel_->setToolTip(pathLabel_->text());
}

void SpriteSheetEditorDialog::refreshTable() {
    const QVector<int> previousSelection = selectedRows();
    const QSignalBlocker blocker(imageTable_);
    imageTable_->clearContents();
    imageTable_->setRowCount(document_.images().size());

    for (int row = 0; row < document_.images().size(); ++row) {
        const QString& relativePath = document_.images().at(row);
        const QString absolutePath = resolvedPath(paths_, relativePath);
        QSize imageSize;
        QIcon icon;
        if (!absolutePath.isEmpty()) {
            icon = thumbnailIcon(absolutePath, &imageSize);
        }

        auto* nameItem = new QTableWidgetItem(
            icon, QFileInfo(relativePath).fileName());
        nameItem->setToolTip(relativePath);
        nameItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        nameItem->setData(Qt::UserRole, row);

        auto* sizeItem = new QTableWidgetItem(
            imageSize.isValid() ? QStringLiteral("%1 × %2").arg(imageSize.width()).arg(imageSize.height())
                                : QStringLiteral("缺失"));
        sizeItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        sizeItem->setTextAlignment(Qt::AlignCenter);
        if (!imageSize.isValid()) {
            sizeItem->setForeground(QColor(QStringLiteral("#ff7b72")));
        }

        auto* statusItem = new QTableWidgetItem(QString());
        statusItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        statusItem->setTextAlignment(Qt::AlignCenter);
        // Remember whether the source image is missing; overflow is filled in later
        // by applyOverflowHighlight() once the preview has repacked.
        statusItem->setData(Qt::UserRole, !imageSize.isValid());

        auto* pathItem = new QTableWidgetItem(relativePath);
        pathItem->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
        pathItem->setToolTip(relativePath);

        imageTable_->setItem(row, 0, nameItem);
        imageTable_->setItem(row, 1, sizeItem);
        imageTable_->setItem(row, 2, statusItem);
        imageTable_->setItem(row, 3, pathItem);
    }

    if (!previousSelection.isEmpty() && imageTable_->model()) {
        QItemSelection selection;
        int lastRow = -1;
        for (int row : previousSelection) {
            if (row < 0 || row >= imageTable_->rowCount()) continue;
            selection.select(imageTable_->model()->index(row, 0),
                             imageTable_->model()->index(row, imageTable_->columnCount() - 1));
            lastRow = row;
        }
        if (lastRow >= 0) {
            imageTable_->selectionModel()->select(
                selection, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
            imageTable_->setCurrentCell(lastRow, 0);
        }
    }
    updateButtons();
}

void SpriteSheetEditorDialog::refreshPreview() {
    preview_->setDocument(document_);
    preview_->setSelectedRows(selectedRows());
    applyOverflowHighlight();
    refreshStatus();
    updateUndoButtons();
}

void SpriteSheetEditorDialog::applyOverflowHighlight() {
    if (!imageTable_ || !preview_) return;
    QSet<int> overflowRows;
    for (int row : preview_->overflowRows()) overflowRows.insert(row);
    const int maxWidth = document_.properties().maxWidth;
    const int maxHeight = document_.properties().maxHeight;

    for (int row = 0; row < imageTable_->rowCount(); ++row) {
        QTableWidgetItem* status = imageTable_->item(row, 2);
        if (!status) continue;
        const bool missing = status->data(Qt::UserRole).toBool();
        const bool overflow = overflowRows.contains(row);

        QString text;
        if (overflow) {
            text = QStringLiteral("超出");
        } else if (missing) {
            text = QStringLiteral("缺失");
        }
        status->setText(text);
        status->setForeground(overflow || missing ? QBrush(QColor(QStringLiteral("#ff7b72")))
                                                  : QBrush());
        status->setToolTip(overflow ? QStringLiteral("该子图放不进 %1 × %2 的图集")
                                          .arg(maxWidth)
                                          .arg(maxHeight)
                                    : QString());

        const QBrush rowBrush =
            overflow ? QBrush(QColor(255, 123, 114, 40)) : QBrush();
        for (int col = 0; col < imageTable_->columnCount(); ++col) {
            if (QTableWidgetItem* item = imageTable_->item(row, col)) {
                item->setBackground(rowBrush);
            }
        }
        if (QTableWidgetItem* name = imageTable_->item(row, 0)) {
            name->setForeground(overflow ? QBrush(QColor(QStringLiteral("#ff7b72")))
                                         : QBrush());
        }
    }
}

void SpriteSheetEditorDialog::reloadFromDisk() {
    if (!valid_) return;

    // Never discard unsaved list/property edits; still pick up replaced images.
    if (document_.isDirty()) {
        refreshTable();
        if (preview_) preview_->clearImageCache();
        refreshPreview();
        return;
    }

    QString error;
    if (!document_.loadFromFile(document_.filePath(), &error)) {
        emit statusMessage(QStringLiteral("刷新图集失败：%1").arg(error));
        refreshTable();
        if (preview_) preview_->clearImageCache();
        refreshPreview();
        return;
    }

    undoStack_.clear();
    redoStack_.clear();
    populateForm();
    refreshTable();
    if (preview_) preview_->clearImageCache();
    refreshPreview();
    updateTitle();
    updateUndoButtons();
}

void SpriteSheetEditorDialog::refreshStatus() {
    if (!preview_) return;
    const int total = document_.images().size();
    const int missing = preview_->missingCount();
    const int overflow = preview_->overflowCount();
    const int placed = std::max(0, total - missing - overflow);
    const QSize packed = preview_->packedSize();
    const CsiProperties& properties = document_.properties();

    QStringList parts;
    parts << QStringLiteral("%1 个子图 · 已放置 %2 · 占用 %3 × %4 / 图集 %5 × %6")
                 .arg(total)
                 .arg(placed)
                 .arg(packed.width())
                 .arg(packed.height())
                 .arg(properties.maxWidth)
                 .arg(properties.maxHeight);
    if (missing > 0) parts << QStringLiteral("⚠ %1 张源图缺失").arg(missing);
    if (overflow > 0) parts << QStringLiteral("⚠ %1 张超出 MaxSize").arg(overflow);
    statusLabel_->setText(parts.join(QStringLiteral("   ")));
    saveButton_->setEnabled(document_.isDirty());
}

bool SpriteSheetEditorDialog::saveIfDirty() {
    if (!document_.isDirty()) return true;
    return saveDocument(true);
}

void SpriteSheetEditorDialog::updateTitle() {
    const QString marker = document_.isDirty() ? QStringLiteral(" *") : QString();
    setWindowTitle(QStringLiteral("%1%2 — 图集编辑器").arg(document_.displayName(), marker));
    if (saveButton_) saveButton_->setEnabled(document_.isDirty());
    if (pathLabel_) {
        pathLabel_->setText(QDir::toNativeSeparators(document_.filePath()));
        pathLabel_->setToolTip(pathLabel_->text());
    }
}

void SpriteSheetEditorDialog::updateButtons() {
    if (!imageTable_) return;
    const int row = imageTable_->currentRow();
    const int count = imageTable_->rowCount();
    removeButton_->setEnabled(!selectedRows().isEmpty());
    upButton_->setEnabled(row > 0 && selectedRows().size() <= 1);
    downButton_->setEnabled(row >= 0 && row + 1 < count && selectedRows().size() <= 1);
}

QVector<int> SpriteSheetEditorDialog::selectedRows() const {
    QVector<int> rows;
    if (!imageTable_ || !imageTable_->selectionModel()) return rows;
    for (const QModelIndex& index : imageTable_->selectionModel()->selectedRows()) {
        rows.push_back(index.row());
    }
    std::sort(rows.begin(), rows.end());
    return rows;
}

void SpriteSheetEditorDialog::addImagesFromDialog() {
    QString startDir = QFileInfo(document_.filePath()).absolutePath();
    if (startDir.isEmpty()) startDir = pathToQString(paths_.csdRoot());
    const QStringList files = QFileDialog::getOpenFileNames(
        this, QStringLiteral("添加子图"), startDir,
        QStringLiteral("图片 (*.png *.jpg *.jpeg);;所有文件 (*)"));
    if (!files.isEmpty()) addPaths(files);
}

void SpriteSheetEditorDialog::addPaths(const QStringList& paths) {
    int duplicates = 0;
    int unsupported = 0;
    int outside = 0;
    QVector<QString> relativePaths;
    relativePaths.reserve(paths.size());

    for (const QString& path : paths) {
        const QFileInfo info(path);
        if (!info.isFile()) {
            ++unsupported;
            continue;
        }
        const QString suffix = info.suffix().toLower();
        if (suffix != QLatin1String("png") && suffix != QLatin1String("jpg") &&
            suffix != QLatin1String("jpeg")) {
            ++unsupported;
            continue;
        }

        const QString relative = QString::fromStdString(
            paths_.toRelativeAssetPath(pathFromQString(path)));
        if (relative.isEmpty() || QFileInfo(relative).isAbsolute()) {
            ++outside;
            continue;
        }
        if (document_.images().contains(relative) || relativePaths.contains(relative)) {
            ++duplicates;
            continue;
        }
        relativePaths.push_back(relative);
    }

    int added = 0;
    if (!relativePaths.isEmpty()) {
        pushUndoSnapshot();
        for (const QString& relative : relativePaths) {
            if (document_.addImage(relative)) ++added;
        }
    }

    if (added > 0) {
        refreshTable();
        refreshPreview();
        updateTitle();
        imageTable_->selectRow(document_.images().size() - 1);
    } else if (!relativePaths.isEmpty()) {
        // Nothing could be added (all duplicates already reported): drop the unused snapshot.
        if (!undoStack_.isEmpty()) {
            undoStack_.pop_back();
        }
        updateUndoButtons();
    }

    QStringList message;
    if (added > 0) message << QStringLiteral("已添加 %1 个子图").arg(added);
    if (duplicates > 0) message << QStringLiteral("跳过 %1 个重复项").arg(duplicates);
    if (unsupported > 0) message << QStringLiteral("跳过 %1 个非图片文件").arg(unsupported);
    if (outside > 0) message << QStringLiteral("跳过 %1 个工程目录外的文件").arg(outside);
    if (message.isEmpty()) message << QStringLiteral("未添加任何子图");
    statusLabel_->setText(message.join(QStringLiteral("，")));
    emit statusMessage(message.join(QStringLiteral("，")));
}

void SpriteSheetEditorDialog::removeSelectedImages() {
    const QVector<int> rows = selectedRows();
    if (rows.isEmpty()) return;
    const int anchor = rows.first();
    pushUndoSnapshot();
    if (!document_.removeImages(rows)) {
        if (!undoStack_.isEmpty()) undoStack_.pop_back();
        updateUndoButtons();
        return;
    }
    refreshTable();
    refreshPreview();
    updateTitle();
    if (imageTable_->rowCount() > 0) {
        imageTable_->selectRow(std::min(anchor, imageTable_->rowCount() - 1));
    }
}

void SpriteSheetEditorDialog::moveSelectedImage(int delta) {
    const int row = imageTable_->currentRow();
    if (row < 0) return;
    const int target = row + delta;
    if (target < 0 || target >= document_.images().size()) return;
    pushUndoSnapshot();
    if (!document_.moveImage(row, target)) {
        if (!undoStack_.isEmpty()) undoStack_.pop_back();
        updateUndoButtons();
        return;
    }
    refreshTable();
    refreshPreview();
    updateTitle();
    imageTable_->selectRow(target);
}

bool SpriteSheetEditorDialog::generateAtlas() {
    // Persist the per-axis power-of-two MaxSize normalization before producing the
    // texture, so the .csi project and generated plist stay consistent.
    if (!saveDocument(true)) return false;

    QString error;
    const QString base = atlasOutputBasePath(document_, paths_, &error);
    if (base.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("生成图集"), error);
        return false;
    }

    const bool outputExists =
        QFileInfo::exists(base + QStringLiteral(".png")) ||
        QFileInfo::exists(base + QStringLiteral(".jpg")) ||
        QFileInfo::exists(base + QStringLiteral(".plist"));
    if (outputExists &&
        QMessageBox::question(
            this, QStringLiteral("覆盖图集"),
            QStringLiteral("%1 已存在，是否覆盖纹理与 plist？")
                .arg(QDir::toNativeSeparators(base))) != QMessageBox::Yes) {
        return false;
    }

    const AtlasExportResult result = exportAtlas(document_, paths_, true);
    if (!result.ok) {
        QMessageBox::warning(this, QStringLiteral("生成图集"), result.error);
        return false;
    }

    const QString message =
        QStringLiteral("已生成图集：%1 / %2（%3 × %4，%5 个子图）")
            .arg(QDir::toNativeSeparators(result.plistPath),
                 QDir::toNativeSeparators(result.texturePath))
            .arg(result.width)
            .arg(result.height)
            .arg(result.spriteCount);
    statusLabel_->setText(message);
    emit statusMessage(message);
    emit atlasGenerated(result.plistPath);
    return true;
}

bool SpriteSheetEditorDialog::saveDocument(bool showErrors) {
    QString error;
    if (!document_.saveToFile(QString(), &error)) {
        if (showErrors) {
            QMessageBox::warning(this, QStringLiteral("保存失败"), error);
        }
        return false;
    }
    updateTitle();
    refreshStatus();
    const QString message = QStringLiteral("已保存图集：%1")
                                .arg(QDir::toNativeSeparators(document_.filePath()));
    statusLabel_->setText(message);
    emit statusMessage(message);
    emit atlasChanged(document_.filePath());
    return true;
}

void SpriteSheetEditorDialog::setPinned(bool pinned) {
    QSettings().setValue(QStringLiteral("atlasEditor/alwaysOnTop"), pinned);
    if (pinButton_) {
        const QSignalBlocker blocker(pinButton_);
        pinButton_->setChecked(pinned);
        pinButton_->setText(pinned ? QStringLiteral("已置顶") : QStringLiteral("置顶"));
    }
    if (windowFlags().testFlag(Qt::WindowStaysOnTopHint) == pinned) return;

    // Changing window flags re-creates the native window on macOS, so preserve the
    // editor's position and bring it back immediately if it was already visible.
    const QRect previousGeometry = geometry();
    const bool wasVisible = isVisible();
    setWindowFlag(Qt::WindowStaysOnTopHint, pinned);
    if (wasVisible) show();
    if (previousGeometry.isValid()) setGeometry(previousGeometry);
    raise();
    activateWindow();
}

bool SpriteSheetEditorDialog::maybeSave() {
    if (!document_.isDirty()) return true;
    QMessageBox box(this);
    box.setIcon(QMessageBox::Question);
    box.setWindowTitle(QStringLiteral("保存图集"));
    box.setText(QStringLiteral("是否保存对“%1”的修改？").arg(document_.displayName()));
    box.setStandardButtons(QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
    box.setDefaultButton(QMessageBox::Save);
    const int result = box.exec();
    if (result == QMessageBox::Save) return saveDocument(true);
    if (result == QMessageBox::Discard) return true;
    return false;
}

void SpriteSheetEditorDialog::dragEnterEvent(QDragEnterEvent* event) {
    if (!droppedAtlasImages(event->mimeData()).isEmpty()) {
        event->acceptProposedAction();
        return;
    }
    QDialog::dragEnterEvent(event);
}

void SpriteSheetEditorDialog::dragMoveEvent(QDragMoveEvent* event) {
    if (!droppedAtlasImages(event->mimeData()).isEmpty()) {
        event->acceptProposedAction();
        return;
    }
    QDialog::dragMoveEvent(event);
}

void SpriteSheetEditorDialog::dropEvent(QDropEvent* event) {
    const QStringList images = droppedAtlasImages(event->mimeData());
    if (!images.isEmpty()) {
        addPaths(images);
        event->acceptProposedAction();
        return;
    }
    QDialog::dropEvent(event);
}

SpriteSheetEditorDialog::Snapshot SpriteSheetEditorDialog::currentSnapshot() const {
    return Snapshot{document_.images(), document_.properties()};
}

namespace {

bool sameProperties(const CsiProperties& a, const CsiProperties& b) {
    return a.exportType == b.exportType && a.sortAlgorithm == b.sortAlgorithm &&
           a.picturePadding == b.picturePadding && a.allowRotation == b.allowRotation &&
           a.allowAnySize == b.allowAnySize && a.allowTrim == b.allowTrim &&
           a.maxWidth == b.maxWidth && a.maxHeight == b.maxHeight;
}

} // namespace

void SpriteSheetEditorDialog::pushUndoSnapshot() {
    const Snapshot snapshot = currentSnapshot();
    if (!undoStack_.isEmpty()) {
        const Snapshot& previous = undoStack_.last();
        if (previous.images == snapshot.images &&
            sameProperties(previous.properties, snapshot.properties)) {
            return;
        }
    }
    undoStack_.push_back(snapshot);
    while (undoStack_.size() > 100) undoStack_.removeFirst();
    redoStack_.clear();
    updateUndoButtons();
}

void SpriteSheetEditorDialog::applySnapshot(const Snapshot& snapshot) {
    document_.setImages(snapshot.images);
    document_.setProperties(snapshot.properties);
    populateForm();
    refreshTable();
    refreshPreview();
    updateTitle();
    updateUndoButtons();
}

void SpriteSheetEditorDialog::undo() {
    if (undoStack_.isEmpty()) return;
    redoStack_.push_back(currentSnapshot());
    const Snapshot snapshot = undoStack_.takeLast();
    applySnapshot(snapshot);
    statusLabel_->setText(QStringLiteral("已撤销上一步图集修改"));
}

void SpriteSheetEditorDialog::redo() {
    if (redoStack_.isEmpty()) return;
    undoStack_.push_back(currentSnapshot());
    const Snapshot snapshot = redoStack_.takeLast();
    applySnapshot(snapshot);
    statusLabel_->setText(QStringLiteral("已重做图集修改"));
}

void SpriteSheetEditorDialog::updateUndoButtons() {
    if (undoButton_) undoButton_->setEnabled(!undoStack_.isEmpty());
    if (redoButton_) redoButton_->setEnabled(!redoStack_.isEmpty());
    if (undoButton_) {
        undoButton_->setToolTip(undoStack_.isEmpty()
                                    ? QStringLiteral("没有可撤销的图集修改")
                                    : QStringLiteral("撤销图集修改 (%1)").arg(shortcutText(QKeySequence::Undo)));
    }
    if (redoButton_) {
        redoButton_->setToolTip(redoStack_.isEmpty()
                                    ? QStringLiteral("没有可重做的图集修改")
                                    : QStringLiteral("重做图集修改 (%1)").arg(shortcutText(QKeySequence::Redo)));
    }
}

void SpriteSheetEditorDialog::closeEvent(QCloseEvent* event) {
    if (!maybeSave()) {
        event->ignore();
        return;
    }
    QDialog::closeEvent(event);
}

void SpriteSheetEditorDialog::reject() {
    if (!maybeSave()) return;
    QDialog::reject();
}

} // namespace csdstudio::app
