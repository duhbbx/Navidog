#include "navigation_pane.hpp"
#include <QDir>
#include <QFileInfo>
#include "components.hpp"
#include "hover_details.hpp"
#include "database_job.hpp"
#include "search_highlights.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/operation_timing.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/query_service.hpp"
#include <QCache>
#include <QDrag>
#include <QDropEvent>
#include <QHeaderView>
#include <QInputDialog>
#include <QItemSelectionModel>
#include <QMouseEvent>
#include <QJsonArray>
#include <QLabel>
#include "message_dialog.hpp"
#include <QMimeData>
#include <QResizeEvent>
#include <QScopeGuard>
#include <QScopedValueRollback>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStyledItemDelegate>
#include <QTimer>
#include <QTreeWidgetItemIterator>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>
#include <map>
#include <tuple>

namespace {
enum ItemRole {
    ProfileRole = Qt::UserRole,
    CatalogRole = Qt::UserRole + 2,
    LoadedRole,
    RequestRole,
    GroupRole,
    ConnectedRole,
    MutedIconRole,
    NavigationOrderRole,
    DatabaseArtworkRole,
    CatalogTruncatedRole,
    NavigationCountRole,
    NavigationCommentRole,
    PrefetchedCountRole
};

bool expandedCatalogPath(const QTreeWidgetItem *item) {
    for (auto *parent = item; parent; parent = parent->parent())
        if (!parent->isExpanded() || parent->isHidden())
            return false;
    return item != nullptr;
}

bool isCountableCatalogFolder(const QString &kind) {
    static const QSet<QString> folders{
        "tables", "views", "materializedViews", "functions", "procedures", "columns",
        "indexes", "foreignKeys", "checks", "constraints", "triggers", "parameters", "sequences", "packages",
        "tdStables", "tdChildren", "cnosStreams", "iotdbDevices", "iotdbMeasurements", "hivePartitions", "impalaPartitions",
        "timescaleHypertables", "timescaleAggregates", "streamTables", "streamViews",
        "streamSources", "streamSinks", "neoLabels", "neoTypes", "neoIndexes", "neoConstraints", "nebulaTags", "nebulaEdges",
        "rabbitVhosts", "rabbitQueues", "rabbitExchanges", "kafkaTopics", "kafkaGroups",
        "rocketTopics", "rocketGroups", "vectorDatabases", "vectorCollections", "vectorFields",
        "vectorIndexes", "vectorPartitions", "vectorAliases", "vectorTenants", "vectorPropertyIndexes"
    };
    return folders.contains(kind);
}

bool isCatalogObjectCollection(const QString &kind) {
    static const QSet<QString> folders{
        "tableGroup", "users", "events", "jobs", "synonyms", "packages", "keys",
        "mongoCollections", "redisKeys", "timescaleChunks", "etcdKeys", "consulKeys", "natsStreams",
        "messageGroup", "firestoreCollections", "couchbaseBuckets", "cosmosDatabases",
        "ravenCollections", "couchdbDatabases", "hbaseTables", "searchIndexes", "searchAliases", "dynamoTables", "kylinLogicalViews", "kylinInternalTables",
        "kylinProjectAccess", "kylinUsers", "kylinGroups"
    };
    return isCountableCatalogFolder(kind) || folders.contains(kind);
}

bool isNavigationObject(const QString &kind) {
    static const QSet<QString> fixedEntries{
        "note", "queryLibrary", "querySnippets", "snippetGroup", "redisQuery", "packageSpec", "packageBody",
        "nativeWireInfo", "httpServiceInfo", "etcdStatus", "zooStatus", "rabbitOverview", "rabbitBindings",
        "kafkaBrokers", "rocketBrokers", "rocketQueues", "rocketOffsets"
    };
    return !isCatalogObjectCollection(kind) && !fixedEntries.contains(kind);
}

QString catalogCountText(int count, bool truncated) {
    auto text = QString::number(count);
    if (truncated)
        text += '+';
    return text;
}

void setNavigationAnnotations(QTreeWidgetItem *item, const QString &count, const QString &comment) {
    if (item->data(0, NavigationCountRole).toString() != count)
        item->setData(0, NavigationCountRole, count);
    if (item->data(0, NavigationCommentRole).toString() != comment)
        item->setData(0, NavigationCommentRole, comment);
    const auto description = count.isEmpty() || comment.isEmpty()
        ? count + comment : count + "  " + comment;
    if (item->data(0, Qt::AccessibleDescriptionRole).toString() != description)
        item->setData(0, Qt::AccessibleDescriptionRole, description);
}

QIcon navigationObjectIcon(const QString& kind, bool expandable = false) {
    static const auto icons = [] {
        QHash<QString, QIcon> result;
        const auto add = [&result](const QString& asset, std::initializer_list<const char*> kinds) {
            const QIcon icon(":/navigation-icons/" + asset + ".png");
            for (const auto* value : kinds) result.insert(QString::fromLatin1(value), icon);
        };
        add("database", {"database", "redisDatabase", "vectorDatabase", "vectorDatabases"});
        add("folder", {"tablespaces"});
        add("database-inactive", {"inactiveDatabase"});
        add("schema", {"schema"});
        add("folder", {"redisQuery", "connectionGroup", "tableGroup", "queryLibrary", "querySnippets", "snippetGroup", "etcdDirectory", "consulPrefix"});
        add("table", {"table", "tables", "dynamoTable", "dynamoTables", "hbaseTable", "hbaseTables", "couchdbDatabase", "mongoCollection", "mongoCollections", "tdChildren", "tdStables", "cnosStreams", "cnosStream", "vectorCollection", "vectorCollections"});
        add("view", {"view", "views", "kylinLogicalViews", "kylinLogicalView"});
        add("materialized-view", {"materializedView", "materializedViews", "kylinInternalTables", "kylinInternalTable"});
        add("procedure", {"procedure", "procedures"});
        add("function", {"function", "functions"});
        add("trigger", {"trigger", "triggers"});
        add("event", {"event", "events", "job", "jobs"});
        add("users", {"user", "users", "serverAccounts", "kafkaGroup", "kafkaGroups", "rocketGroup", "rocketGroups",
            "kylinProjectAccess", "kylinAccess", "kylinUser", "kylinUsers", "kylinGroup", "kylinGroups"});
        add("column", {"column", "parameter", "parameters", "vectorField"});
        add("columns", {"columns", "vectorFields"});
        add("key", {"index", "indexes", "keys", "primaryKey", "uniqueKey", "constraints",
                    "redisKey", "redisKeys", "neoIndex", "neoIndexes", "neoConstraint", "neoConstraints", "vectorIndex", "vectorIndexes",
                    "vectorPropertyIndex", "vectorPropertyIndexes"});
        add("folder", {"vectorPartitions", "vectorPartition"});
        add("users", {"vectorTenants", "vectorTenant"});
        add("link", {"foreignKey", "foreignKeys", "synonym", "synonyms", "nebulaEdge", "nebulaEdges",
                     "neoType", "neoTypes", "rabbitBindings", "vectorAlias", "vectorAliases"});
        add("sequence", {"sequence", "sequences", "rocketQueues", "rocketOffsets"});
        add("network", {"neoLabel", "neoLabels", "nebulaSpace", "nebulaTag", "nebulaTags",
                        "kafkaBrokers", "rocketBrokers", "zooNode", "iotdbDevice", "iotdbDevices", "iotdbTableDevices"});
        add("query", {"querySnippet", "queryLibraryFile"});
        return result;
    }();
    using Icon = quesail::ui::QuickActionIcon;
    if (kind == "tablespace") return quesail::ui::quickActionIcon(Icon::Backup, false);
    if (kind == "check" || kind == "checks") return quesail::ui::quickActionIcon(Icon::Check, false);
    const auto icon = icons.constFind(kind);
    return icon != icons.cend() ? *icon : quesail::ui::objectIcon(kind, expandable);
}

// Keep local snippets and connection tools below catalog rows added by a refresh.
int catalogInsertionRow(const QTreeWidgetItem *parent, const quesail::CatalogNode& node = {}) {
    const bool connection = parent->data(0, CatalogRole).value<quesail::CatalogNode>().kind == "connection";
    const auto priority = [connection](const QString& kind) {
        if (kind == "querySnippets" || kind == "queryLibrary") return 1;
        if (connection && kind == "serverAccounts") return 2;
        if (connection && kind == "tablespaces") return 3;
        return 0;
    };
    const int rank = priority(node.kind);
    int row = parent->childCount();
    for (; row > 0; --row) {
        const auto previous = parent->child(row - 1)->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (priority(previous.kind) > rank)
            continue;
        if (node.kind == "redisDatabase" &&
            (previous.kind != "redisDatabase" || previous.database.toInt() > node.database.toInt()))
            continue;
        break;
    }
    return row;
}


bool isConnectionRow(const QTreeWidgetItem *item) {
    return item && !item->data(0, ProfileRole).toString().isEmpty() &&
           item->data(0, CatalogRole).value<quesail::CatalogNode>().kind ==
               "connection";
}

class NavigationOrderItem final : public QTreeWidgetItem {
  public:
    using QTreeWidgetItem::QTreeWidgetItem;

    bool operator<(const QTreeWidgetItem &other) const override {
        return data(0, NavigationOrderRole).toInt() <
               other.data(0, NavigationOrderRole).toInt();
    }
};

bool batchSelectable(const QModelIndex& index) {
    const auto kind = index.data(CatalogRole).value<quesail::CatalogNode>().kind;
    return kind == "table" || quesail::isSourceRelation(kind) || quesail::isRoutineObject(kind);
}

class NavigationTree final : public quesail::ui::ObjectTree {
  public:
    using Reorder =
        std::function<void(QTreeWidgetItem *source, QTreeWidgetItem *parent,
                           const QTreeWidgetItem *anchor, bool after)>;

    NavigationTree(QWidget *parent, std::function<bool()> canReorder,
                   Reorder reorder)
        : ObjectTree(parent), canReorder_(std::move(canReorder)),
          reorder_(std::move(reorder)) {
        setSelectionMode(QAbstractItemView::ExtendedSelection);
        setDragDropMode(QAbstractItemView::DragDrop);
        setDefaultDropAction(Qt::MoveAction);
        setDropIndicatorShown(false);
    }

  protected:
    void drawBranches(QPainter* painter, const QRect& rect, const QModelIndex& index) const override {
        ObjectTree::drawBranches(painter, rect, index);
        const auto node = index.data(CatalogRole).value<quesail::CatalogNode>();
        if (node.kind != "column") return;
        const int side = qMin(indentation() - 4, rect.height() - 2);
        if (side <= 0) return;
        // Column rows already have an unused branch slot. Keep the label aligned.
        const int inset = (indentation() - side) / 2;
        const int x = layoutDirection() == Qt::RightToLeft ? rect.left() + inset
                                                          : rect.right() + 1 - inset - side;
        static const QIcon columnIcon = navigationObjectIcon("column");
        static const QIcon primaryKeyIcon = navigationObjectIcon("primaryKey");
        const auto& icon = node.tableProperties.value("primaryKeyColumn").toBool() ? primaryKeyIcon : columnIcon;
        icon.paint(painter, QRect(x, rect.y() + (rect.height() - side) / 2, side, side));
    }

    void selectionChanged(const QItemSelection& selected, const QItemSelection& deselected) override {
        ObjectTree::selectionChanged(selected,deselected);
        if (adjustingSelection_ || !selectionModel()) return;
        const auto rows=selectionModel()->selectedRows(0);
        if (rows.size()<2) return;
        const auto current=currentIndex();
        const auto anchor=rows.contains(current) ? current : rows.front();
        QItemSelection outside;
        for (const auto& row : rows)
            if (row!=anchor && (row.parent()!=anchor.parent() || !batchSelectable(anchor) || !batchSelectable(row)))
                outside.select(row,row);
        if (outside.isEmpty()) return;
        const QScopedValueRollback<bool> guard(adjustingSelection_,true);
        selectionModel()->select(outside,QItemSelectionModel::Deselect | QItemSelectionModel::Rows);
    }

    void mousePressEvent(QMouseEvent* event) override {
        const auto modifiers = event->modifiers();
        if (event->button() == Qt::LeftButton && (modifiers & (Qt::ShiftModifier | Qt::ControlModifier))) {
            const auto selected = selectionModel()->selectedRows(0);
            const auto requested = indexAt(event->pos());
            if (!selected.isEmpty() && requested.isValid() &&
                (requested.parent() != selected.front().parent() ||
                 (requested != selected.front() && (!batchSelectable(requested) || !batchSelectable(selected.front()))))) {
                event->accept();
                return;
            }
        }
        ObjectTree::mousePressEvent(event);
    }

    bool viewportEvent(QEvent *event) override {
        if (event->type() == QEvent::Resize)
            header()->setMinimumSectionSize(
                static_cast<QResizeEvent *>(event)->size().width());
        return ObjectTree::viewportEvent(event);
    }

    QStringList mimeTypes() const override { return {mimeType_}; }

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QMimeData *mimeData(const QList<QTreeWidgetItem *> &items) const override {
#else
    QMimeData *mimeData(const QList<QTreeWidgetItem *> items) const override {
#endif
        if (items.size() != 1)
            return nullptr;
        const auto key = dragKey(items.front());
        if (key.isEmpty())
            return nullptr;
        auto *data = new QMimeData;
        data->setData(mimeType_, key);
        return data;
    }

    void startDrag(Qt::DropActions) override {
        auto *source = currentItem();
        if (!source || selectedItems().size() != 1 || !canReorder_())
            return;
        auto *data = mimeData({source});
        if (!data)
            return;
        auto *drag = new QDrag(this);
        drag->setMimeData(data);
        auto preview = visualItemRect(source).intersected(viewport()->rect());
        preview.setWidth(qMin(preview.width(), 240));
        if (!preview.isEmpty()) {
            drag->setPixmap(viewport()->grab(preview));
            drag->setHotSpot({8, preview.height() / 2});
        }
        drag->exec(Qt::MoveAction);
        clearDrop();
    }

    void dragEnterEvent(QDragEnterEvent *event) override {
        setMoveAccepted(event, isOurDrag(event));
    }

    void dragMoveEvent(QDragMoveEvent *event) override {
        const auto drop = destination(event);
        auto *marker = drop.anchor;
        dropIntoGroup_ =
            drop.parent && !marker && drop.parent != invisibleRootItem();
        if (dropIntoGroup_)
            marker = drop.parent;
        if (drop.parent && !marker) {
            for (int i = topLevelItemCount() - 1; i >= 0; --i)
                if (!topLevelItem(i)->isHidden()) {
                    marker = topLevelItem(i);
                    break;
                }
        }
        dropIndex_ = marker ? QPersistentModelIndex(indexFromItem(marker))
                            : QPersistentModelIndex{};
        dropAfter_ = drop.after || !drop.anchor;
        const auto y = dropPoint(event).y();
        if (isOurDrag(event) && hasAutoScroll() &&
            (y < autoScrollMargin() ||
             y >= viewport()->height() - autoScrollMargin()))
            startAutoScroll();
        else
            stopAutoScroll();
        setMoveAccepted(event, drop.parent);
        viewport()->update();
    }

    void dragLeaveEvent(QDragLeaveEvent *event) override {
        clearDrop();
        ObjectTree::dragLeaveEvent(event);
    }

    void dropEvent(QDropEvent *event) override {
        const auto drop = destination(event);
        clearDrop();
        setMoveAccepted(event, drop.parent);
        if (drop.parent)
            reorder_(currentItem(), drop.parent, drop.anchor, drop.after);
    }

    void paintEvent(QPaintEvent *event) override {
        ObjectTree::paintEvent(event);
        if (!dropIndex_.isValid())
            return;
        auto *item = itemFromIndex(dropIndex_);
        QPainter painter(viewport());
        const auto highlight = palette().highlight().color();
        painter.setPen(QPen(highlight, 2));
        if (dropIntoGroup_) {
            auto highlightFill = highlight;
            highlightFill.setAlpha(42);
            painter.setBrush(highlightFill);
            painter.drawRect(visualItemRect(item).adjusted(1, 1, -2, -2));
            return;
        }
        const int left = visualItemRect(item).left();
        // The insertion line goes below the expanded row and its visible
        // children.
        while (dropAfter_ && item->isExpanded() && item->childCount()) {
            int last = item->childCount() - 1;
            while (last >= 0 && item->child(last)->isHidden())
                --last;
            if (last < 0)
                break;
            item = item->child(last);
        }
        const auto row = visualItemRect(item);
        const int y = qBound(1, dropAfter_ ? row.bottom() : row.top(),
                             viewport()->height() - 1);
        painter.drawLine(qMax(0, left), y, viewport()->width() - 1, y);
    }

  private:
    struct Destination {
        QTreeWidgetItem *parent = nullptr;
        QTreeWidgetItem *anchor = nullptr;
        bool after = false;
    };
    static constexpr auto mimeType_ = "application/x-quesail-navigation-row";
    const QByteArray dragPrefix_ = QUuid::createUuid().toByteArray();
    std::function<bool()> canReorder_;
    Reorder reorder_;
    QPersistentModelIndex dropIndex_;
    bool dropAfter_ = false;
    bool dropIntoGroup_ = false;
    bool adjustingSelection_ = false;

    QByteArray dragKey(const QTreeWidgetItem *item) const {
        if (NavigationPane::isConnectionGroup(item))
            return dragPrefix_ + 'g' +
                   item->data(0, GroupRole).toString().toUtf8();
        if (isConnectionRow(item))
            return dragPrefix_ + 'c' +
                   item->data(0, ProfileRole).toString().toUtf8();
        return {};
    }

    bool isOurDrag(const QDropEvent *event) const {
        const auto key = dragKey(currentItem());
        return !key.isEmpty() && canReorder_() &&
               (event->possibleActions() & Qt::MoveAction) &&
               event->mimeData()->data(mimeType_) == key;
    }

    static QPoint dropPoint(const QDropEvent *event) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        return event->position().toPoint();
#else
        return event->pos();
#endif
    }

    Destination destination(const QDropEvent *event) const {
        if (!isOurDrag(event))
            return {};
        const auto pos = dropPoint(event);
        const auto *source = currentItem();
        auto *target = itemAt(pos);
        const bool targetGroup = NavigationPane::isConnectionGroup(target);
        auto *root = invisibleRootItem();
        if (target == source)
            return {};
        if (NavigationPane::isConnectionGroup(source)) {
            if (targetGroup)
                return {root, target,
                        pos.y() > visualItemRect(target).center().y()};
            return {};
        }
        if (targetGroup)
            return {target};
        if (isConnectionRow(target))
            return {target->parent() ? target->parent() : root, target,
                    pos.y() > visualItemRect(target).center().y()};
        if (!target && viewport()->rect().contains(pos))
            return {root};
        return {};
    }

    static void setMoveAccepted(QDropEvent *event, bool accepted) {
        if (accepted) {
            event->setDropAction(Qt::MoveAction);
            event->accept();
        } else {
            event->ignore();
        }
    }

    void clearDrop() {
        stopAutoScroll();
        dropIndex_ = QPersistentModelIndex{};
        viewport()->update();
    }
};

class NavigationIconDelegate final : public quesail::ui::EnlargedItemIconDelegate {
  public:
    using EnlargedItemIconDelegate::EnlargedItemIconDelegate;

  protected:
    QRect artworkRect(const QRect& decoration) const override { return decoration; }

    void paintItemContents(QPainter *painter, const QStyle &style,
                           const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        if (quesail::ui::paintSearchHighlights(painter, style, option,
                index.data(quesail::ui::searchHighlightRole).toList()))
            return;
        const auto count = index.data(NavigationCountRole).toString();
        const auto comment = index.data(NavigationCommentRole).toString();
        if (count.isEmpty() && comment.isEmpty()) {
            EnlargedItemIconDelegate::paintItemContents(painter, style, option, index);
            return;
        }

        auto name = option;
        name.text = displayText(index.data(Qt::DisplayRole), option.locale);
        EnlargedItemIconDelegate::paintItemContents(painter, style, name, index);

        const auto margin = style.pixelMetric(QStyle::PM_FocusFrameHMargin, &option, option.widget) + 1;
        const auto textRect = style.subElementRect(QStyle::SE_ItemViewItemText, &option, option.widget)
                                  .adjusted(margin, 0, -margin, 0);
        if (textRect.isEmpty())
            return;

        const bool rtl = option.direction == Qt::RightToLeft;
        const int direction = rtl ? -1 : 1;
        const auto &metrics = option.fontMetrics;
        const int gap = metrics.horizontalAdvance(QStringLiteral("  "));
        int cursor = (rtl ? textRect.right() + 1 : textRect.left()) +
                     direction * metrics.horizontalAdvance(name.text);
        const int baseline = textRect.top() + (textRect.height() - metrics.height()) / 2 + metrics.ascent();
        painter->save();
        painter->setClipRect(textRect, Qt::IntersectClip);
        painter->setFont(option.font);
        const auto drawAnnotation = [&](const QString &text, const QColor &color) {
            if (text.isEmpty())
                return;
            cursor += direction * gap;
            const int width = metrics.horizontalAdvance(text);
            painter->setPen(color);
            painter->drawText(QPoint(rtl ? cursor - width : cursor, baseline), text);
            cursor += direction * width;
        };
        drawAnnotation(count, QColor("#296b98"));
        drawAnnotation(comment, QColor("#65717e"));
        painter->restore();
    }

    QIcon artworkForPainting(const QStyleOptionViewItem &option,
                             const QModelIndex &index) const override {
        if (!index.data(DatabaseArtworkRole).toBool())
            return option.icon;

        const auto key = option.icon.cacheKey();
        if (const auto *cropped = databaseArtwork_.object(key))
            return *cropped;

        // Logos may have transparent margins in both the original and the
        // bundled canvas. Trim them only when painting a database node.
        const auto source = option.icon.pixmap(QSize(128, 128));
        const auto pixels = source.toImage().convertToFormat(QImage::Format_ARGB32);
        QRect bounds;
        for (int y = 0; y < pixels.height(); ++y) {
            const auto *row = reinterpret_cast<const QRgb *>(pixels.constScanLine(y));
            for (int x = 0; x < pixels.width(); ++x)
                if (qAlpha(row[x]) > 8)
                    bounds |= QRect(x, y, 1, 1);
        }
        if (bounds.isEmpty())
            return option.icon;
        const auto crop = bounds.adjusted(-1, -1, 1, 1).intersected(pixels.rect());
        const QIcon cropped(source.copy(crop));
        databaseArtwork_.insert(key, new QIcon(cropped));
        return cropped;
    }

    void initStyleOption(QStyleOptionViewItem *option,
                         const QModelIndex &index) const override {
        QStyledItemDelegate::initStyleOption(option, index);
        const auto annotations = index.data(Qt::AccessibleDescriptionRole).toString();
        if (!annotations.isEmpty())
            option->text += "  " + annotations;
        if (!index.data(MutedIconRole).toBool() || option->icon.isNull())
            return;

        if (index.data(CatalogRole).value<quesail::CatalogNode>().kind == "database") {
            option->icon = navigationObjectIcon("inactiveDatabase");
            return;
        }

        const auto key = option->icon.cacheKey();
        if (const auto *muted = mutedIcons_.object(key)) {
            option->icon = *muted;
            return;
        }

        // Composite the original artwork over the row background at half
        // opacity.
        const auto source =
            option->icon.pixmap(option->icon.availableSizes().value(0));
        if (source.isNull())
            return;
        QPixmap muted(source.size());
        muted.setDevicePixelRatio(source.devicePixelRatio());
        muted.fill(Qt::transparent);
        {
            QPainter painter(&muted);
            painter.setOpacity(0.5);
            painter.drawPixmap(0, 0, source);
        }
        option->icon = QIcon(muted);
        mutedIcons_.insert(key, new QIcon(option->icon));
    }

  private:
    mutable QCache<qint64, QIcon> mutedIcons_;
    mutable QCache<qint64, QIcon> databaseArtwork_;
};

template <class Entry>
bool reorderEntries(QVector<Entry> &entries, const QString &id,
                    const QString &targetId, bool after) {
    const auto from =
        std::find_if(entries.begin(), entries.end(),
                     [&](const auto &entry) { return entry.id == id; });
    const auto target =
        std::find_if(entries.begin(), entries.end(),
                     [&](const auto &entry) { return entry.id == targetId; });
    if (from == entries.end() || target == entries.end() || from == target)
        return false;
    const auto to = target + (after ? 1 : 0);
    if (from == to || from + 1 == to)
        return false;
    if (from < to)
        std::rotate(from, from + 1, to);
    else
        std::rotate(to, from, from + 1);
    return true;
}
} // namespace

NavigationPane::NavigationPane(quesail::QueryService &service,
                               QVector<quesail::ConnectionProfile> &profiles,
                               const quesail::ProfileStore &profileStore,
                               QString metadataPath,
                               QJsonObject &tableSettings,
                               SaveTableSettings saveTableSettings,
                               CredentialPrompt prompt, QWidget *parent)
    : QWidget(parent), service_(service), profiles_(profiles),
      profileStore_(profileStore), prompt_(std::move(prompt)),
      tree_(new NavigationTree(
          this,
          [this] { return !service_.busy() && !dialogOpen_ && !menuOpen_; },
          [this](auto *source, auto *parent, const auto *anchor, bool after) {
              reorderNavigation(source, parent, anchor, after);
          })),
      search_(new quesail::ui::TextInput(this)),
      locate_(new quesail::ui::Button("在完整导航树中定位", "locateNavigationItem", this)),
      metadataPath_(std::move(metadataPath)), cachedResults_(new QWidget(this)),
      cachedResultsTitle_(new QLabel("正在搜索元数据缓存…", cachedResults_)),
      cachedTree_(new quesail::ui::ObjectTree(cachedResults_)),
      tableSettings_(tableSettings),
      saveTableSettings_(std::move(saveTableSettings)) {
    setObjectName("navigationPane");
    setMinimumWidth(210);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 0, 5, 5);
    layout->setSpacing(4);

    tree_->setObjectName("connectionTree");
    tree_->setHeaderHidden(true);
    tree_->setItemDelegate(new NavigationIconDelegate(tree_));
    tree_->setIndentation(17);
    tree_->setExpandsOnDoubleClick(false);
    tree_->setTextElideMode(Qt::ElideNone);
    tree_->header()->setStretchLastSection(false);
    tree_->header()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    tree_->setContextMenuPolicy(Qt::CustomContextMenu);
    layout->addWidget(tree_, 1);
    using HoverDetails = quesail::ui::HoverDetails;
    auto* navigationDetails = new HoverDetails(*tree_->viewport(), HoverDetails::Placement::FollowCursor,
        [this](const QPoint& point) -> HoverDetails::Content {
            auto* item = tree_->itemAt(point);
            if (!item) return {};
            const auto node = item->data(0, CatalogRole).value<quesail::CatalogNode>();
            const bool connection = node.kind == "connection";
            const bool schema = node.kind == "schema";
            if (!connection && !schema && node.kind != "database") return {};
            const auto id = item->data(0, ProfileRole).toString();
            const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                [&id](const auto& entry) { return entry.id == id; });
            if (profile == profiles_.cend()) return {};

            auto anchor = tree_->visualItemRect(item);
            anchor.setLeft(0);
            anchor.setRight(tree_->viewport()->width() - 1);
            if (!connection) {
                const QString status = namespaceOpen(item) ? "已打开" : "已关闭";
                HoverDetails::Content content{anchor, item->icon(0), item->text(0),
                    {{"类型", schema ? "Schema" : "数据库"}, {"连接", profile->name}, {"状态", status}}};
                if (schema && !node.database.isEmpty())
                    content.rows.insert(2, {"数据库", node.database});
                const auto detail = item->toolTip(0);
                if (!detail.isEmpty() && detail != status)
                    content.rows.push_back({"详情", detail});
                return content;
            }
            HoverDetails::Content content{anchor, quesail::ui::databaseIcon(profile->driver),
                                          profile->name, {}};
            auto& rows = content.rows;
            rows.push_back({"类型", quesail::databaseKindName(profile->driver)});
            if (profile->driver == quesail::DatabaseKind::OceanBase ||
                profile->driver == quesail::DatabaseKind::OceanBaseOracle)
                rows.push_back({"租户兼容模式", profile->driver == quesail::DatabaseKind::OceanBaseOracle
                    ? "Oracle 兼容" : "MySQL 兼容"});
            rows.push_back({"状态", service_.isConnected(id) ? "已打开" : "已关闭"});
            const bool file = quesail::isFileDatabase(profile->driver) || profile->h2File;
            if (!file && !profile->host.isEmpty()) {
                rows.push_back({"主机", profile->host});
                if (profile->port > 0) rows.push_back({"端口", QString::number(profile->port)});
            }
            if (!profile->database.isEmpty())
                rows.push_back({file ? "文件" : "数据库", profile->database});
            if (!profile->user.isEmpty()) rows.push_back({"用户名", profile->user});
            if (!profile->serverVersion.isEmpty()) rows.push_back({"服务端版本", profile->serverVersion});
            return content;
        });
    for (auto* bar : {tree_->verticalScrollBar(), tree_->horizontalScrollBar()})
        connect(bar, &QScrollBar::valueChanged, navigationDetails, &QWidget::hide);
    connect(tree_->model(), &QAbstractItemModel::rowsRemoved, navigationDetails, &QWidget::hide);
    connect(tree_->model(), &QAbstractItemModel::modelReset, navigationDetails, &QWidget::hide);
    connect(tree_, &QTreeWidget::itemCollapsed, navigationDetails, &QWidget::hide);


    auto *cachedLayout = new QVBoxLayout(cachedResults_);
    cachedLayout->setContentsMargins(0, 0, 0, 0);
    cachedLayout->setSpacing(4);
    cachedResultsTitle_->setObjectName("cachedNavigationResultsTitle");
    cachedLayout->addWidget(cachedResultsTitle_);
    cachedTree_->setObjectName("cachedNavigationResults");
    cachedTree_->setHeaderHidden(true);
    cachedTree_->setUniformRowHeights(true);
    cachedTree_->setIndentation(17);
    cachedTree_->setItemDelegate(new NavigationIconDelegate(cachedTree_));
    cachedTree_->setExpandsOnDoubleClick(false);
    cachedLayout->addWidget(cachedTree_, 1);
    layout->addWidget(cachedResults_, 1);
    cachedResults_->hide();

    cachedSearchDelay_.setSingleShot(true);
    cachedSearchDelay_.setInterval(150);
    connect(&cachedSearchDelay_, &QTimer::timeout, this,
            &NavigationPane::searchCachedObjects);
    connect(&service_, &quesail::QueryService::metadataCompleted, this,
            [this](const QString &, const quesail::MetadataResult &result) {
                if (!search_->text().trimmed().isEmpty() && result.snapshot &&
                    !result.fromDisk && !result.superseded)
                    scheduleCachedSearch();
            });
    connect(&service_, &quesail::QueryService::catalogCountsCompleted, this,
            &NavigationPane::applyPrefetchedCounts);
    connect(&service_, &quesail::QueryService::metadataInvalidated, this,
            [this](const QString &profile, const QString &) { invalidatePrefetchedCounts(profile); });
    connect(&service_, &quesail::QueryService::catalogCompleted, this,
            [this](const QString &request, const quesail::CatalogResult &result) {
                if (request == catalogRequest_ && !catalogRequest_.isEmpty())
                    applyCatalogResult(request, result);
                else
                    scheduleRefresh();
            });
    connect(cachedTree_, &QTreeWidget::itemSelectionChanged, this,
            &NavigationPane::updateLocateAvailability);
    connect(cachedTree_, &QTreeWidget::itemDoubleClicked, this,
            [this](QTreeWidgetItem *item) {
                cachedTree_->afterDoubleClick(item, [this](QTreeWidgetItem *hit) {
                    locateCachedItem(hit);
                });
            });

    search_->setObjectName("connectionSearch");
    search_->setPlaceholderText("搜索缓存对象…");
    search_->setToolTip("搜索所有连接的本地元数据缓存");
    search_->setClearButtonEnabled(true);
    search_->addAction(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Search, false),
                       QLineEdit::LeadingPosition);
    auto *searchRow = new QHBoxLayout;
    searchRow->setSpacing(2);
    searchRow->addWidget(search_, 1);
    locate_->setIcon(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Locate, false));
    locate_->setToolButtonStyle(Qt::ToolButtonIconOnly);
    locate_->setToolTip("在导航树中打开路径并定位所选对象");
    locate_->setEnabled(false);
    searchRow->addWidget(locate_);
    auto *collapse = new quesail::ui::Button("收起", "collapseNavigation", quesail::ui::QuickActionIcon::Fold);
    collapse->setToolTip("折叠全部导航节点");
    searchRow->addWidget(collapse);
    layout->addLayout(searchRow);

    connect(collapse, &QToolButton::clicked, this, [this] {
        if (cachedResults_->isVisible())
            cachedTree_->collapseAll();
        else
            tree_->collapseAll();
    });
    connect(locate_, &QToolButton::clicked, this, [this] {
        locateCachedItem(cachedTree_->currentItem());
    });
    connect(search_, &QLineEdit::textChanged, this, [this] {
        cachedLocation_.reset();
        scheduleCachedSearch();
    });
    connect(tree_, &QTreeWidget::itemSelectionChanged, this,
            &NavigationPane::selectionChanged);
    connect(tree_, &QTreeWidget::currentItemChanged, this,
            &NavigationPane::cancelFolderNavigation);
    connect(tree_, &QTreeWidget::itemClicked, this, [this] { cachedLocation_.reset(); });
    connect(tree_, &QTreeWidget::itemExpanded, this,
            &NavigationPane::requestLoad);
    connect(tree_, &QTreeWidget::itemCollapsed, this,
            [this](QTreeWidgetItem *item) {
                const auto index = tree_->indexFromItem(item);
                if (pendingFolder_ && pendingFolder_->parent == index)
                    cancelFolderNavigation();
                if (countPrefetch_ && !expandedCatalogPath(itemFor(countPrefetch_->parent)))
                    countPrefetch_->stop->store(true);
                if (cachedLocation_) {
                    for (auto *waiting = itemFor(cachedLocation_->waiting); waiting; waiting = waiting->parent())
                        if (waiting == item) {
                            cachedLocation_.reset();
                            break;
                        }
                }
            });
    connect(tree_, &QTreeWidget::itemDoubleClicked, this,
            [this](QTreeWidgetItem *item) {
                tree_->afterDoubleClick(item,
                                        [this](QTreeWidgetItem *activated) {
                                            activate(activated);
                                        });
            });
    connect(tree_, &QWidget::customContextMenuRequested, this,
            [this](const QPoint &point) {
                showContextMenu(tree_->itemAt(point),
                                tree_->viewport()->mapToGlobal(point));
            });
}

void NavigationPane::activate(QTreeWidgetItem *item) {
    if (!item->data(0, GroupRole).toString().isEmpty()) {
        item->setExpanded(!item->isExpanded());
        return;
    }
    const auto data = item->data(0, CatalogRole);
    if (!data.isValid())
        return;
    const auto node = data.value<quesail::CatalogNode>();
    if (node.kind == "connection" && !node.expandable) {
        openConnection(item);
        return;
    }
    if (node.kind == "redisKeys" || node.kind == "redisQuery") {
        emit objectsRequested(item);
        return;
    }
    if (node.kind == "redisDatabase") {
        item->setExpanded(true);
        emit objectsRequested(item);
        return;
    }
    if (node.kind == "serverAccounts") {
        emit serverAccountsRequested(item->data(0, ProfileRole).toString());
        return;
    }
    if (node.kind == "querySnippet") { emit snippetRequested(node.key); return; }
    if (node.kind == "queryLibraryFile") {
        emit queryLibraryFileRequested(item->data(0, ProfileRole).toString(), node.database, node.schema, node.key);
        return;
    }
    if (node.kind == "querySnippets" || node.kind == "queryLibrary" || node.kind == "snippetGroup") {
        emit queryLibraryRequested(item->data(0, ProfileRole).toString(), node.database, node.schema, node.key);
        return;
    }
    if (node.kind == "table" || quesail::isSourceRelation(node.kind) || node.kind == "redisKey" || node.kind == "mongoCollection" ||
        QStringList{"rabbitOverview", "rabbitQueue", "rabbitExchange", "rabbitBindings", "rabbitConsumers", "etcdStatus", "etcdKey", "consulKey", "consulToken", "consulRole", "consulPolicy", "nacosConfig", "zooStatus", "kafkaBrokers", "kafkaGroup", "kafkaPartition", "pulsarPartition", "pulsarSubscription",
                    "rocketBrokers", "rocketQueues", "rocketOffsets", "rocketQueue", "rocketGroup", "searchIndex", "searchAlias",
                    "couchbaseCollection", "firestoreCollection", "cosmosContainer", "ravenCollection", "couchdbDatabase", "hbaseTable", "dynamoTable", "natsConsumer", "natsInfo", "artemisQueue", "artemisAddress", "sqsQueue", "serviceBusQueue", "pubSubTopic", "pubSubSubscription", "mqttTopic", "salesforceField", "salesforceObject",
                    "timescaleAggregate", "timescaleChunk", "streamTable", "streamView", "streamSource", "streamSink", "messageResource",
                    "serviceBusSubscription", "vectorCollection", "vectorPartition", "vectorIndex", "vectorField", "vectorAlias",
                    "vectorTenant", "vectorPropertyIndex"}.contains(node.kind))
        emit previewRequested(item);
    else if (node.kind=="trigger" && std::any_of(profiles_.cbegin(),profiles_.cend(),[&](const auto& p){return p.id==item->data(0,ProfileRole).toString() && quesail::supportsSourceDesign(p.driver,"trigger");}))
        emit sourceRequested(item);
    else if (QStringList{"column", "index", "constraint", "foreignKey", "check", "trigger",
                         "primaryKey"}
                 .contains(node.kind))
        emit tableChildRequested(item);
    else if (node.kind == "sequence" || node.kind == "tablespace")
        emit previewRequested(item);
    else if (node.kind == "function" || node.kind == "procedure" || node.kind=="packageSpec" || node.kind=="packageBody")
        emit sourceRequested(item);
    else if (node.expandable) {
        const bool expanding = !item->isExpanded();
        item->setExpanded(expanding);
        if (expanding)
            emit objectsRequested(item);
    }
}

void NavigationPane::showContextMenu(QTreeWidgetItem *item,
                                     const QPoint &global) {
    if (menuOpen_)
        return;
    menuOpen_ = true;
    const auto menuClosed = qScopeGuard([this] {
        menuOpen_ = false;
        const auto results = std::exchange(deferredResults_, {});
        for (const auto &[request, result] : results)
            applyCatalogResult(request, result);
        if (snippetRefreshPending_) refreshSnippetNodes();
        scheduleRefresh();
    });
    const bool partOfSelection = item && tree_->selectionModel()->isSelected(tree_->indexFromItem(item));
    tree_->setCurrentItem(item, 0, partOfSelection ? QItemSelectionModel::NoUpdate : QItemSelectionModel::ClearAndSelect);
    emit selectionChanged();
    quesail::ui::ContextMenu menu(this);
    menu.setObjectName("nodeContextMenu");
    QVector<quesail::CatalogNode> selected;
    if (partOfSelection) {
        const auto id = item->data(0, ProfileRole).toString();
        auto rows = tree_->selectedItems();
        std::sort(rows.begin(), rows.end(), [this](const auto* a, const auto* b) {
            return tree_->indexFromItem(a).row() < tree_->indexFromItem(b).row();
        });
        for (const auto* row : rows)
            if (!row->isHidden() && row->parent() == item->parent() && row->data(0, ProfileRole).toString() == id)
                selected << row->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (selected.size() > 1 && !id.isEmpty()) emit populateBatchContextMenu(&menu, id, selected);
    }
    if (menu.isEmpty()) emit populateContextMenu(&menu, item);
    if (!menu.isEmpty())
        menu.execAt(global, tree_, true);
}

void NavigationPane::appendGroupAction(QMenu &menu, quesail::NodeAction action,
                                       QTreeWidgetItem *item) {
    const bool enabled = !service_.busy() && !dialogOpen_;
    using A = quesail::NodeAction;
    using Icon = quesail::ui::QuickActionIcon;
    using quesail::ui::addIconAction;
    using quesail::ui::addIconMenu;
    if (action == A::NewGroup) {
        menu.addAction("新建分组", this, &NavigationPane::addConnectionGroup)
            ->setEnabled(enabled);
        return;
    }
    if (!item)
        return;

    const auto id = item->data(0, ProfileRole).toString();
    const auto groupId = item->data(0, GroupRole).toString();
    const auto node = item->data(0, CatalogRole).value<quesail::CatalogNode>();
    switch (action) {
    case A::RenameGroup:
        menu.addAction("重命名分组", this,
                       [this, groupId] { renameConnectionGroup(groupId); })
            ->setEnabled(enabled);
        break;
    case A::DeleteGroup:
        menu.addAction("删除分组（保留连接）", this,
                       [this, groupId] { deleteConnectionGroup(groupId); })
            ->setEnabled(enabled);
        break;
    case A::MoveConnection: {
        const auto profile =
            std::find_if(profiles_.cbegin(), profiles_.cend(),
                         [&](const auto &p) { return p.id == id; });
        if (profile == profiles_.cend())
            return;
        auto *manage = menu.addMenu("管理组");
        manage->setEnabled(enabled);
        addIconAction(*manage, Icon::NewFolder, "新建组", this, &NavigationPane::addConnectionGroup);
        auto *move = addIconMenu(*manage, Icon::Folder, "移动到分组");
        for (const auto &group : groups_) {
            auto *target = addIconAction(*move, Icon::Folder, group.name, this,
                                           [this, id, targetId = group.id] {
                                               moveConnection(id, targetId);
                                           });
            target->setCheckable(true);
            target->setChecked(group.id == profile->groupId);
        }
        move->setEnabled(!groups_.isEmpty());
        addIconAction(*manage, Icon::Close, "从组中排除", this,
                        [this, id] { moveConnection(id, {}); })
            ->setEnabled(!profile->groupId.isEmpty());
        break;
    }
    case A::ManageTableGroup: {
        auto *manage = menu.addMenu("管理组");
        manage->setEnabled(enabled);
        addIconAction(*manage, Icon::NewFolder, "新建组", this, [this, id, node] {
            manageTableGroup(id, node, TableGroupAction::Create);
        });
        auto *move = addIconMenu(*manage, Icon::Folder, "添加到组");
        const auto settings =
            tableSettings_.value(tableSettingsKey(id, node)).toObject();
        const auto names = settings["groups"].toArray();
        for (auto name : names) {
            auto label = name.toString();
            addIconAction(*move, Icon::Folder, label, this, [this, id, node, label] {
                manageTableGroup(id, node, TableGroupAction::Assign, label);
            });
        }
        move->setEnabled(node.kind == "table" && !names.isEmpty());
        addIconAction(*manage, Icon::Close, "从组中排除", this,
                        [this, id, node] {
                            manageTableGroup(id, node,
                                             TableGroupAction::Remove);
                        })
            ->setEnabled(node.kind == "table" &&
                         settings["members"].toObject().contains(node.object));
        break;
    }
    case A::RenameTableGroup:
        menu.addAction("重命名组", this,
                       [this, id, node] {
                           manageTableGroup(id, node, TableGroupAction::Rename);
                       })
            ->setEnabled(enabled);
        break;
    case A::DeleteTableGroup:
        menu.addAction("删除组（保留表）", this,
                       [this, id, node] {
                           manageTableGroup(id, node, TableGroupAction::Delete);
                       })
            ->setEnabled(enabled);
        break;
    default:
        break;
    }
}

const QVector<quesail::ConnectionGroup> &
NavigationPane::connectionGroups() const {
    return groups_;
}

void NavigationPane::setConnectionGroups(
    QVector<quesail::ConnectionGroup> groups) {
    groups_ = std::move(groups);
}

bool NavigationPane::isConnectionGroup(const QTreeWidgetItem *item) {
    return item && !item->data(0, GroupRole).toString().isEmpty();
}

QString NavigationPane::selectedConnectionGroup() const {
    auto *item = currentItem();
    if (!item || !tree_->selectionModel()->isSelected(tree_->indexFromItem(item)))
        return {};
    for (; item; item = item->parent())
        if (isConnectionGroup(item))
            return item->data(0, GroupRole).toString();
    return {};
}

QString NavigationPane::askName(const QString &title, const QString &label,
                                const QString &current) {
    if (service_.busy() || dialogOpen_)
        return {};
    setDialogOpen(true);
    const auto dialogClosed = qScopeGuard([this] { setDialogOpen(false); });
    bool accepted = false;
    const auto name =
        QInputDialog::getText(this, title, label, QLineEdit::Normal, current,
                              &accepted)
            .trimmed();
    return accepted ? name : QString{};
}

bool NavigationPane::saveConnectionLayout(
    QVector<quesail::ConnectionProfile> profiles,
    QVector<quesail::ConnectionGroup> groups) {
    if (!persistConnectionLayout(std::move(profiles), std::move(groups)))
        return false;
    rebuild();
    return true;
}

bool NavigationPane::persistConnectionLayout(
    QVector<quesail::ConnectionProfile> profiles,
    QVector<quesail::ConnectionGroup> groups) {
    quesail::WorkspaceProfiles workspace{std::move(profiles),
                                         std::move(groups)};
    try {
        profileStore_.saveWorkspace(workspace);
    } catch (const std::exception &e) {
        quesail::ui::MessageDialog::warning(this, "无法保存", QString::fromUtf8(e.what()));
        return false;
    }
    profiles_ = std::move(workspace.connections);
    groups_ = std::move(workspace.groups);
    return true;
}

void NavigationPane::reorderNavigation(QTreeWidgetItem *source,
                                       QTreeWidgetItem *parent,
                                       const QTreeWidgetItem *anchor,
                                       bool after) {
    auto profiles = profiles_;
    auto groups = groups_;
    auto *oldParent =
        source->parent() ? source->parent() : tree_->invisibleRootItem();
    const bool moved = oldParent != parent;
    bool changed = false;
    if (isConnectionGroup(source)) {
        changed = reorderEntries(groups, source->data(0, GroupRole).toString(),
                                 anchor->data(0, GroupRole).toString(), after);
    } else {
        const auto id = source->data(0, ProfileRole).toString();
        const auto groupId = parent->data(0, GroupRole).toString();
        const auto profile =
            std::find_if(profiles.begin(), profiles.end(),
                         [&](const auto &entry) { return entry.id == id; });
        if (profile == profiles.end())
            return;
        changed = profile->groupId != groupId;
        profile->groupId = groupId;
        if (anchor) {
            changed = reorderEntries(profiles, id,
                                     anchor->data(0, ProfileRole).toString(),
                                     after) ||
                      changed;
        } else {
            const auto last = std::find_if(
                profiles.crbegin(), profiles.crend(), [&](const auto &entry) {
                    return entry.groupId == groupId && entry.id != id;
                });
            if (last != profiles.crend()) {
                const auto lastId = last->id;
                changed = reorderEntries(profiles, id, lastId, true) || changed;
            }
        }
    }
    if (!changed ||
        !persistConnectionLayout(std::move(profiles), std::move(groups)))
        return;

    const QSignalBlocker block(tree_);
    if (moved)
        reparentConnection(source, oldParent, parent);
    // A sort of the affected siblings preserves existing nodes and indexes.
    QHash<QString, int> groupOrder, profileOrder;
    int rank = 0;
    for (const auto &group : groups_)
        groupOrder.insert(group.id, rank++);
    for (const auto &profile : profiles_)
        profileOrder.insert(profile.id, rank++);
    for (int i = 0; i < parent->childCount(); ++i) {
        auto *row = parent->child(i);
        const auto group = row->data(0, GroupRole).toString();
        row->setData(0, NavigationOrderRole,
                     group.isEmpty() ? profileOrder.value(
                                           row->data(0, ProfileRole).toString())
                                     : groupOrder.value(group));
    }
    parent->sortChildren(0, Qt::AscendingOrder);
    if (moved) {
        updateTreePresentation();
        if (!source->isHidden()) {
            tree_->setCurrentItem(source);
            tree_->scrollToItem(source);
        }
        emit selectionChanged();
    }
}

void NavigationPane::reparentConnection(QTreeWidgetItem *source,
                                        QTreeWidgetItem *oldParent,
                                        QTreeWidgetItem *parent) {
    QList<QTreeWidgetItem *> subtree{source}, expanded;
    for (int i = 0; i < subtree.size(); ++i) {
        auto *item = subtree.at(i);
        if (item->isExpanded())
            expanded.append(item);
        for (int child = 0; child < item->childCount(); ++child)
            subtree.append(item->child(child));
    }

    // Reparenting changes the model path. Recover queued work using the same
    // items.
    auto capture = [this](const QList<QPersistentModelIndex> &indexes) {
        QList<QTreeWidgetItem *> items;
        for (const auto &index : indexes)
            if (auto *item = itemFor(index))
                items.append(item);
        return items;
    };
    const auto pendingItems = capture(pendingLoads_);
    const auto refreshItems = capture(refreshItems_);
    auto *folderParent =
        pendingFolder_ ? itemFor(pendingFolder_->parent) : nullptr;

    parent->addChild(oldParent->takeChild(oldParent->indexOfChild(source)));
    for (auto *item : expanded)
        item->setExpanded(true);
    if (parent != tree_->invisibleRootItem())
        parent->setExpanded(true);
    auto restore = [this](const QList<QTreeWidgetItem *> &items) {
        QList<QPersistentModelIndex> indexes;
        for (auto *item : items)
            indexes.append(indexFor(item));
        return indexes;
    };
    pendingLoads_ = restore(pendingItems);
    refreshItems_ = restore(refreshItems);
    if (folderParent)
        pendingFolder_->parent = indexFor(folderParent);
}

void NavigationPane::addConnectionGroup() {
    const auto name = askName("新建连接分组", "分组名称");
    if (name.isEmpty())
        return;
    auto groups = groups_;
    groups.push_back({QUuid::createUuid().toString(QUuid::Id128), name});
    saveConnectionLayout(profiles_, std::move(groups));
}

void NavigationPane::renameSelection() {
    const auto *item = currentItem();
    if (isConnectionGroup(item))
        renameConnectionGroup(item->data(0, GroupRole).toString());
    else if (item &&
             item->data(0, CatalogRole).value<quesail::CatalogNode>().kind ==
                 "connection")
        renameConnection(item->data(0, ProfileRole).toString());
}

void NavigationPane::renameConnectionGroup(const QString &id) {
    const auto group = std::find_if(groups_.cbegin(), groups_.cend(),
                                    [&](const auto &g) { return g.id == id; });
    if (group == groups_.cend())
        return;
    const auto name = askName("重命名", "名称", group->name);
    if (name.isEmpty())
        return;
    auto groups = groups_;
    for (auto &g : groups)
        if (g.id == id)
            g.name = name;
    saveConnectionLayout(profiles_, std::move(groups));
}

void NavigationPane::renameConnection(const QString &id) {
    const auto profile =
        std::find_if(profiles_.cbegin(), profiles_.cend(),
                     [&](const auto &p) { return p.id == id; });
    if (profile == profiles_.cend())
        return;
    const auto name = askName("重命名", "名称", profile->name);
    if (name.isEmpty())
        return;
    if (std::any_of(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) {
            return p.id != id && p.name.compare(name, Qt::CaseInsensitive) == 0;
        })) {
        quesail::ui::MessageDialog::information(this, "连接名称重复",
                                 "已有同名连接，请使用其他名称。");
        return;
    }
    auto profiles = profiles_;
    for (auto &p : profiles)
        if (p.id == id)
            p.name = name;
    if (saveConnectionLayout(std::move(profiles), groups_))
        emit connectionRenamed(id, name);
}

void NavigationPane::deleteConnectionGroup(const QString &id) {
    if (service_.busy() || dialogOpen_)
        return;
    auto groups = groups_;
    const auto removed =
        std::remove_if(groups.begin(), groups.end(),
                       [&](const auto &g) { return g.id == id; });
    if (removed == groups.end())
        return;
    groups.erase(removed, groups.end());
    auto profiles = profiles_;
    for (auto &p : profiles)
        if (p.groupId == id)
            p.groupId.clear();
    if (saveConnectionLayout(std::move(profiles), std::move(groups)))
        emit statusChanged("分组已删除，连接已移至根目录");
}

void NavigationPane::moveConnection(const QString &id, const QString &groupId) {
    if (service_.busy() || dialogOpen_)
        return;
    auto profiles = profiles_;
    const auto profile =
        std::find_if(profiles.begin(), profiles.end(),
                     [&](const auto &p) { return p.id == id; });
    if (profile == profiles.end() || profile->groupId == groupId)
        return;
    profile->groupId = groupId;
    if (saveConnectionLayout(std::move(profiles), groups_))
        emit statusChanged("连接已移动");
}

QTreeWidgetItem *NavigationPane::currentItem() const {
    return tree_->currentItem();
}

QString NavigationPane::selectedObjectCategory() const {
    static const QStringList categories{"tables", "views", "functions", "procedures"};
    for (auto *item = currentItem(); item; item = item->parent()) {
        const auto kind = item->data(0, CatalogRole).value<quesail::CatalogNode>().kind;
        if (categories.contains(kind))
            return kind;
    }
    return {};
}

void NavigationPane::selectItem(QTreeWidgetItem *item, bool reveal) {
    tree_->setCurrentItem(item, 0, QItemSelectionModel::ClearAndSelect);
    if (item && reveal)
        tree_->scrollToItem(item);
}

void NavigationPane::focusTree() { tree_->setFocus(Qt::OtherFocusReason); }

QPersistentModelIndex NavigationPane::indexFor(QTreeWidgetItem *item) const {
    return QPersistentModelIndex(tree_->indexFromItem(item));
}

QTreeWidgetItem *
NavigationPane::itemFor(const QPersistentModelIndex &index) const {
    return index.isValid() ? tree_->itemFromIndex(index) : nullptr;
}

void NavigationPane::setDialogOpen(bool open) {
    dialogOpen_ = open;
    if (!open)
        scheduleRefresh();
}

void NavigationPane::cancelFolderNavigation() { pendingFolder_.reset(); }

QTreeWidgetItem *NavigationPane::connectionItem(const QString &id) const {
    return findCatalogItem(
        id, [](const auto &node) { return node.kind == "connection"; });
}

QTreeWidgetItem *
NavigationPane::findCatalogItem(const QString &id,
                                const NodePredicate &matches) const {
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        auto *item = *it;
        const auto data = item->data(0, CatalogRole);
        if (item->data(0, ProfileRole).toString() == id && data.isValid() &&
            matches(data.value<quesail::CatalogNode>()))
            return item;
    }
    return nullptr;
}

QVector<quesail::CatalogNode>
NavigationPane::namespaces(const QString &id) const {
    QVector<quesail::CatalogNode> result;
    const auto *connection = connectionItem(id);
    if (!connection)
        return result;
    for (int i = 0; i < connection->childCount(); ++i) {
        const auto *child = connection->child(i);
        if (child->isHidden())
            continue;
        const auto node =
            child->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (node.kind == "schema" || node.kind == "nebulaSpace") {
            result << node;
        } else if (node.kind == "database") {
            result << node;
            for (int j = 0; j < child->childCount(); ++j) {
                const auto *schemaItem = child->child(j);
                if (schemaItem->isHidden())
                    continue;
                const auto schema = schemaItem->data(0, CatalogRole).value<quesail::CatalogNode>();
                if (schema.kind == "schema")
                    result << schema;
            }
        }
    }
    return result;
}

bool NavigationPane::namespaceOpen(QTreeWidgetItem *item) const {
    return item && openedDatabases_.contains(databaseKey(item));
}

void NavigationPane::updateConnectionTooltip(
    const quesail::ConnectionProfile &profile) {
    if (auto *item = connectionItem(profile.id))
        item->setToolTip(
            0, profile.name + " · " +
                   quesail::databaseKindName(profile.driver) + " · " +
                   (connectionOpen(profile.id) ? "已打开" : "已关闭") +
                   "\n" + profile.serverVersion + "\n" +
                   (profile.driver == quesail::DatabaseKind::SQLite
                        ? profile.database
                        : profile.host + ":" + QString::number(profile.port)));
}

void NavigationPane::invalidateTable(const QString &id,
                                     const quesail::CatalogNode &table) {
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        auto *item = *it;
        const auto node =
            item->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (item->data(0, ProfileRole).toString() == id &&
            node.database == table.database && node.schema == table.schema &&
            (node.kind == "tables" || node.object == table.object))
            item->setData(0, LoadedRole, false);
    }
}

void NavigationPane::refreshFolder(const QString &id,
                                   const quesail::CatalogNode &context,
                                   const QString &kind, bool onlyExpanded) {
    if(kind=="packages") {
        for(QTreeWidgetItemIterator it(tree_);*it;++it){
            auto* item=*it;const auto node=item->data(0,CatalogRole).value<quesail::CatalogNode>();
            if(item->data(0,ProfileRole).toString()!=id || node.database!=context.database || node.schema!=context.schema ||
               (node.kind!="packages" && !(node.kind=="package" && node.object==context.object)) ||
               (onlyExpanded && !item->isExpanded()))continue;
            const QPersistentModelIndex index(tree_->indexFromItem(item));
            if(!refreshItems_.contains(index))refreshItems_<<index;
        }
        scheduleRefresh();return;
    }
    if(kind=="triggers" && context.kind=="trigger") {
        // A trigger is visible in both its database folder and its table folder.
        // Queue both views through the existing catalog worker.
        for(QTreeWidgetItemIterator it(tree_);*it;++it){
            auto* item=*it;const auto node=item->data(0,CatalogRole).value<quesail::CatalogNode>();
            if(item->data(0,ProfileRole).toString()!=id || node.kind!=kind ||
               node.database!=context.database || node.schema!=context.schema ||
               (!item->data(0,LoadedRole).toBool() && !item->isExpanded()) ||
               (onlyExpanded && !item->isExpanded()))continue;
            const QPersistentModelIndex index(tree_->indexFromItem(item));
            if(!refreshItems_.contains(index))refreshItems_<<index;
        }
        scheduleRefresh();
        return;
    }
    auto *item = findCatalogItem(id, [&](const auto &node) {
        return node.kind == kind && node.database == context.database && node.schema == context.schema &&
               ((kind != "indexes" && kind != "columns") || context.object.isEmpty() || node.object == context.object);
    });
    if (item && (!onlyExpanded || item->isExpanded())) {
        if(kind=="views") {
            const QPersistentModelIndex index(tree_->indexFromItem(item));
            if(!refreshItems_.contains(index))refreshItems_<<index;
            scheduleRefresh();
        } else expandCatalog(item, true, true);
    }
}

void NavigationPane::rebuild() {
    cachedLocation_.reset();
    countParents_.clear();
    if (countPrefetch_)
        countPrefetch_->stop->store(true);
    const QSignalBlocker blocker(tree_);
    auto *selected = tree_->currentItem();
    const auto selectedId =
        selected ? selected->data(0, ProfileRole).toString() : QString{};
    const auto selectedGroupId =
        selected ? selected->data(0, GroupRole).toString() : QString{};
    QHash<QString, QTreeWidgetItem *> items, groupItems;
    QHash<QString, bool> expandedGroups;
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        auto *item = *it;
        const auto id = item->data(0, ProfileRole).toString();
        if (!id.isEmpty() &&
            item->data(0, CatalogRole).value<quesail::CatalogNode>().kind ==
                "connection")
            items[id] = item;
        const auto group = item->data(0, GroupRole).toString();
        if (!group.isEmpty())
            expandedGroups[group] = item->isExpanded();
    }
    for (auto *item : items) {
        if (item->parent())
            item->parent()->takeChild(item->parent()->indexOfChild(item));
        else
            tree_->takeTopLevelItem(tree_->indexOfTopLevelItem(item));
    }
    tree_->clear();
    for (const auto &group : groups_) {
        auto *item = new NavigationOrderItem(tree_, {group.name});
        item->setData(0, GroupRole, group.id);
        item->setIcon(0, navigationObjectIcon("connectionGroup"));
        item->setExpanded(expandedGroups.value(group.id, true));
        groupItems[group.id] = item;
    }
    for (const auto &profile : profiles_) {
        auto *parent = groupItems.value(profile.groupId);
        auto *item = items.take(profile.id);
        quesail::CatalogNode node;
        node.name = profile.name;
        node.expandable = profile.driver != quesail::DatabaseKind::Ssh;
        if (item) {
            if (parent)
                parent->addChild(item);
            else
                tree_->addTopLevelItem(item);
            item->setText(0, profile.name);
            item->setData(0, CatalogRole, QVariant::fromValue(node));
        } else
            item = addCatalogItem(parent, profile.id, node);
        if (!node.expandable) item->setChildIndicatorPolicy(QTreeWidgetItem::DontShowIndicator);
        item->setIcon(0, quesail::ui::databaseIcon(profile.driver));
        item->setData(0, DatabaseArtworkRole, true);
    }
    qDeleteAll(items);
    if (!selectedId.isEmpty() &&
        std::any_of(profiles_.begin(), profiles_.end(),
                    [&](const auto &p) { return p.id == selectedId; }))
        tree_->setCurrentItem(selected);
    else if (!selectedGroupId.isEmpty())
        tree_->setCurrentItem(groupItems.value(selectedGroupId));
    cancelFolderNavigation();
    updateTreePresentation();
    scheduleCachedSearch();
    emit treeRebuilt();
}
void NavigationPane::clearConnectionCatalog(QTreeWidgetItem *item) {
    const auto id = item->data(0, ProfileRole).toString();
    if (cachedLocation_ && cachedLocation_->profileId == id)
        cachedLocation_.reset();
    if (countPrefetch_ && countPrefetch_->parent.data(ProfileRole).toString() == id)
        countPrefetch_->stop->store(true);
    const QSignalBlocker blocker(tree_);
    item->setExpanded(false);
    qDeleteAll(item->takeChildren());
    item->setData(0, LoadedRole, false);
    setNavigationAnnotations(item, {}, {});
    item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
    const QPersistentModelIndex index(tree_->indexFromItem(item));
    pendingLoads_.removeAll(index);
    refreshItems_.removeAll(index);
    if (pendingFolder_ && !pendingFolder_->parent.isValid())
        cancelFolderNavigation();
    item->setData(0, RequestRole, QUuid::createUuid().toString());
    for (auto it = openedDatabases_.begin(); it != openedDatabases_.end();)
        if (it->startsWith(id + QChar(0x1f)))
            it = openedDatabases_.erase(it);
        else
            ++it;
}
int NavigationPane::refreshConnectionStates(
    const QString &disconnectingProfile) {
    int opened = 0;
    for (const auto &p : profiles_) {
        const bool connected = connectionOpen(p.id);
        if (connected)
            ++opened;
        if (auto *item = connectionItem(p.id)) {
            if (!connected && item->data(0, ConnectedRole).toBool() &&
                item->data(0, LoadedRole).toBool() &&
                disconnectingProfile != p.id)
                clearConnectionCatalog(item);
            item->setData(0, ConnectedRole, connected);
            item->setData(0, MutedIconRole, !connected);
            auto font = item->font(0);
            font.setBold(connected);
            item->setFont(0, font);
            item->setToolTip(
                0, p.name + " · " + quesail::databaseKindName(p.driver) +
                       " · " + (connected ? "已打开" : "已关闭") + "\n" +
                       (p.driver == quesail::DatabaseKind::SQLite
                            ? p.database
                            : p.host + ":" + QString::number(p.port)) +
                       (!p.serverVersion.isEmpty() ? "\n" + p.serverVersion
                                                   : QString{}));
        }
    }
    return opened;
}
void NavigationPane::openConnection(QTreeWidgetItem *item) {
    if (!item ||
        item->data(0, CatalogRole).value<quesail::CatalogNode>().kind !=
            "connection")
        return;
    if (!item->data(0, CatalogRole).value<quesail::CatalogNode>().expandable) {
        emit sshRequested(item->data(0, ProfileRole).toString());
        return;
    }
    item->setExpanded(true);
    requestLoad(item);
}

bool NavigationPane::connectionOpen(const QString &id) const {
    return openedSsh_.contains(id) || service_.isConnected(id);
}

void NavigationPane::setSshConnected(const QString &id, bool connected) {
    if (connected) openedSsh_.insert(id);
    else openedSsh_.remove(id);
}

QTreeWidgetItem *
NavigationPane::addCatalogItem(QTreeWidgetItem *parent, const QString &id,
                               const quesail::CatalogNode &node) {
    auto *item = node.kind == "connection"
                     ? (parent ? new NavigationOrderItem(parent, {node.name})
                               : new NavigationOrderItem(tree_, {node.name}))
                     : (parent ? new QTreeWidgetItem({node.name})
                               : new QTreeWidgetItem(tree_, {node.name}));
    if (parent && node.kind != "connection")
        parent->insertChild(catalogInsertionRow(parent, node), item);
    if (node.kind != "connection")
        item->setFlags(item->flags() & ~Qt::ItemIsDragEnabled);
    item->setData(0, ProfileRole, id);
    item->setData(0, CatalogRole, QVariant::fromValue(node));
    item->setData(0, RequestRole, QUuid::createUuid().toString());
    if ((node.kind == "function" || node.kind == "procedure") &&
        !node.key.isEmpty())
        item->setText(0, quesail::catalogNodeLabel(node));
    if (node.kind == "column" && !node.detail.isEmpty())
        item->setText(0, node.name + ' ' + node.detail);
    item->setToolTip(0, node.detail);
    if (node.expandable)
        item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
    if (node.kind == "database" || node.kind == "schema")
        item->setData(0, MutedIconRole, true);
    if (node.kind == "column")
        return item;
    item->setIcon(0, navigationObjectIcon(node.kind, node.expandable));
    if (node.kind == "redisDatabase") {
        item->setData(0, LoadedRole, true);
        quesail::CatalogNode query;
        query.kind = "redisQuery";
        query.name = "查询";
        query.database = node.database;
        query.expandable = false;
        addCatalogItem(item, id, query);
    }
    if (node.kind == "querySnippets" || node.kind == "queryLibrary" || node.kind == "snippetGroup") {
        item->setData(0,LoadedRole,true);
        renderSnippetChildren(item,node.kind == "snippetGroup" ? node.key : QString{});
    }
    return item;
}
void NavigationPane::expandCatalog(QTreeWidgetItem *item, bool refresh,
                                   bool isolated) {
    if (!item || dialogOpen_)
        return;
    if (isConnectionGroup(item)) {
        if (refresh) {
            bool queued = false;
            for (int i = 0; i < item->childCount(); ++i) {
                const auto *connection = item->child(i);
                if (!connection->data(0, LoadedRole).toBool())
                    continue;
                queueCatalogRefresh(connection->data(0, ProfileRole).toString(), true);
                queued = true;
            }
            emit statusChanged(queued ? "已安排刷新分组中的对象" : "此分组没有已加载的对象");
        }
        return;
    }
    auto node = item->data(0, CatalogRole).value<quesail::CatalogNode>();
    if (node.kind == "querySnippets" || node.kind == "snippetGroup") {
        if (refresh)
            emit queryLibraryRefreshRequested();
        return;
    }
    if (node.kind == "queryLibrary" || node.kind == "querySnippet")
        return;
    if (node.kind == "tableGroup") {
        if (refresh)
            expandCatalog(item->parent(), true, isolated);
        return;
    }
    if (!node.expandable || (!refresh && item->data(0, LoadedRole).toBool()))
        return;
    if (service_.operationBusy() || service_.catalogBusy()) {
        if (catalogRequest_ != item->data(0, RequestRole).toString())
            emit statusChanged("正在处理其他请求，请稍后重试");
        return;
    }
    const auto id = item->data(0, ProfileRole).toString();
    auto it = std::find_if(profiles_.begin(), profiles_.end(),
                           [&](auto &p) { return p.id == id; });
    if (it == profiles_.end())
        return;
    const QPersistentModelIndex index(tree_->indexFromItem(item));
    setDialogOpen(true);
    const auto dialogClosed = qScopeGuard([this] { setDialogOpen(false); });
    if (!prompt_(*it) || !index.isValid()) {
        if (pendingFolder_ && pendingFolder_->parent == index)
            pendingFolder_.reset();
        if (cachedLocation_ && cachedLocation_->waiting == index) {
            cachedLocation_.reset();
            emit statusChanged("对象定位已取消");
        }
        return;
    }
    if (service_.catalog(*it, node, item->data(0, RequestRole).toString(),
                         isolated)) {
        catalogRequest_ = item->data(0, RequestRole).toString();
        emit catalogActivityChanged();
        emit statusChanged("正在读取数据库对象…");
    } else if (cachedLocation_ && cachedLocation_->waiting == index) {
        if (!pendingLoads_.contains(index))
            pendingLoads_ << index;
    } else if (!refresh && item->isExpanded()) {
        requestLoad(item);
    }
}
QString NavigationPane::tableSettingsKey(const QString &id,
                                         const quesail::CatalogNode &n) {
    return id + QChar(0x1f) + n.database + QChar(0x1f) + n.schema;
}
QString NavigationPane::databaseKey(QTreeWidgetItem *item) const {
    return tableSettingsKey(
        item->data(0, ProfileRole).toString(),
        item->data(0, CatalogRole).value<quesail::CatalogNode>());
}
void NavigationPane::openDatabase(QTreeWidgetItem *item) {
    if (!item)
        return;
    auto n = item->data(0, CatalogRole).value<quesail::CatalogNode>();
    if (n.kind != "database" && n.kind != "schema")
        return;
    item->setExpanded(true);
    requestLoad(item);
}
void NavigationPane::clearNamespace(QTreeWidgetItem *item) {
    const auto n = item->data(0, CatalogRole).value<quesail::CatalogNode>();
    const auto key = databaseKey(item);
    for (auto it = openedDatabases_.begin(); it != openedDatabases_.end();)
        if (*it == key ||
            (n.kind == "database" &&
             it->startsWith(item->data(0, ProfileRole).toString() +
                            QChar(0x1f) + n.database + QChar(0x1f))))
            it = openedDatabases_.erase(it);
        else
            ++it;
    item->setExpanded(false);
    qDeleteAll(item->takeChildren());
    item->setData(0, LoadedRole, false);
    item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
    item->setData(0, MutedIconRole, true);
    auto font = item->font(0);
    font.setBold(false);
    item->setFont(0, font);
    item->setToolTip(0, "已关闭");
    updateTreePresentation();
}

namespace {
bool same(const quesail::CatalogNode &a, const quesail::CatalogNode &b) {
    return a.kind == b.kind && a.database == b.database &&
           a.schema == b.schema && a.object == b.object && a.key == b.key;
}
auto childIdentity(const quesail::CatalogNode &node) {
    return std::make_tuple(node.kind, node.database, node.schema, node.object,
                           node.key, node.name);
}
} // namespace
void NavigationPane::reconcileCatalogChildren(
    QTreeWidgetItem *parent, const QVector<quesail::CatalogNode> &nodes,
    bool truncated) {

    auto children = nodes;
    const auto parentNode = parent->data(0,CatalogRole).value<quesail::CatalogNode>();
    const auto parentProfile = parent->data(0,ProfileRole).toString();
    const auto profile = std::find_if(profiles_.cbegin(),profiles_.cend(),[&](const auto &p){return p.id == parentProfile;});
    if ((parentNode.kind == "database" || parentNode.kind == "schema") && profile != profiles_.cend()) {
        const bool canUseSnippets = parentNode.kind == "database" && quesail::isMySqlFamily(profile->driver);
        quesail::CatalogNode root;
        root.kind = canUseSnippets ? "querySnippets" : "queryLibrary";
        root.name = "查询库";
        root.database = parentNode.database;
        root.schema = parentNode.schema;
        root.expandable = canUseSnippets;
        children.append(root);
    }
    using Identity = decltype(childIdentity(quesail::CatalogNode{}));
    std::multimap<Identity, QTreeWidgetItem *> current;
    for (int i = parent->childCount() - 1; i >= 0; --i) {
        auto *child = parent->child(i);
        const auto data = child->data(0, CatalogRole);
        if (data.isValid())
            current.emplace(childIdentity(data.value<quesail::CatalogNode>()),
                            child);
        else
            delete child;
    }
    const auto id = parent->data(0, ProfileRole).toString();
    for (const auto &node : children) {
        const auto entry = current.find(childIdentity(node));
        if (entry == current.end()) {
            addCatalogItem(parent, id, node);
            continue;
        }
        auto *child = entry->second;
        const auto previous =
            child->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (previous.comment != node.comment || previous.detail != node.detail ||
            previous.tableProperties != node.tableProperties)
            child->setData(0, CatalogRole, QVariant::fromValue(node));
        if (previous.detail != node.detail) {
            child->setToolTip(0, node.detail);
            if (node.kind == "column")
                child->setText(0, node.name + (node.detail.isEmpty()
                                                   ? QString{}
                                                   : ' ' + node.detail));
            else if ((node.kind == "function" || node.kind == "procedure") &&
                     !node.key.isEmpty())
                child->setText(0, quesail::catalogNodeLabel(node));
        }
        current.erase(entry);
    }
    if (truncated)
        return;
    for (const auto &entry : current) {
        auto *child = entry.second;
        std::function<void(QTreeWidgetItem *)> forget =
            [&](QTreeWidgetItem *item) {
                const auto node =
                    item->data(0, CatalogRole).value<quesail::CatalogNode>();
                if (node.kind == "database" || node.kind == "schema")
                    openedDatabases_.remove(databaseKey(item));
                for (int i = 0; i < item->childCount(); ++i)
                    forget(item->child(i));
            };
        forget(child);
        delete child;
    }
}

void NavigationPane::queueRefresh(const QString &profileId) {
    queueCatalogRefresh(profileId, false);
}

void NavigationPane::queueCatalogRefresh(const QString &profileId, bool includeSqliteRoot) {
    const auto profile =
        std::find_if(profiles_.cbegin(), profiles_.cend(),
                     [&](const auto &p) { return p.id == profileId; });
    if (profile == profiles_.cend())
        return;
    const bool schemaList =
        quesail::usesNativePostgres(profile->driver) ||
        profile->driver == quesail::DatabaseKind::SQLServer ||
        quesail::isMongoFamily(profile->driver);
    const QStringList folders{
        "tables",  "views", "materializedViews", "functions", "procedures", "columns",
        "indexes", "foreignKeys", "checks", "constraints", "triggers", "parameters", "packages", "package", "mongoCollection", "tablespaces",
        "vectorDatabases", "vectorDatabase", "vectorCollections", "vectorCollection", "vectorFields", "vectorIndexes", "vectorPartitions",
        "vectorAliases", "vectorTenants", "vectorPropertyIndexes", "consulKeys", "consulPrefix", "consulAcl", "consulTokens", "consulRoles", "consulPolicies", "nacosNamespaces", "nacosNamespace",
        "rabbitVhosts", "rabbitVhost", "rabbitQueues", "rabbitExchanges", "etcdKeys", "etcdDirectory", "kafkaTopics", "kafkaTopic", "kafkaGroups", "pulsarTenants", "pulsarTenant", "pulsarNamespace", "pulsarTopics", "pulsarTopic", "pulsarPartitions", "pulsarSubscriptions", "rocketTopics", "rocketTopic", "rocketGroups", "rocketOffsets", "zooNode", "tdStables", "tdChildren", "cnosStreams", "cnosStream", "hivePartitions", "impalaPartitions", "iotdbDevices", "iotdbDevice", "iotdbMeasurements", "iotdbTableDevices", "neoLabels", "neoTypes", "neoIndexes", "neoConstraints", "nebulaSpace", "nebulaTags", "nebulaEdges"};
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        auto *item = *it;
        if (item->data(0, ProfileRole).toString() != profileId ||
            !item->data(0, LoadedRole).toBool())
            continue;
        const auto node =
            item->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (!folders.contains(node.kind) &&
            !(node.kind == "connection" &&
              (includeSqliteRoot || profile->driver != quesail::DatabaseKind::SQLite)) &&
            !(node.kind == "database" && schemaList))
            continue;
        const QPersistentModelIndex index(tree_->indexFromItem(item));
        if (!refreshItems_.contains(index))
            refreshItems_ << index;
    }
    scheduleRefresh();
}

void NavigationPane::requestLoad(QTreeWidgetItem *item) {
    if (!item || !item->data(0, CatalogRole).isValid() ||
        !item->data(0, CatalogRole).value<quesail::CatalogNode>().expandable)
        return;
    if (item->data(0, LoadedRole).toBool()) {
        queueCountPrefetch(item);
        return;
    }
    const QPersistentModelIndex index(tree_->indexFromItem(item));
    if (!pendingLoads_.contains(index))
        pendingLoads_ << index;
    scheduleRefresh();
}

void NavigationPane::scheduleRefresh() {
    if (refreshScheduled_ || menuOpen_ || dialogOpen_ ||
        service_.operationBusy() || service_.catalogBusy() ||
        !refreshRequest_.isEmpty() ||
        (pendingLoads_.isEmpty() && refreshItems_.isEmpty() &&
         (countPrefetch_ || countParents_.isEmpty())))
        return;
    refreshScheduled_ = true;
    QTimer::singleShot(pendingLoads_.isEmpty() ? 50 : 0, this, [this] {
        refreshScheduled_ = false;
        refreshNextItem();
    });
}

void NavigationPane::refreshNextItem() {
    if (service_.operationBusy() || service_.catalogBusy() || menuOpen_ ||
        dialogOpen_ || !refreshRequest_.isEmpty())
        return;
    // Keep explicit expansions queued while the single catalog worker is busy.
    while (!pendingLoads_.isEmpty()) {
        const auto index = pendingLoads_.takeFirst();
        if (!index.isValid())
            continue;
        auto *item = tree_->itemFromIndex(index);
        if (!item->isExpanded())
            continue;
        const bool refreshForLocation = cachedLocation_ && cachedLocation_->waiting == index &&
                                        item->data(0, LoadedRole).toBool();
        expandCatalog(item, refreshForLocation);
        if (service_.operationBusy() || service_.catalogBusy())
            return;
    }
    while (!refreshItems_.isEmpty()) {
        const auto index = refreshItems_.takeFirst();
        if (!index.isValid())
            continue;
        auto *item = tree_->itemFromIndex(index);
        const auto id = item->data(0, ProfileRole).toString();
        const auto profile =
            std::find_if(profiles_.cbegin(), profiles_.cend(),
                         [&](const auto &p) { return p.id == id; });
        if (profile == profiles_.cend())
            continue;
        const auto request = item->data(0, RequestRole).toString();
        auto node = item->data(0, CatalogRole).value<quesail::CatalogNode>();
        auto connection = *profile;
        if (node.kind == "connection") {
            node.database.clear();
            if (quesail::isMySqlFamily(connection.driver))
                connection.database.clear();
            else if (connection.driver == quesail::DatabaseKind::PostgreSQL)
                connection.database = "postgres";
            else if (connection.driver == quesail::DatabaseKind::SQLServer)
                connection.database = "master";
        }
        if (service_.catalog(connection, node, request, true)) {
            refreshRequest_ = request;
            catalogRequest_ = request;
            emit catalogActivityChanged();
            return;
        }
        refreshItems_.prepend(index);
        return;
    }
    prefetchNextCounts();
}

bool NavigationPane::prefetchCountsEnabled() const {
    return objectNavigation_.showCounts && objectNavigation_.prefetchCounts;
}

void NavigationPane::queueCountPrefetch(QTreeWidgetItem *parent) {
    if (!prefetchCountsEnabled() || !expandedCatalogPath(parent) ||
        !parent->data(0, LoadedRole).toBool())
        return;
    const auto index = indexFor(parent);
    if (countParents_.contains(index) ||
        (countPrefetch_ && countPrefetch_->parent == index && !countPrefetch_->stop->load()))
        return;
    for (int i = 0; i < parent->childCount(); ++i) {
        const auto *child = parent->child(i);
        if (!child->isHidden() && !child->isExpanded() && !child->data(0, LoadedRole).toBool() &&
            isCountableCatalogFolder(child->data(0, CatalogRole).value<quesail::CatalogNode>().kind)) {
            countParents_ << index;
            scheduleRefresh();
            return;
        }
    }
}

void NavigationPane::prefetchNextCounts() {
    if (!prefetchCountsEnabled() || countPrefetch_)
        return;
    while (!countParents_.isEmpty()) {
        const auto parentIndex = countParents_.takeFirst();
        auto *parent = itemFor(parentIndex);
        if (!expandedCatalogPath(parent) || !parent->data(0, LoadedRole).toBool())
            continue;
        const auto id = parentIndex.data(ProfileRole).toString();
        const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
            [&](const auto &value) { return value.id == id; });
        if (profile == profiles_.cend())
            continue;

        QVector<QPersistentModelIndex> targets;
        QVector<quesail::CatalogNode> folders;
        for (int i = 0; i < parent->childCount(); ++i) {
            auto *child = parent->child(i);
            const auto node = child->data(0, CatalogRole).value<quesail::CatalogNode>();
            if (child->isHidden() || child->isExpanded() || child->data(0, LoadedRole).toBool() ||
                !isCountableCatalogFolder(node.kind))
                continue;
            folders << node;
            targets << indexFor(child);
        }
        if (targets.isEmpty())
            continue;
        auto request = QUuid::createUuid().toString();
        auto stop = quesail::cancellation();
        if (service_.catalogCounts(*profile, folders, objectNavigation_.showSystemObjects, request, stop)) {
            countPrefetch_ = CountPrefetch{parentIndex, std::move(targets), std::move(request), std::move(stop)};
            return;
        }
    }
}

void NavigationPane::applyPrefetchedCounts(const QString &request,
                                           const QVector<quesail::CatalogChildCount> &counts) {
    if (!countPrefetch_ || countPrefetch_->request != request)
        return;
    const auto completed = std::move(*countPrefetch_);
    countPrefetch_.reset();
    const auto next = qScopeGuard([this] { scheduleRefresh(); });
    auto *parent = itemFor(completed.parent);
    if (!prefetchCountsEnabled() || !expandedCatalogPath(parent))
        return;
    if (completed.stop->load()) {
        queueCountPrefetch(parent);
        return;
    }

    bool changed = false;
    for (int i = 0; i < counts.size() && i < completed.folders.size(); ++i) {
        auto *folder = itemFor(completed.folders.at(i));
        const auto &count = counts.at(i);
        if (count.count < 0 || !folder || folder->parent() != parent ||
            folder->data(0, LoadedRole).toBool())
            continue;
        folder->setData(0, PrefetchedCountRole, catalogCountText(count.count, count.truncated));
        changed = true;
    }
    if (changed)
        updateTreePresentation();
}

void NavigationPane::invalidatePrefetchedCounts(const QString &profileId) {
    if (countPrefetch_ && (profileId.isEmpty() ||
        countPrefetch_->parent.data(ProfileRole).toString() == profileId))
        countPrefetch_->stop->store(true);
    bool changed = false;
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        auto *item = *it;
        if ((!profileId.isEmpty() && item->data(0, ProfileRole).toString() != profileId) ||
            !item->data(0, PrefetchedCountRole).isValid())
            continue;
        item->setData(0, PrefetchedCountRole, QVariant{});
        queueCountPrefetch(item->parent());
        changed = true;
    }
    if (changed)
        updateTreePresentation();
}
QTreeWidgetItem *
NavigationPane::catalogItem(const QString &id,
                            const quesail::CatalogNode &node) const {
    for (QTreeWidgetItemIterator it(tree_); *it; ++it)
        if ((*it)->data(0, ProfileRole).toString() == id &&
            same((*it)->data(0, CatalogRole).value<quesail::CatalogNode>(),
                 node))
            return *it;
    return nullptr;
}
void NavigationPane::renderTableFolder(
    QTreeWidgetItem *folder, const QVector<quesail::CatalogNode> &nodes,
    bool truncated) {
    const auto node =
        folder->data(0, CatalogRole).value<quesail::CatalogNode>();
    const auto settings = tableSettings_.value(databaseKey(folder)).toObject();
    const auto members = settings["members"].toObject();
    QVector<quesail::CatalogNode> top;
    QHash<QString, QVector<quesail::CatalogNode>> groups;
    for (auto value : settings["groups"].toArray()) {
        auto group = node;
        group.kind = "tableGroup";
        group.name = value.toString();
        group.object.clear();
        groups.insert(group.name, {});
        top << group;
    }
    for (const auto &table : nodes) {
        auto group = groups.find(members[table.object].toString());
        if (group == groups.end())
            top << table;
        else
            group.value() << table;
    }
    reconcileCatalogChildren(folder, top, truncated);
    for (int i = 0; i < folder->childCount(); ++i) {
        auto *item = folder->child(i);
        const auto group =
            item->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (group.kind != "tableGroup" || !groups.contains(group.name))
            continue;
        item->setData(0, LoadedRole, true);
        item->setData(0, CatalogTruncatedRole, truncated);
        reconcileCatalogChildren(item, groups.value(group.name), truncated);
    }
}
void NavigationPane::manageTableGroup(const QString &id,
                                      const quesail::CatalogNode &node,
                                      TableGroupAction action, QString name) {
    if (service_.busy() || dialogOpen_)
        return;
    const bool renaming = action == TableGroupAction::Rename;
    const bool naming = action == TableGroupAction::Create || renaming;
    if (naming) {
        name = askName(renaming ? "重命名表组" : "新建表组", "组名",
                       renaming ? node.name : QString{});
        if (name.isEmpty())
            return;
        if (name.size() > 64) {
            quesail::ui::MessageDialog::information(this, "名称过长", "组名最多 64 个字符。");
            return;
        }
    }

    const auto key = tableSettingsKey(id, node);
    auto settings = tableSettings_.value(key).toObject();
    auto names = settings["groups"].toArray();
    auto members = settings["members"].toObject();
    if (naming && names.contains(name) && !(renaming && name == node.name)) {
        quesail::ui::MessageDialog::information(this, "名称重复", "该表组已存在。");
        return;
    }

    switch (action) {
    case TableGroupAction::Create:
        names.append(name);
        if (node.kind == "table")
            members[node.object] = name;
        break;
    case TableGroupAction::Assign:
        members[node.object] = name;
        break;
    case TableGroupAction::Remove:
        members.remove(node.object);
        break;
    case TableGroupAction::Rename:
    case TableGroupAction::Delete:
        for (qsizetype i = 0; i < names.size(); ++i) {
            if (names.at(i).toString() != node.name)
                continue;
            if (renaming)
                names.replace(i, name);
            else
                names.removeAt(i);
            break;
        }
        for (auto member = members.begin(); member != members.end();) {
            if (member.value().toString() != node.name) {
                ++member;
            } else if (renaming) {
                member.value() = name;
                ++member;
            } else {
                member = members.erase(member);
            }
        }
        break;
    }

    settings["groups"] = names;
    settings["members"] = members;
    auto updated = tableSettings_;
    updated[key] = settings;
    if (!saveTableSettings_(updated))
        return;
    tableSettings_ = std::move(updated);
    regroupTables(id, node);
}

void NavigationPane::updateTableSettingsForObjectChange(
    const QString &id, const quesail::CatalogNode &node,
    const QString &newName) {
    const auto key = tableSettingsKey(id, node);
    auto settings = tableSettings_.value(key).toObject();
    for (const auto &field : {"members", "profiles"}) {
        auto entries = settings[field].toObject();
        const auto previous = entries.take(node.object);
        if (!newName.isEmpty() && !previous.isUndefined())
            entries[newName] = previous;
        settings[field] = entries;
    }
    tableSettings_[key] = settings;
    saveTableSettings_(tableSettings_);
}

void NavigationPane::removeTableSettings(const QString& id, const QVector<quesail::CatalogNode>& nodes) {
    auto updated = tableSettings_;
    for (const auto& node : nodes) {
        if (node.kind!="table") continue;
        const auto key=tableSettingsKey(id,node);
        if (!updated.contains(key)) continue;
        auto settings=updated.value(key).toObject();
        for (const auto* field : {"members","profiles"}) {
            auto entries=settings.value(field).toObject();
            if (entries.contains(node.object)) {
                entries.remove(node.object);
                settings[field]=entries;
            }
        }
        updated[key]=settings;
    }
    if (updated!=tableSettings_ && saveTableSettings_(updated)) tableSettings_=std::move(updated);
}

void NavigationPane::regroupTables(const QString &id,
                                   const quesail::CatalogNode &node) {
    for (QTreeWidgetItemIterator i(tree_); *i; ++i) {
        auto n = (*i)->data(0, CatalogRole).value<quesail::CatalogNode>();
        if ((*i)->data(0, ProfileRole).toString() != id || n.kind != "tables" ||
            n.database != node.database || n.schema != node.schema ||
            !(*i)->data(0, LoadedRole).toBool())
            continue;
        auto *folder = *i;
        QVector<quesail::CatalogNode> nodes;
        std::function<void(QTreeWidgetItem *)> collect =
            [&](QTreeWidgetItem *p) {
                for (int j = 0; j < p->childCount(); ++j) {
                    auto *child = p->child(j);
                    auto n = child->data(0, CatalogRole)
                                 .value<quesail::CatalogNode>();
                    if (n.kind == "table")
                        nodes << n;
                    else if (n.kind == "tableGroup")
                        collect(child);
                }
            };
        collect(folder);
        qDeleteAll(folder->takeChildren());
        renderTableFolder(folder, nodes, folder->data(0, CatalogTruncatedRole).toBool());
        updateTreePresentation();
        tree_->setCurrentItem(folder);
        return;
    }
}
void NavigationPane::applyCatalogResult(const QString &request,
                                        const quesail::CatalogResult &result) {
    // Menu handlers can keep item pointers across the nested menu event loop.
    // Apply completed navigation reads after those handlers have returned.
    if (menuOpen_) {
        deferredResults_.push_back({request, result});
        return;
    }
    const quesail::OperationTimer timing(quesail::TimedOperation::ApplyCatalog);
    const bool background = request == refreshRequest_;
    if (background)
        refreshRequest_.clear();
    emit catalogActivityChanged();
    if (catalogRequest_ == request)
        catalogRequest_.clear();
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        auto *item = *it;
        if (item->data(0, RequestRole).toString() != request)
            continue;
        const bool locating = cachedLocation_ && cachedLocation_->waiting == tree_->indexFromItem(item);
        item->setData(0, PrefetchedCountRole, QVariant{});
        QString requestedFolder;
        if (pendingFolder_ &&
            pendingFolder_->parent == tree_->indexFromItem(item)) {
            requestedFolder = std::move(pendingFolder_->kind);
            pendingFolder_.reset();
        }
        emit serverInfoReceived(item->data(0, ProfileRole).toString(),
                                result.serverVersion, result.detectedVersion);
        if (!result.error.isEmpty() || result.cancelled) {
            if (background) {
                item->setToolTip(0, result.cancelled ? "自动刷新已停止"
                                                     : result.error);
                break;
            }
            reconcileCatalogChildren(item, {}, false);
            item->setData(0, LoadedRole, false);
            item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
            auto *note = new QTreeWidgetItem(
                {result.cancelled ? "已停止，右键刷新重试" : "加载失败，右键刷新重试"});
            item->insertChild(catalogInsertionRow(item), note);
            note->setToolTip(0, result.error);
            if (locating)
                cachedLocation_.reset();
            emit statusChanged(result.cancelled ? "对象加载已停止"
                                                : "对象加载失败");
            updateTreePresentation();
            if (!result.cancelled)
                emit errorOccurred("对象加载失败", result.error);
            return;
        }
        item->setData(0, LoadedRole, true);
        item->setData(0, CatalogTruncatedRole, result.truncated);
        auto loadedNode =
            item->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (loadedNode.kind == "database" || loadedNode.kind == "schema") {
            openedDatabases_.insert(databaseKey(item));
            auto font = item->font(0);
            font.setBold(true);
            item->setFont(0, font);
            item->setToolTip(0, "已打开");
            item->setData(0, MutedIconRole, false);
        }
        const auto profileId = item->data(0, ProfileRole).toString();
        if (loadedNode.kind == "tables")
            renderTableFolder(item, result.nodes, result.truncated);
        else
            reconcileCatalogChildren(item, result.nodes, result.truncated);
        if (result.truncated) {
            auto *more =
                new QTreeWidgetItem({"已达到对象读取上限，列表可能不完整"});
            item->insertChild(catalogInsertionRow(item), more);
            more->setFlags(Qt::ItemIsEnabled);
        }
        item->setChildIndicatorPolicy(
            QTreeWidgetItem::DontShowIndicatorWhenChildless);
        if (!background)
            emit statusChanged(
                QString("已加载 %1 个对象").arg(result.nodes.size()));
        updateTreePresentation();
        queueCountPrefetch(item);
        emit catalogLoaded(profileId, loadedNode, result);
        if (locating && cachedLocation_)
            advanceCachedLocation();
        if (!requestedFolder.isEmpty() && item->isExpanded() &&
            !item->isHidden() && !openNavigationFolder(item, requestedFolder))
            emit statusChanged(
                "当前目录下没有对应的对象分类，请检查所选数据库或 Schema");
        break;
    }
}
void NavigationPane::navigateFolder(const QString &kind) {
    cachedLocation_.reset();
    pendingFolder_.reset();
    auto *item = tree_->currentItem();
    while (item) {
        auto n = item->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (n.kind == kind) {
            tree_->scrollToItem(item);
            item->setExpanded(true);
            emit objectsRequested(item);
            return;
        }
        if (n.kind == "database" || n.kind == "schema")
            break;
        item = item->parent();
    }
    if (!item) {
        emit statusChanged("请先选择数据库或 schema");
        return;
    }
    if (openNavigationFolder(item, kind))
        return;
    if (item->data(0, LoadedRole).toBool()) {
        item->setExpanded(true);
        emit statusChanged(
            "当前目录下没有对应的对象分类，请检查所选数据库或 Schema");
        return;
    }
    pendingFolder_ = FolderNavigation{tree_->indexFromItem(item), kind};
    item->setExpanded(true);
    requestLoad(item);
    emit statusChanged("正在等待对象目录加载…");
}

bool NavigationPane::openNavigationFolder(QTreeWidgetItem *parent,
                                          const QString &kind) {
    for (int i = 0; i < parent->childCount(); ++i) {
        auto *child = parent->child(i);
        if (child->data(0, CatalogRole).value<quesail::CatalogNode>().kind !=
            kind)
            continue;
        tree_->setCurrentItem(child);
        tree_->scrollToItem(child);
        emit objectsRequested(child);
        return true;
    }
    return false;
}

void NavigationPane::setObjectNavigationSettings(const ObjectNavigationSettings &settings) {
    const auto visibilityChanged = settings.showSystemObjects != objectNavigation_.showSystemObjects ||
                                   settings.showColumns != objectNavigation_.showColumns;
    const bool recount = visibilityChanged || settings.showCounts != objectNavigation_.showCounts ||
                         settings.prefetchCounts != objectNavigation_.prefetchCounts;
    objectNavigation_ = settings;
    if (recount) {
        countParents_.clear();
        invalidatePrefetchedCounts();
    }
    updateTreePresentation();
    if (recount && prefetchCountsEnabled())
        for (QTreeWidgetItemIterator it(tree_); *it; ++it)
            queueCountPrefetch(*it);
    if (!visibilityChanged)
        return;
    auto *current = tree_->currentItem();
    auto *visible = current;
    for (auto *ancestor = current; ancestor; ancestor = ancestor->parent())
        if (ancestor->isHidden())
            visible = ancestor->parent();
    if (visible != current)
        tree_->setCurrentItem(visible);
    scheduleCachedSearch();
}

void NavigationPane::updateTreePresentation() {
    const QSignalBlocker block(tree_);
    QHash<QString, quesail::DatabaseKind> drivers;
    if (!objectNavigation_.showSystemObjects)
        for (const auto &profile : profiles_)
            drivers.insert(profile.id, profile.driver);

    const auto allowed = [&](QTreeWidgetItem *item, const quesail::CatalogNode &node) {
        if (!objectNavigation_.showColumns && (node.kind == "columns" || node.kind == "column"))
            return false;
        const auto driver = drivers.constFind(item->data(0, ProfileRole).toString());
        return driver == drivers.cend() || node.kind == "connection" ||
               !quesail::isSystemCatalogNode(driver.value(), node);
    };
    std::function<void(QTreeWidgetItem *)> update =
        [&](QTreeWidgetItem *item) {
            const auto data = item->data(0, CatalogRole);
            const auto node = data.value<quesail::CatalogNode>();
            const bool visible = !data.isValid() || allowed(item, node);
            item->setHidden(!visible);
            if (!visible)
                return;
            const bool connectionGroup = item->data(0, GroupRole).isValid();
            const bool countChildren = objectNavigation_.showCounts && node.kind != "redisDatabase" &&
                (connectionGroup || (node.kind != "connection" && item->data(0, LoadedRole).toBool()));
            bool showChildCount = countChildren && (connectionGroup || isCatalogObjectCollection(node.kind));
            int count = 0;
            for (int i = 0; i < item->childCount(); ++i) {
                auto *child = item->child(i);
                update(child);
                if (!countChildren)
                    continue;
                const auto childData = child->data(0, CatalogRole);
                if (!childData.isValid())
                    continue;
                const auto entry = childData.value<quesail::CatalogNode>();
                if (node.kind == "tables" && entry.kind == "tableGroup") {
                    if (!allowed(child, entry))
                        continue;
                    for (int j = 0; j < child->childCount(); ++j) {
                        auto *table = child->child(j);
                        const auto tableNode = table->data(0, CatalogRole).value<quesail::CatalogNode>();
                        if (tableNode.kind == "table" && allowed(table, tableNode))
                            ++count;
                    }
                } else if (connectionGroup ? entry.kind == "connection" : isNavigationObject(entry.kind)) {
                    showChildCount = true;
                    if (allowed(child, entry))
                        ++count;
                }
            }
            QString countText;
            if (objectNavigation_.showCounts && node.kind == "redisDatabase") {
                const auto keys = node.tableProperties.value("REDIS_KEY_COUNT").toLongLong();
                if (keys > 0)
                    countText = QString::number(keys);
            }
            if (showChildCount)
                countText = catalogCountText(count, item->data(0, CatalogTruncatedRole).toBool());
            else if (prefetchCountsEnabled() && !item->data(0, LoadedRole).toBool())
                countText = item->data(0, PrefetchedCountRole).toString();
            QString comment;
            if (objectNavigation_.showComments && data.isValid()) {
                comment = node.comment.simplified();
                if (comment.isEmpty())
                    comment = node.tableProperties.value("TABLE_COMMENT").toString().simplified();
                if (comment.size() > 240)
                    comment = comment.left(240) + "…";
            }
            setNavigationAnnotations(item, countText, comment);
        };
    for (int i = 0; i < tree_->topLevelItemCount(); ++i)
        update(tree_->topLevelItem(i));
}

namespace {
QVector<quesail::CatalogNode> cachedObjectPath(const quesail::ConnectionProfile &profile,
                                             const quesail::CachedObjectName &match,
                                             const QJsonObject &tableSettings) {
    using quesail::DatabaseKind;
    const auto driver = profile.driver;
    const bool sparkCatalog = quesail::usesSparkObjectDialect(driver) &&
        (driver==DatabaseKind::SparkSql || !match.database.isEmpty());
    const bool schemaAtRoot = driver!=DatabaseKind::Kylin && !sparkCatalog && (quesail::usesSchemaAtConnection(driver) ||
                              quesail::isManualJdbc(driver) || driver == DatabaseKind::DuckDb ||
                              driver == DatabaseKind::IvorySql) && !quesail::hasGaussDatabaseNode(driver) &&
                              driver!=DatabaseKind::Snowflake && driver!=DatabaseKind::DatabricksSql;
    const bool hasDatabase = !schemaAtRoot && driver != DatabaseKind::Access;
    const bool hasSchema = schemaAtRoot || driver==DatabaseKind::KwDb || driver==DatabaseKind::Kylin || sparkCatalog || quesail::usesNativePostgres(driver) ||
                           quesail::isTrinoFamily(driver) || driver == DatabaseKind::SQLServer ||
                           quesail::hasGaussDatabaseNode(driver) || usesPostgresDatabaseCatalogJdbc(driver) ||
                           driver==DatabaseKind::Snowflake || driver==DatabaseKind::DatabricksSql;
    quesail::CatalogNode scope;
    if (sparkCatalog && driver==DatabaseKind::Kyuubi) scope.tableProperties["kyuubiSparkCatalog"]=true;
    if (driver == DatabaseKind::SQLite) {
        scope.database = scope.schema = "main";
    } else if (driver == DatabaseKind::DuckDb) {
        scope.database = profile.database;
    } else if (hasDatabase) {
        scope.database = match.kind == "database" ? match.name : match.database;
        if (scope.database.isEmpty())
            scope.database = profile.database;
    }
    if (hasSchema)
        scope.schema = match.kind == "schema" ? match.name : match.schema;
    QVector<quesail::CatalogNode> path;
    auto add = [&](const QString &kind, const QString &name, bool folder) {
        auto node = scope;
        node.kind = kind;
        node.name = name;
        node.expandable = folder;
        path.push_back(std::move(node));
    };
    if (hasDatabase && !scope.database.isEmpty())
        add(quesail::isRedisFamily(driver) ? "redisDatabase" : "database", scope.database, true);
    if (match.kind == "database")
        return path;
    if (hasSchema && (!scope.schema.isEmpty() || quesail::isSpanner(driver)))
        add("schema", scope.schema.isEmpty() ? QString("默认 Schema") : scope.schema, true);
    if (match.kind == "schema")
        return path;

    static const QHash<QString, QPair<QString, QString>> folders {
        {"table", {"tables", "表"}}, {"view", {"views", "视图"}},
        {"materializedView", {"materializedViews", "物化视图"}},
        {"function", {"functions", "函数"}}, {"procedure", {"procedures", "存储过程"}},
        {"index", {"indexes", "索引"}}, {"trigger", {"triggers", "触发器"}},
        {"package", {"packages", "包"}},
        {"sequence", {"sequences", "序列"}}, {"column", {"columns", "字段"}},
        {"event", {"events", "事件"}}, {"type", {"types", "类型"}},
        {"synonym", {"synonyms", "同义词"}}, {"statistic", {"statistics", "统计信息"}}
    };
    auto addFolder = [&](const QString &kind) {
        const auto folder = folders.constFind(kind);
        if (folder != folders.cend())
            add(folder->first, folder->second, true);
    };
    auto addTableGroup = [&](const QString &kind, const QString &name) {
        if (kind != "table")
            return;
        const auto settings = tableSettings.value(NavigationPane::tableSettingsKey(profile.id, scope)).toObject();
        const auto group = settings["members"].toObject().value(name).toString();
        if (!group.isEmpty() && settings["groups"].toArray().contains(group))
            add("tableGroup", group, true);
    };
    if (!match.parent.isEmpty()) {
        const auto parentKind = match.parentKind.isEmpty() ? QString("table") : match.parentKind;
        addFolder(parentKind);
        addTableGroup(parentKind, match.parent);
        add(parentKind, match.parent, false);
    }
    addFolder(match.kind);
    addTableGroup(match.kind, match.name);
    add(driver == DatabaseKind::SQLite && match.kind == "function" ? QString("builtin") : match.kind,
        match.name, match.kind=="package");
    path.last().key = match.fingerprint;
    return path;
}

QTreeWidgetItem *cachedPathChild(QTreeWidgetItem *parent, const quesail::CatalogNode &target) {
    QTreeWidgetItem *candidate = nullptr;
    bool ambiguous = false;
    for (int i = 0; i < parent->childCount(); ++i) {
        auto *child = parent->child(i);
        const auto data = child->data(0, CatalogRole);
        if (!data.isValid() || child->isHidden())
            continue;
        const auto node = data.value<quesail::CatalogNode>();
        if (node.kind != target.kind)
            continue;
        if (node.kind == "database" || node.kind == "redisDatabase") {
            if (node.database == target.database)
                return child;
        } else if (target.expandable && target.kind != "tableGroup" &&
                   target.kind != "schema" && target.kind != "package") {
            return child;
        } else if (node.name == target.name ||
                   (quesail::isRoutineObject(node.kind) && node.object == target.name)) {
            if (target.key.isEmpty())
                return child;
            auto identity = node.key;
            auto kind = node.kind;
            if (kind == "builtin") {
                kind = "function";
                identity = node.name + ':' + (node.tableProperties.contains("argumentCount") ? node.tableProperties.value("argumentCount").toString() : node.detail.mid(QString("args=").size()).section(" · ",0,0));
            }
            if (!identity.isEmpty() &&
                quesail::metadataObjectFingerprint(kind, node.schema, identity) == target.key)
                return child;
            ambiguous |= candidate != nullptr;
            candidate = child;
        }
    }
    return ambiguous ? nullptr : candidate;
}
}

void NavigationPane::updateLocateAvailability() {
    const auto *item = cachedTree_->currentItem();
    locate_->setEnabled(cachedResults_->isVisible() && item && item->isSelected() &&
                        item->data(0, ProfileRole).isValid());
}

void NavigationPane::locateCachedItem(QTreeWidgetItem *item) {
    if (!item)
        return;
    const auto id = item->data(0, ProfileRole).toString();
    if (id.isEmpty() || !connectionItem(id))
        return;
    QVector<quesail::CatalogNode> path;
    for (auto *part = item; part && part->data(0, ProfileRole).toString() == id; part = part->parent()) {
        const auto node = part->data(0, CatalogRole).value<quesail::CatalogNode>();
        if (node.kind != "connection")
            path.prepend(node);
    }
    search_->clear();
    cancelFolderNavigation();
    cachedLocation_ = CachedLocation{id, std::move(path), {}, {}};
    advanceCachedLocation();
    focusTree();
}

void NavigationPane::advanceCachedLocation() {
    if (!cachedLocation_)
        return;
    auto *item = connectionItem(cachedLocation_->profileId);
    if (!item) {
        cachedLocation_.reset();
        emit statusChanged("找不到缓存对象所属的连接");
        return;
    }
    for (auto *parent = item->parent(); parent; parent = parent->parent())
        parent->setExpanded(true);

    for (const auto &step : cachedLocation_->path) {
        const auto loaded = item->data(0, LoadedRole).toBool();
        auto *child = loaded ? cachedPathChild(item, step) : nullptr;
        const auto index = indexFor(item);
        if (!child && item->data(0, CatalogRole).value<quesail::CatalogNode>().expandable &&
            !cachedLocation_->checked.contains(index) &&
            (!loaded || !item->data(0, CatalogTruncatedRole).toBool())) {
            cachedLocation_->waiting = index;
            cachedLocation_->checked.insert(index);
            item->setExpanded(true);
            if (!pendingLoads_.contains(index))
                pendingLoads_ << index;
            scheduleRefresh();
            emit statusChanged("正在打开对象所在的目录…");
            return;
        }
        if (!child) {
            const auto message = item->data(0, CatalogTruncatedRole).toBool()
                ? QString("目录达到读取上限，未找到 %1").arg(step.name)
                : QString("当前目录中找不到缓存节点 %1").arg(step.name);
            cachedLocation_.reset();
            selectItem(item, true);
            emit statusChanged(message);
            return;
        }
        item->setExpanded(true);
        item = child;
    }
    const auto name = item->text(0);
    cachedLocation_.reset();
    selectItem(item);
    tree_->scrollToItem(item, QAbstractItemView::PositionAtCenter);
    emit statusChanged(QString("已定位到 %1").arg(name));
}

void NavigationPane::scheduleCachedSearch() {
    ++cachedSearchRevision_;
    cachedTree_->clear();
    const auto term = search_->text().trimmed();
    tree_->setVisible(term.isEmpty());
    cachedResults_->setVisible(!term.isEmpty());
    updateLocateAvailability();
    cachedSearchDelay_.stop();
    if (term.isEmpty())
        return;
    if (term.size() > 512) {
        cachedResultsTitle_->setText("搜索关键词最多 512 个字符");
        return;
    }
    cachedResultsTitle_->setText("正在搜索元数据缓存…");
    cachedSearchDelay_.start();
}

void NavigationPane::searchCachedObjects() {
    const auto term = search_->text().trimmed();
    if (cachedSearchRunning_ || term.isEmpty() || term.size() > 512)
        return;
    struct Connection {
        QString id, identity;
        quesail::DatabaseKind driver;
    };
    QVector<Connection> connections;
    for (const auto &profile : profiles_)
        connections.push_back({profile.id, quesail::metadataIdentity(profile), profile.driver});

    constexpr int displayLimit = 200;
    using Matches = QVector<QPair<QString, QVector<quesail::CachedObjectName>>>;
    cachedSearchRunning_ = true;
    const auto revision = cachedSearchRevision_;
    runDatabaseJob(this, [path = metadataPath_, term, settings = objectNavigation_,
                          connections = std::move(connections)] {
        quesail::MetadataStore store(path);
        Matches result;
        int remaining = displayLimit + 1;
        for (const auto &connection : connections) {
            QVector<quesail::CachedObjectName> visible;
            for (auto &match : store.searchObjectNames(connection.id, connection.identity, term, displayLimit + 1)) {
                if (!settings.showColumns && match.kind == "column")
                    continue;
                if (!settings.showSystemObjects &&
                    quesail::isSystemCatalogNode(connection.driver, {match.kind, match.name,
                        match.database, match.schema, match.parent.isEmpty() ? match.name : match.parent}))
                    continue;
                visible.push_back(std::move(match));
                if (--remaining == 0)
                    break;
            }
            if (!visible.isEmpty())
                result.push_back({connection.id, std::move(visible)});
            if (remaining == 0)
                break;
        }
        return result;
    }, [this, revision, term](std::optional<Matches> result, const QString &) {
        cachedSearchRunning_ = false;
        if (revision != cachedSearchRevision_) {
            if (!cachedSearchDelay_.isActive())
                searchCachedObjects();
            return;
        }
        if (!result) {
            cachedResultsTitle_->setText("无法读取本地元数据缓存");
            return;
        }

        const auto root = cachedTree_->invisibleRootItem();
        int count = 0;
        bool more = false;
        for (const auto &entry : *result) {
            if (count == displayLimit) {
                more = true;
                break;
            }
            auto *connection = connectionItem(entry.first);
            const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                [&](const auto &p) { return p.id == entry.first; });
            if (!connection || profile == profiles_.cend())
                continue;
            auto *parent = root;
            if (auto *group = connection->parent()) {
                const auto id = group->data(0, GroupRole);
                for (int i = 0; i < root->childCount(); ++i)
                    if (root->child(i)->data(0, GroupRole) == id) {
                        parent = root->child(i);
                        break;
                    }
                if (parent == root) {
                    parent = new QTreeWidgetItem(root, {group->text(0)});
                    parent->setData(0, GroupRole, id);
                    parent->setIcon(0, group->icon(0));
                }
                parent->setExpanded(true);
            }
            auto *branch = new QTreeWidgetItem(parent, {connection->text(0)});
            branch->setIcon(0, connection->icon(0));
            branch->setData(0, DatabaseArtworkRole, true);
            branch->setData(0, ProfileRole, entry.first);
            branch->setData(0, CatalogRole, connection->data(0, CatalogRole));
            for (const auto &match : entry.second) {
                if (count == displayLimit) {
                    more = true;
                    break;
                }
                auto *cursor = branch;
                for (const auto &step : cachedObjectPath(*profile, match, tableSettings_)) {
                    QTreeWidgetItem *child = nullptr;
                    for (int i = 0; i < cursor->childCount(); ++i) {
                        auto *existing = cursor->child(i);
                        const auto node = existing->data(0, CatalogRole).value<quesail::CatalogNode>();
                        if (node.kind == step.kind && node.name == step.name && node.key == step.key) {
                            child = existing;
                            break;
                        }
                    }
                    if (!child) {
                        child = new QTreeWidgetItem(cursor, {step.name});
                        child->setData(0, CatalogRole, QVariant::fromValue(step));
                        child->setData(0, ProfileRole, entry.first);
                        if (step.kind != "column")
                            child->setIcon(0, navigationObjectIcon(step.kind, step.expandable));
                    }
                    cursor->setExpanded(true);
                    cursor = child;
                }
                const auto name = cursor->text(0);
                QVariantList highlights;
                auto offset = name.indexOf(term, 0, Qt::CaseInsensitive);
                while (offset >= 0) {
                    highlights << QPoint(int(offset), int(term.size()));
                    offset = name.indexOf(term, offset + term.size(), Qt::CaseInsensitive);
                }
                if (!highlights.isEmpty())
                    cursor->setData(0, quesail::ui::searchHighlightRole, highlights);
                auto font = cursor->font(0);
                font.setBold(true);
                cursor->setFont(0, font);
                cursor->setToolTip(0, "来自本地元数据缓存，双击定位到导航树");
                ++count;
            }
            if (more)
                break;
        }
        cachedResultsTitle_->setText(!count ? QString("缓存中没有匹配的对象")
            : QString("元数据缓存 · %1%2 项").arg(count).arg(more ? "+" : ""));
    });
}

void NavigationPane::setSnippetLibrary(quesail::QuerySnippetLibrary library) {
    snippets_ = std::move(library);
    refreshQueryLibraryTree();
}
void NavigationPane::refreshQueryLibraryTree() {
    if (menuOpen_) { snippetRefreshPending_ = true; return; }
    refreshSnippetNodes();
}
void NavigationPane::renderSnippetChildren(QTreeWidgetItem *parent, const QString &groupId) {
    const auto profile = parent->data(0,ProfileRole).toString();
    const auto context = parent->data(0,CatalogRole).value<quesail::CatalogNode>();
    const auto connection = std::find_if(profiles_.cbegin(), profiles_.cend(),
        [&](const auto& candidate) { return candidate.id == profile; });
    const bool sqlite = connection != profiles_.cend() && connection->driver == quesail::DatabaseKind::SQLite;
    const auto database = sqlite ? QString{} : context.database;
    const auto schema = sqlite ? QString{} : context.schema;
    for (const auto &g : snippets_.groups) if (g.profileId == profile && g.database == database && g.parentId == groupId) {
        quesail::CatalogNode node;
        node.kind = "snippetGroup"; node.name = g.name; node.key = g.id; node.database = database;
        node.schema = schema; node.expandable = true;
        addCatalogItem(parent,profile,node);
    }
    for (const auto &s : snippets_.snippets) if (!s.archived && s.profileId == profile && s.database == context.database && s.groupId == groupId) {
        quesail::CatalogNode node;
        node.expandable = false; node.kind = "querySnippet"; node.name = s.name; node.key = s.id; node.database = context.database; node.detail = s.description;
        addCatalogItem(parent,profile,node);
    }
    const QDir folder(quesail::queryLibraryDirectory(QFileInfo(metadataPath_).absolutePath(), profile, database, schema));
    QHash<QString, QString> groups;
    for (const auto& file : snippets_.files)
        if (file.profileId==profile && file.database==database && file.schema==schema)
            groups.insert(file.fileName,file.groupId);
    for (const auto& file : folder.entryInfoList({"*.sql"}, QDir::Files|QDir::NoSymLinks, QDir::Name|QDir::IgnoreCase)) {
        if (groups.value(file.fileName()) != groupId) continue;
        quesail::CatalogNode node;
        node.kind = "queryLibraryFile";
        node.name = file.completeBaseName();
        node.key = file.fileName();
        node.database = database;
        node.schema = schema;
        node.expandable = false;
        addCatalogItem(parent,profile,node);
    }
}
void NavigationPane::refreshSnippetNodes() {
    snippetRefreshPending_ = false;
    QSet<QString> expanded;
    QString selected;
    if (tree_->currentItem()) selected = tree_->currentItem()->data(0,CatalogRole).value<quesail::CatalogNode>().key;
    QVector<QTreeWidgetItem*> roots, databases;
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        const auto node = (*it)->data(0,CatalogRole).value<quesail::CatalogNode>();
        if (node.kind == "snippetGroup" && (*it)->isExpanded()) expanded.insert(node.key);
        if (node.kind == "querySnippets" || node.kind == "queryLibrary") roots << *it;
        if (node.kind == "database" && (*it)->data(0,LoadedRole).toBool()) {
            const auto id = (*it)->data(0,ProfileRole).toString();
            if (std::any_of(profiles_.cbegin(),profiles_.cend(),[&](const auto &p){return p.id==id && quesail::isMySqlFamily(p.driver);}))
                databases << *it;
        }
    }
    for (auto *database : databases) {
        bool exists = false;
        for (int i=0;i<database->childCount();++i)
            exists = exists || database->child(i)->data(0,CatalogRole).value<quesail::CatalogNode>().kind == "querySnippets";
        if (!exists) {
            quesail::CatalogNode node;
            node.kind="querySnippets";node.name="查询库";
            node.database=database->data(0,CatalogRole).value<quesail::CatalogNode>().database;
            roots << addCatalogItem(database,database->data(0,ProfileRole).toString(),node);
        }
    }
    for (auto *root : roots) { qDeleteAll(root->takeChildren()); renderSnippetChildren(root); }
    for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
        const auto node = (*it)->data(0,CatalogRole).value<quesail::CatalogNode>();
        if (node.kind == "snippetGroup" && expanded.contains(node.key)) (*it)->setExpanded(true);
        if (!selected.isEmpty() && node.key == selected) tree_->setCurrentItem(*it);
    }
    updateTreePresentation();
}
