#include "components.hpp"
#include <QHash>
#include <QSet>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QStandardItemModel>

namespace quesail::ui {
namespace {
constexpr int rowHeight = 32;
constexpr int maximumRows = 10;
constexpr int copyWidth = 28;
enum { TreeLabelRole = Qt::UserRole + 100, TreeParentRole, ComboRowRole, TreePathRole, TreeDetailRole, HideTreeIconRole };

int comboRow(const QModelIndex& index) {
    const auto row = index.data(ComboRowRole);
    const auto* proxy = static_cast<const QSortFilterProxyModel*>(index.model());
    return row.isValid() ? row.toInt() : proxy->mapToSource(index).row();
}

QRect copyButtonRect(const QRect& row) {
    return {row.right() - copyWidth + 1, row.top(), copyWidth, row.height()};
}

bool canCopy(const QModelIndex& index) {
    return index.isValid() && index.flags().testFlag(Qt::ItemIsEnabled) &&
           !index.data(Qt::UserRole).toString().isEmpty();
}

void copyName(const QModelIndex& index) {
    QApplication::clipboard()->setText(index.data(Qt::UserRole).toString());
}

class ContextOptionTree final : public QTreeView {
public:
    using QTreeView::QTreeView;

protected:
    void drawBranches(QPainter* painter, const QRect& rect, const QModelIndex& index) const override {
        painter->fillRect(rect, palette().brush(QPalette::Base));
        if (!model()->hasChildren(index)) return;
        const int x = layoutDirection() == Qt::RightToLeft
            ? rect.left() + indentation() / 2 : rect.right() - indentation() / 2;
        const int y = rect.center().y();
        const int direction = layoutDirection() == Qt::RightToLeft ? -1 : 1;
        QPolygonF chevron;
        if (isExpanded(index))
            chevron << QPointF(x - 3, y - 1) << QPointF(x, y + 2) << QPointF(x + 3, y - 1);
        else
            chevron << QPointF(x - direction, y - 3) << QPointF(x + 2 * direction, y)
                    << QPointF(x - direction, y + 3);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(QPen(QColor("#60788e"), 1.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter->drawPolyline(chevron);
        painter->restore();
    }
};

class ContextRowDelegate final : public QStyledItemDelegate {
public:
    explicit ContextRowDelegate(ContextSelect* combo)
        : QStyledItemDelegate(combo), combo_(combo) {}

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        auto size = QStyledItemDelegate::sizeHint(option, index);
        size.setHeight(qMax(rowHeight, option.fontMetrics.height() + 12));
        return size;
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        QStyleOptionViewItem item(option);
        initStyleOption(&item, index);
        const bool treeRow = index.data(ComboRowRole).isValid();
        const bool current = combo_->currentIndex() == comboRow(index) &&
                             (treeRow || combo_->currentText() == item.text);
        const bool grouped = combo_->property("groupedContextPopup").toBool();
        const bool group = grouped && !index.parent().isValid();
        const bool enabled = item.state & QStyle::State_Enabled;
        const bool highlighted = item.state & (QStyle::State_MouseOver | QStyle::State_Selected);
        const QRect row = item.rect.adjusted(0, 1, 0, -1);
        const int y = row.center().y();
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        if (group && index.row() > 0) {
            painter->setPen(QColor("#e3eaf1"));
            painter->drawLine(row.topLeft(), row.topRight());
        }
        if (current || (enabled && highlighted)) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor(current ? "#deedfc" : "#edf2f7"));
            painter->drawRoundedRect(row, 6, 6);
        }
        if (current) {
            if (!treeRow) {
                painter->setBrush(QColor("#2475b9"));
                painter->drawRoundedRect(QRectF(row.left() + 3, y - 8, 3, 16), 1.5, 1.5);
            }
            painter->setPen(QPen(QColor("#245f96"), 1.6, Qt::SolidLine,
                                 Qt::RoundCap, Qt::RoundJoin));
            const int x = treeRow ? row.right() - 19 : row.left() + 13;
            QPolygonF check;
            check << QPointF(x, y) << QPointF(x + 3, y + 3) << QPointF(x + 9, y - 3);
            painter->drawPolyline(check);
        }
        int x = row.left() + (treeRow ? 6 : 33);
        if (!item.icon.isNull()) {
            const int iconSize = treeRow ? 16 : 20;
            item.icon.paint(painter, QRect(x, y - iconSize / 2, iconSize, iconSize), Qt::AlignCenter,
                            enabled ? QIcon::Normal : QIcon::Disabled);
            x += iconSize + (treeRow ? 7 : 8);
        }
        if (current || group) item.font.setWeight(QFont::DemiBold);
        painter->setFont(item.font);
        painter->setPen(QColor(!enabled ? "#8795a5" : current ? "#194b80" : "#253548"));
        const bool showCopy = combo_->property("copyContextNames").toBool();
        if (showCopy && canCopy(index)) {
            static const auto copy = quickActionIcon(QuickActionIcon::Copy, false);
            const auto center = copyButtonRect(row).center();
            copy.paint(painter, QRect(center.x() - 9, center.y() - 9, 18, 18));
        }
        const int trailing = showCopy ? copyWidth : treeRow ? 24 : 0;
        QRect text(x, row.top(), qMax(0, row.right() - x - 7 - trailing), row.height());
        const auto detail = index.data(TreeDetailRole).toString();
        if (!detail.isEmpty()) {
            auto detailFont = option.font;
            detailFont.setPixelSize(qMax(10, option.fontMetrics.height() - 5));
            const QFontMetrics metrics(detailFont);
            const int width = qMin(text.width() / 2, metrics.horizontalAdvance(detail));
            painter->setFont(detailFont);
            painter->setPen(QColor("#52677d"));
            painter->drawText(QRect(text.right() - width, text.y(), width, text.height()),
                              Qt::AlignRight | Qt::AlignVCenter, metrics.elidedText(detail, Qt::ElideRight, width));
            text.setWidth(qMax(0, text.width() - width - 9));
            painter->setFont(item.font);
            painter->setPen(QColor(!enabled ? "#8795a5" : current ? "#194b80" : "#253548"));
        }
        painter->drawText(text, Qt::AlignLeft | Qt::AlignVCenter,
                          QFontMetrics(item.font).elidedText(item.text, Qt::ElideMiddle, text.width()));
        painter->restore();
    }

private:
    ContextSelect* combo_;
};

} // namespace

ContextSelect::ContextSelect(QWidget* parent, View view)
    : Select(parent), popup_(new QFrame(this, Qt::Popup | Qt::FramelessWindowHint)),
      search_(new TextInput(popup_)),
      tree_(view == View::Tree ? new ContextOptionTree(popup_) : nullptr),
      treeModel_(tree_ ? new QStandardItemModel(popup_) : nullptr),
      empty_(new QLabel("没有匹配的选项", popup_)), filter_(new QSortFilterProxyModel(popup_)) {
    auto* list = tree_ ? nullptr : new QListView(popup_);
    options_ = tree_ ? static_cast<QAbstractItemView*>(tree_) : list;
    setStyleSheet("QComboBox { border-radius:6px; }"
                  "QComboBox[connectionPicker=true]:enabled { background:#e8f2fc; border-color:#b6d0ea; }"
                  "QComboBox QLineEdit { border:0; padding:0; min-height:0; background:transparent; }");
    setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    popup_->setObjectName("contextPickerPopup");
    popup_->setStyleSheet(
        "QFrame#contextPickerPopup { background:white; border:1px solid #ccd7e3; border-radius:9px; }"
        "QLineEdit#contextPickerSearch { background:#f7f9fc; border:1px solid #d6e0ea; border-radius:6px; padding:4px 7px; }"
        "QLineEdit#contextPickerSearch:focus { border-color:#78a5d0; }"
        "QListView#contextPickerList, QTreeView#contextPickerTree { border:0; outline:0; background:white; }"
        "QLabel#contextPickerEmpty { color:#52677d; }");
    auto* layout = new QVBoxLayout(popup_);
    layout->setContentsMargins(8, 8, 8, 8);
    layout->setSpacing(5);
    search_->setObjectName("contextPickerSearch");
    setSearchPlaceholder("搜索选项…");
    search_->addAction(quickActionIcon(QuickActionIcon::Search, false), QLineEdit::LeadingPosition);
    search_->installEventFilter(this);
    layout->addWidget(search_);

    filter_->setFilterCaseSensitivity(Qt::CaseInsensitive);
    if (tree_) {
        tree_->setObjectName("contextPickerTree");
        tree_->setHeaderHidden(true);
        tree_->setFrameShape(QFrame::NoFrame);
        tree_->setIndentation(14);
        tree_->setUniformRowHeights(true);
        tree_->setExpandsOnDoubleClick(false);
        filter_->setRecursiveFilteringEnabled(true);
        filter_->setFilterRole(TreePathRole);
    } else {
        list->setObjectName("contextPickerList");
        list->setUniformItemSizes(true);
    }
    options_->setModel(filter_);
    options_->setItemDelegate(new ContextRowDelegate(this));
    options_->setMouseTracking(true);
    options_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    options_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    options_->setVerticalScrollMode(QAbstractItemView::ScrollPerItem);
    options_->installEventFilter(this);
    options_->viewport()->installEventFilter(this);
    layout->addWidget(options_);
    empty_->setObjectName("contextPickerEmpty");
    empty_->setAlignment(Qt::AlignCenter);
    empty_->setMinimumHeight(rowHeight);
    layout->addWidget(empty_);

    connect(search_, &QLineEdit::textChanged, this, [this](const QString& text) {
        filter_->setFilterFixedString(text.trimmed());
        if (tree_) {
            const QSignalBlocker blocker(tree_);
            tree_->expandAll();
        }
        layoutPopup(false);
        const auto first = filter_->index(0, modelColumn(), options_->rootIndex());
        auto current = first;
        if (tree_ && !text.trimmed().isEmpty() && first.isValid()) {
            const auto matches = filter_->match(first, TreePathRole, text.trimmed(), 1,
                                                Qt::MatchContains | Qt::MatchRecursive);
            if (!matches.isEmpty()) current = matches.front();
            if (footer_ && filter_->hasChildren(current))
                current = filter_->index(0, 0, current);
        }
        options_->setCurrentIndex(current);
        options_->scrollTo(current);
    });
    connect(options_, &QAbstractItemView::clicked, this, &ContextSelect::selectRow);
    connect(this, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        refreshLabel();
        options_->viewport()->update();
    });
}

void ContextSelect::addTreeItem(const QIcon& icon, const QString& label, const QString& path,
                                const QString& id, const QString& parentId, const QString& detail, bool showIcon) {
    addItem(icon, path, id);
    setItemData(count() - 1, label, TreeLabelRole);
    setItemData(count() - 1, parentId, TreeParentRole);
    setItemData(count() - 1, detail, TreeDetailRole);
    if (!showIcon) setItemData(count() - 1, true, HideTreeIconRole);
}

void ContextSelect::updatePopupModel() {
    if (!tree_) {
        filter_->setSourceModel(model());
        filter_->setFilterKeyColumn(modelColumn());
        static_cast<QListView*>(options_)->setModelColumn(modelColumn());
        options_->setRootIndex(filter_->mapFromSource(rootModelIndex()));
        return;
    }

    const QSignalBlocker blocker(tree_);
    QSet<QString> collapsedGroups;
    if (footer_ && popup_->isVisible() && search_->text().trimmed().isEmpty()) {
        for (int row = 0; row < filter_->rowCount(); ++row) {
            const auto index = filter_->index(row, 0);
            if (!tree_->isExpanded(index))
                collapsedGroups.insert(index.data(Qt::UserRole).toString());
        }
    }
    treeModel_->clear();
    filter_->setSourceModel(treeModel_);
    QHash<QString, QVector<int>> children;
    for (int row = 0; row < count(); ++row)
        children[itemData(row, TreeParentRole).toString()].append(row);

    const auto appendChildren = [&](auto&& self, QStandardItem* parent, const QString& parentId) -> void {
        for (const int row : children.value(parentId)) {
            const auto label = itemData(row, TreeLabelRole);
            const auto icon = itemData(row, HideTreeIconRole).toBool() ? QIcon{} : itemIcon(row);
            auto* item = new QStandardItem(icon, label.isValid() ? label.toString() : itemText(row));
            item->setData(itemData(row), Qt::UserRole);
            item->setData(row, ComboRowRole);
            const auto searchText = footer_ ? itemData(row, Qt::ToolTipRole).toString() : QString{};
            item->setData(searchText.isEmpty() ? itemText(row) : searchText, TreePathRole);
            item->setData(itemData(row, TreeDetailRole), TreeDetailRole);
            item->setToolTip(footer_ ? itemText(row).toHtmlEscaped() : itemText(row));
            parent->appendRow(item);
            const auto id = itemData(row).toString();
            if (!id.isEmpty()) self(self, item, id);
        }
    };
    appendChildren(appendChildren, treeModel_->invisibleRootItem(), {});
    tree_->expandAll();
    for (int row = 0; !collapsedGroups.isEmpty() && row < filter_->rowCount(); ++row) {
        const auto index = filter_->index(row, 0);
        if (collapsedGroups.contains(index.data(Qt::UserRole).toString()))
            tree_->collapse(index);
    }
}

void ContextSelect::setGroupedPopupFooter(QWidget* footer) {
    setProperty("groupedContextPopup", true);
    footer_ = footer;
    popup_->layout()->addWidget(footer);
    const auto resizeGroups = [this] {
        if (popup_->isVisible()) layoutPopup(false);
    };
    connect(tree_, &QTreeView::expanded, this, resizeGroups);
    connect(tree_, &QTreeView::collapsed, this, resizeGroups);
}

void ContextSelect::setSearchPlaceholder(const QString& text) {
    search_->setPlaceholderText(text);
    search_->setAccessibleName(text);
}

void ContextSelect::setNamesCopyable(bool copyable) {
    setProperty("copyContextNames", copyable);
    if (copyable) options_->setAccessibleDescription("选中一行后可按复制快捷键复制名称。");
}

QSize ContextSelect::sizeHint() const {
    auto size = Select::sizeHint();
    QStyleOptionComboBox option;
    initStyleOption(&option);
    option.rect.setWidth(qMax(size.width(), minimumWidth()));
    const auto field = style()->subControlRect(QStyle::CC_ComboBox, &option,
                                               QStyle::SC_ComboBoxEditField, this);
    const auto* edit = lineEdit();
    const QFontMetrics metrics = edit ? edit->fontMetrics() : fontMetrics();
    const bool hasIcon = !itemIcon(currentIndex()).isNull() ||
                         (edit && edit->findChild<QAction*>("queryContextIcon"));
    const int chrome = option.rect.width() - field.width() + 6 + (hasIcon ? iconSize().width() + 8 : 0);
    size.setWidth(qBound(minimumWidth(), qMax(size.width(), metrics.horizontalAdvance(currentText()) + chrome),
                         maximumWidth()));
    return size;
}

void ContextSelect::refreshLabel() {
    updateGeometry();
    if (auto* edit = lineEdit(); edit && !edit->hasFocus() && !edit->isModified())
        edit->setCursorPosition(0);
}

void ContextSelect::refreshDisplay() {
    refreshLabel();
    if (!popup_->isVisible()) return;
    if (tree_) updatePopupModel();
    layoutPopup();
    if (!options_->currentIndex().isValid()) {
        auto current = filter_->index(0, modelColumn(), options_->rootIndex());
        if (footer_ && current.isValid()) {
            const auto matches = filter_->match(current, ComboRowRole, currentIndex(), 1,
                                                Qt::MatchExactly | Qt::MatchRecursive);
            if (!matches.isEmpty() && tree_->isExpanded(matches.front().parent()))
                current = matches.front();
            else if (tree_->isExpanded(current))
                current = filter_->index(0, 0, current);
        }
        options_->setCurrentIndex(current);
    }
    options_->viewport()->update();
}

void ContextSelect::showPopup() {
    if (!isEnabled() || popup_->isVisible()) return;
    if (opening) opening();
    {
        const QSignalBlocker blocker(search_);
        search_->clear();
    }
    filter_->setFilterFixedString({});
    updatePopupModel();
    layoutPopup();
    const auto first = filter_->index(0, modelColumn(), options_->rootIndex());
    QModelIndex current;
    if (tree_) {
        const auto matches = filter_->match(first, ComboRowRole, currentIndex(), 1,
                                            Qt::MatchExactly | Qt::MatchRecursive);
        if (!matches.isEmpty()) current = matches.front();
    } else {
        current = filter_->mapFromSource(model()->index(currentIndex(), modelColumn(), rootModelIndex()));
    }
    options_->setCurrentIndex(current.isValid() ? current : first);
    popup_->show();
    search_->setFocus(Qt::PopupFocusReason);
    if (current.isValid()) options_->scrollTo(current, QAbstractItemView::EnsureVisible);
}

void ContextSelect::hidePopup() {
    popup_->hide();
    Select::hidePopup();
}

void ContextSelect::selectRow(const QModelIndex& index) {
    if (!index.isValid() || !(index.flags() & Qt::ItemIsEnabled) || !(index.flags() & Qt::ItemIsSelectable))
        return;
    if (tree_ && property("groupedContextPopup").toBool() && index.model()->hasChildren(index)) {
        tree_->setExpanded(index, !tree_->isExpanded(index));
        return;
    }
    const int row = comboRow(index);
    hidePopup();
    if (row == currentIndex() && isEditable())
        setEditText(itemText(row));
    setCurrentIndex(row);
    emit activated(row);
}

bool ContextSelect::eventFilter(QObject* watched, QEvent* event) {
    if (watched == options_->viewport() && property("copyContextNames").toBool() &&
        (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonRelease)) {
        const auto* mouse = static_cast<QMouseEvent*>(event);
        const auto index = options_->indexAt(mouse->pos());
        if (mouse->button() == Qt::LeftButton && canCopy(index) &&
            copyButtonRect(options_->visualRect(index)).contains(mouse->pos())) {
            if (event->type() == QEvent::MouseButtonRelease) copyName(index);
            return true;
        }
    }
    if (event->type() == QEvent::KeyPress && (watched == search_ || watched == options_)) {
        const auto* key = static_cast<QKeyEvent*>(event);
        if (property("copyContextNames").toBool() && key->matches(QKeySequence::Copy) &&
            (watched == options_ || !search_->hasSelectedText()) && canCopy(options_->currentIndex())) {
            copyName(options_->currentIndex());
            return true;
        }
        switch (key->key()) {
        case Qt::Key_Escape:
            hidePopup();
            return true;
        case Qt::Key_Return:
        case Qt::Key_Enter:
            selectRow(options_->currentIndex());
            return true;
        case Qt::Key_Up:
        case Qt::Key_Down:
            if (watched == search_ && filter_->rowCount(options_->rootIndex())) {
                const int step = key->key() == Qt::Key_Down ? 1 : -1;
                const auto current = options_->currentIndex();
                QModelIndex next;
                if (tree_) {
                    next = step > 0 ? tree_->indexBelow(current) : tree_->indexAbove(current);
                } else {
                    const int row = qBound(0, current.row() + step, filter_->rowCount(options_->rootIndex()) - 1);
                    next = filter_->index(row, modelColumn(), options_->rootIndex());
                }
                if (next.isValid()) options_->setCurrentIndex(next);
                options_->scrollTo(options_->currentIndex());
                return true;
            }
            break;
        default:
            break;
        }
    }
    return Select::eventFilter(watched, event);
}

void ContextSelect::layoutPopup(bool fitWidth) {
    const auto* display = QGuiApplication::screenAt(mapToGlobal(rect().center()));
    if (!display) display = screen();
    if (!display) return;
    const auto available = display->availableGeometry().adjusted(5, 5, -5, -5);
    const auto below = mapToGlobal(QPoint(0, height() + 4));
    const int aboveY = mapToGlobal(QPoint(0, -4)).y();
    const int belowSpace = available.bottom() - below.y() + 1;
    const int aboveSpace = aboveY - available.top();
    int rows = filter_->rowCount(options_->rootIndex());
    if (tree_ && rows < maximumRows) {
        const auto countChildren = [&](auto&& self, const QModelIndex& parent) -> void {
            for (int row = 0; row < filter_->rowCount(parent) && rows < maximumRows; ++row) {
                const auto index = filter_->index(row, 0, parent);
                if (!tree_->isExpanded(index)) continue;
                rows += filter_->rowCount(index);
                self(self, index);
            }
        };
        countChildren(countChildren, {});
    }
    const bool hasRows = rows > 0;
    const int itemHeight = qMax(rowHeight, options_->fontMetrics().height() + 12);
    const int contentHeight = itemHeight * qBound(1, rows, maximumRows);
    const int chromeHeight = search_->sizeHint().height() + 23 +
                             (footer_ ? footer_->sizeHint().height() + 5 : 0);
    const bool placeAbove = footer_ ? aboveSpace >= chromeHeight + rowHeight || aboveSpace > belowSpace :
                            belowSpace < contentHeight + chromeHeight && aboveSpace > belowSpace;
    const int listHeight = qBound(0, (placeAbove ? aboveSpace : belowSpace) - chromeHeight, contentHeight);
    options_->setVisible(hasRows);
    empty_->setVisible(!hasRows);
    options_->setFixedHeight(listHeight);
    int popupWidth = popup_->width();
    if (fitWidth) {
        popupWidth = qMax(width(), footer_ ? 332 : 250);
        QFont labelFont = options_->font();
        labelFont.setWeight(QFont::DemiBold);
        const QFontMetrics metrics(labelFont);
        const int chromeWidth = 95 + (tree_ ? tree_->indentation() : 0) +
                                (property("copyContextNames").toBool() ? copyWidth : 0);
        for (int row = 0; row < count() && popupWidth < available.width(); ++row)
            popupWidth = qMax(popupWidth, metrics.horizontalAdvance(itemText(row)) + chromeWidth);
    }
    popupWidth = qMin(popupWidth, footer_ ? qMin(460, available.width()) : available.width());
    const int anchor = footer_ ? below.x() + width() - popupWidth : below.x();
    const int x = qBound(available.left(), anchor, available.right() - popupWidth + 1);
    popup_->resize(popupWidth, chromeHeight + (hasRows ? listHeight : rowHeight));
    popup_->move(x, placeAbove ? aboveY - popup_->height() : below.y());
}
} // namespace quesail::ui
