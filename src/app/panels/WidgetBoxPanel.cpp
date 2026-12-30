#include "app/panels/WidgetBoxPanel.h"

#include <QColor>
#include <QDrag>
#include <QFont>
#include <QHash>
#include <QIcon>
#include <QKeyEvent>
#include <QMimeData>
#include <QPainter>
#include <QPixmap>
#include <QPolygonF>
#include <QVBoxLayout>

#include "app/WidgetTypes.h"

namespace csdstudio::app {

namespace {

constexpr int kRoleCtype = Qt::UserRole + 1;

// Small vector glyphs that sketch each widget's real UI shape (button pill, progress bar,
// list rows, …) so the 控件 palette reads as a picture palette instead of plain text.
// Draws the widget glyph in a 20x20 logical coordinate space. Callers scale the painter
// for larger renderings (palette icon vs. drag thumbnail).
QPixmap renderWidgetPixmap(const QString& ctype, qreal logicalSize, qreal devicePixelRatio) {
    const int pixels = qRound(logicalSize * devicePixelRatio);
    QPixmap pm(pixels, pixels);
    pm.setDevicePixelRatio(devicePixelRatio);
    pm.fill(Qt::transparent);

    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    p.scale(logicalSize / 20.0, logicalSize / 20.0);

    const QColor stroke(150, 184, 228);
    const QColor accent(79, 156, 255);
    QColor fill = accent;
    fill.setAlpha(48);
    p.setPen(QPen(stroke, 1.3, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(fill);

    auto frame = [&p](qreal x, qreal y, qreal w, qreal h, qreal r = 2.5) {
        p.drawRoundedRect(QRectF(x, y, w, h), r, r);
    };
    auto line = [&p](qreal x1, qreal y1, qreal x2, qreal y2) {
        p.drawLine(QPointF(x1, y1), QPointF(x2, y2));
    };
    auto glyph = [&p, stroke](const QString& text, int pixelSize) {
        QFont font;
        font.setPixelSize(pixelSize);
        font.setBold(true);
        p.setFont(font);
        p.setPen(stroke);
        p.setBrush(Qt::NoBrush);
        p.drawText(QRectF(0, 0, 20, 20), Qt::AlignCenter, text);
    };

    if (ctype == QLatin1String("SingleNodeObjectData")) {
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(QPointF(10, 10), 3.0, 3.0);
        line(10, 2.5, 10, 6.4);
        line(10, 13.6, 10, 17.5);
        line(2.5, 10, 6.4, 10);
        line(13.6, 10, 17.5, 10);
    } else if (ctype == QLatin1String("SpriteObjectData")) {
        frame(2, 3.5, 16, 13);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(stroke, 1.1));
        p.drawPolyline(QPolygonF({QPointF(4, 14.5), QPointF(7.5, 10), QPointF(10, 12.5),
                                  QPointF(13, 8.5), QPointF(16.5, 14.5)}));
        p.setPen(Qt::NoPen);
        p.setBrush(accent);
        p.drawEllipse(QPointF(14.5, 6.5), 1.2, 1.2);
    } else if (ctype == QLatin1String("ProjectNodeObjectData")) {
        p.setBrush(Qt::NoBrush);
        frame(2.5, 3.5, 10, 9);
        p.setBrush(fill);
        frame(7.5, 7.5, 10, 9);
        p.setBrush(accent);
        p.drawEllipse(QPointF(13, 12), 1.2, 1.2);
    } else if (ctype == QLatin1String("ParticleObjectData")) {
        p.setBrush(Qt::NoBrush);
        line(10, 2.5, 10, 6.5);
        line(10, 13.5, 10, 17.5);
        line(2.5, 10, 6.5, 10);
        line(13.5, 10, 17.5, 10);
        p.setPen(Qt::NoPen);
        p.setBrush(accent);
        p.drawEllipse(QPointF(10, 10), 1.6, 1.6);
        p.drawEllipse(QPointF(5, 5), 0.9, 0.9);
        p.drawEllipse(QPointF(15, 15), 0.9, 0.9);
    } else if (ctype == QLatin1String("ImageViewObjectData")) {
        frame(2, 3.5, 16, 13);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(stroke, 1.1));
        p.drawPolyline(QPolygonF({QPointF(4, 14.5), QPointF(7.5, 10), QPointF(10, 12.5),
                                  QPointF(13, 8.5), QPointF(16.5, 14.5)}));
        p.setPen(Qt::NoPen);
        p.setBrush(accent);
        p.drawRect(QRectF(2.3, 3.8, 1.7, 1.7));
        p.drawRect(QRectF(16.0, 14.5, 1.7, 1.7));
    } else if (ctype == QLatin1String("ButtonObjectData")) {
        frame(1.5, 5.5, 17, 9, 3.2);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(stroke, 1.2));
        line(6, 10, 14, 10);
    } else if (ctype == QLatin1String("TextObjectData")) {
        glyph(QStringLiteral("T"), 13);
    } else if (ctype == QLatin1String("TextBMFontObjectData")) {
        p.setBrush(Qt::NoBrush);
        line(5.5, 5, 14.5, 5);
        line(10, 5, 10, 14);
        p.setPen(Qt::NoPen);
        p.setBrush(accent);
        for (int i = 0; i < 3; ++i) {
            p.drawEllipse(QPointF(7 + i * 3.0, 17), 0.8, 0.8);
        }
    } else if (ctype == QLatin1String("TextFieldObjectData")) {
        frame(2, 5, 16, 10, 2);
        p.setBrush(Qt::NoBrush);
        line(5.5, 7.5, 5.5, 12.5);
        p.setPen(QPen(stroke, 1.1));
        line(8, 10, 14.5, 10);
    } else if (ctype == QLatin1String("LoadingBarObjectData")) {
        frame(2, 7, 16, 6, 3);
        p.setPen(Qt::NoPen);
        p.setBrush(accent);
        p.drawRoundedRect(QRectF(2.6, 7.6, 8.6, 4.8), 2.4, 2.4);
    } else if (ctype == QLatin1String("CheckBoxObjectData")) {
        frame(2.5, 5.5, 9, 9, 2);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(stroke, 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPolyline(QPolygonF({QPointF(4.5, 10), QPointF(6.5, 12.2), QPointF(9.8, 7.8)}));
        p.setPen(QPen(stroke, 1.1));
        line(13.5, 8.5, 18, 8.5);
        line(13.5, 11.5, 17, 11.5);
    } else if (ctype == QLatin1String("SliderObjectData")) {
        p.setBrush(Qt::NoBrush);
        line(2.5, 12, 17.5, 12);
        p.setPen(QPen(stroke, 1.2));
        p.setBrush(accent);
        p.drawEllipse(QPointF(13, 12), 2.6, 2.6);
    } else if (ctype == QLatin1String("TextAtlasObjectData")) {
        glyph(QStringLiteral("123"), 8);
    } else if (ctype == QLatin1String("CustomWidgetData")) {
        frame(2.5, 2.5, 15, 15, 3);
        p.setBrush(Qt::NoBrush);
        glyph(QStringLiteral("C"), 11);
    } else if (ctype == QLatin1String("SpineWidgetData")) {
        // Skeleton: a spine curve with a head, arms and legs.
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(stroke, 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawEllipse(QPointF(10, 3.9), 1.7, 1.7);
        p.drawLine(QPointF(10, 5.7), QPointF(10, 11.5));
        p.drawPolyline(QPolygonF({QPointF(4.5, 7.2), QPointF(10, 8.7), QPointF(15.5, 7.2)}));
        p.drawPolyline(QPolygonF({QPointF(5.5, 17), QPointF(10, 11.5), QPointF(14.5, 17)}));
        p.setPen(Qt::NoPen);
        p.setBrush(accent);
        p.drawEllipse(QPointF(10, 8.5), 1.0, 1.0);
    } else if (ctype == QLatin1String("PanelObjectData")) {
        frame(2, 3, 16, 14, 3);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(stroke, 1.0, Qt::DashLine));
        frame(5, 6, 10, 8, 2);
    } else if (ctype == QLatin1String("ScrollViewObjectData")) {
        frame(2, 3, 16, 14);
        p.setBrush(Qt::NoBrush);
        line(14.5, 5, 14.5, 14);
        p.setPen(Qt::NoPen);
        p.setBrush(accent);
        p.drawRoundedRect(QRectF(14.0, 6.2, 1.6, 4.2), 0.8, 0.8);
        p.drawPolygon(QPolygonF({QPointF(13.6, 15.2), QPointF(15.4, 15.2), QPointF(14.5, 16.8)}));
    } else if (ctype == QLatin1String("ListViewObjectData")) {
        frame(2.5, 3, 15, 3.6, 1.5);
        frame(2.5, 8.2, 15, 3.6, 1.5);
        frame(2.5, 13.4, 15, 3.6, 1.5);
    } else if (ctype == QLatin1String("PageViewObjectData")) {
        frame(2, 3, 16, 11.5);
        p.setPen(Qt::NoPen);
        for (int i = 0; i < 3; ++i) {
            p.setBrush(i == 1 ? accent : QColor(stroke));
            p.drawEllipse(QPointF(7 + i * 3.0, 17.2), 0.9, 0.9);
        }
    } else {
        frame(2.5, 2.5, 15, 15, 3);
    }
    p.end();
    return pm;
}

QIcon makeWidgetIcon(const QString& ctype) {
    static QHash<QString, QIcon> cache;
    if (const auto it = cache.constFind(ctype); it != cache.constEnd()) {
        return it.value();
    }
    // 20x20 logical at 2x for crisp retina rendering in the palette list.
    const QIcon icon(renderWidgetPixmap(ctype, 20.0, 2.0));
    cache.insert(ctype, icon);
    return icon;
}

// Catalog tree that can start a drag carrying the Cocos Studio ctype, so widgets can
// be dragged straight onto the canvas.
class WidgetTree : public QTreeWidget {
public:
    explicit WidgetTree(QWidget* parent = nullptr) : QTreeWidget(parent) {}

protected:
    QStringList mimeTypes() const override {
        return {QString::fromLatin1(kWidgetCtypeMimeType), QStringLiteral("text/plain")};
    }

    QMimeData* mimeData(const QList<QTreeWidgetItem*>& items) const override {
        // Only single concrete widgets are draggable (never group headers).
        if (items.size() != 1) return nullptr;
        const QString ctype = items.front()->data(0, kRoleCtype).toString();
        if (ctype.isEmpty()) return nullptr;
        auto* mime = new QMimeData;
        mime->setData(kWidgetCtypeMimeType, ctype.toUtf8());
        mime->setText(items.front()->text(0));
        return mime;
    }

    // Show only an enlarged widget thumbnail while dragging; the default QTreeWidget
    // drag image includes the row text, which is noise over the canvas.
    void startDrag(Qt::DropActions supportedActions) override {
        QTreeWidgetItem* item = currentItem();
        if (!item) return;
        const QString ctype = item->data(0, kRoleCtype).toString();
        if (ctype.isEmpty()) return;
        QMimeData* mime = mimeData({item});
        if (!mime) return;

        auto* drag = new QDrag(this);
        drag->setMimeData(mime);
        constexpr qreal kThumbnailSize = 64.0;
        const qreal dpr = devicePixelRatioF();
        const QPixmap thumbnail = renderWidgetPixmap(ctype, kThumbnailSize, dpr);
        drag->setPixmap(thumbnail);
        drag->setHotSpot(QPoint(qRound(kThumbnailSize * 0.5), qRound(kThumbnailSize * 0.5)));
        drag->exec(supportedActions & Qt::CopyAction ? Qt::CopyAction : supportedActions,
                   Qt::CopyAction);
    }
};

struct WidgetEntry {
    const char* ctype;
    const char* label;
    const char* description;
};

struct WidgetGroup {
    const char* title;
    std::vector<WidgetEntry> entries;
};

const std::vector<WidgetGroup>& widgetCatalog() {
    static const std::vector<WidgetGroup> kCatalog = {
        {"基础节点 (Nodes)",
         {
             {"SingleNodeObjectData", "Node (空节点)",
              "SingleNodeObjectData — 空挂点与坐标分组容器"},
             {"SpriteObjectData", "Sprite (精灵)",
              "SpriteObjectData — 标准精灵/图集子图"},
             {"ProjectNodeObjectData", "ProjectNode (嵌套CSD)",
              "ProjectNodeObjectData — 引用其它 .csd 子界面"},
             {"ParticleObjectData", "Particle (粒子)",
              "ParticleObjectData — .plist 粒子特效"},
             {"CustomWidgetData", "自定义控件 (CustomClass)",
              "CustomWidgetData — 输入自定义类名创建带 CustomClassName 的控件"},
             {"SpineWidgetData", "Spine (骨骼动画)",
              "SpineWidgetData — 选择 3.x .json 后在画布独立播放骨骼动画"},
         }},
        {"常用 UI 控件 (Widgets)",
         {
             {"ImageViewObjectData", "ImageView (图片/九宫格)",
              "ImageViewObjectData — 支持 Scale9 九宫格拉伸"},
             {"ButtonObjectData", "Button (按钮)",
              "ButtonObjectData — 三态图片 + 文本描边阴影按钮"},
             {"TextObjectData", "Text (文本标签)",
              "TextObjectData — TTF/系统字体文本，支持描边阴影"},
             {"TextBMFontObjectData", "TextBMFont (位图字)",
              "TextBMFontObjectData — .fnt 位图字体"},
             {"TextFieldObjectData", "TextField (输入框)",
              "TextFieldObjectData — 文本输入框"},
             {"LoadingBarObjectData", "LoadingBar (进度条)",
              "LoadingBarObjectData — 进度条控件"},
             {"CheckBoxObjectData", "CheckBox (复选框)",
              "CheckBoxObjectData — 复选框控件"},
             {"SliderObjectData", "Slider (滑动条)",
              "SliderObjectData — 滑动条控件"},
             {"TextAtlasObjectData", "TextAtlas (数字图集)",
              "TextAtlasObjectData — 等宽字符图集标签"},
         }},
        {"布局容器 (Containers)",
         {
             {"PanelObjectData", "Panel (基础容器)",
              "PanelObjectData — 裁剪/单色/渐变色/九宫格背景容器"},
             {"ScrollViewObjectData", "ScrollView (滚动层)",
              "ScrollViewObjectData — 滚动视图容器"},
             {"ListViewObjectData", "ListView (列表容器)",
              "ListViewObjectData — 线性排列滚动列表"},
             {"PageViewObjectData", "PageView (翻页容器)",
              "PageViewObjectData — 翻页容器"},
         }},
    };
    return kCatalog;
}

} // namespace

WidgetBoxPanel::WidgetBoxPanel(QWidget* parent) : QWidget(parent) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);

    tree_ = new WidgetTree(this);
    tree_->setHeaderHidden(true);
    tree_->setIndentation(14);
    tree_->setIconSize(QSize(20, 20));
    // Drag a catalog entry onto the canvas to create that node under the cursor.
    tree_->setSelectionMode(QAbstractItemView::SingleSelection);
    tree_->setDragEnabled(true);
    tree_->setDragDropMode(QAbstractItemView::DragOnly);
    tree_->setDefaultDropAction(Qt::CopyAction);

    for (const auto& group : widgetCatalog()) {
        auto* groupItem = new QTreeWidgetItem(tree_, {QString::fromUtf8(group.title)});
        QFont gf = groupItem->font(0);
        gf.setBold(true);
        groupItem->setFont(0, gf);
        groupItem->setFlags(groupItem->flags() & ~(Qt::ItemIsSelectable | Qt::ItemIsDragEnabled));

        for (const auto& entry : group.entries) {
            auto* item = new QTreeWidgetItem(groupItem, {QString::fromUtf8(entry.label)});
            item->setIcon(0, makeWidgetIcon(QString::fromUtf8(entry.ctype)));
            item->setData(0, kRoleCtype, QString::fromUtf8(entry.ctype));
            item->setToolTip(0, QString::fromUtf8(entry.description) +
                                    QStringLiteral("\n拖拽到画布：在落点处新建节点"
                                                   "\n拖拽到对象结构：在目标位置新建节点"
                                                   "\n双击或回车：添加到选中节点"));
        }
        groupItem->setExpanded(true);
    }

    auto requestCurrent = [this](QTreeWidgetItem* item) {
        if (!item) return;
        const QString ctype = item->data(0, kRoleCtype).toString();
        if (ctype.isEmpty()) return;
        emit widgetRequested(ctype, item->text(0));
    };
    // QTreeView emits `activated` for both double-click and Return, and a mouse double-click
    // also emits `doubleClicked`; connecting both would create the node twice.
    connect(tree_, &QTreeWidget::itemActivated, this,
            [requestCurrent](QTreeWidgetItem* item, int /*column*/) { requestCurrent(item); });

    layout->addWidget(tree_, 1);
}

} // namespace csdstudio::app
