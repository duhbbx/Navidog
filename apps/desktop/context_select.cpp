#include "components.hpp"
#include <QSignalBlocker>
#include <QSortFilterProxyModel>

namespace navidog::ui {
namespace {
constexpr int rowHeight = 32;
constexpr int maximumRows = 10;
constexpr int copyWidth = 28;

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
        const auto* proxy = static_cast<const QSortFilterProxyModel*>(index.model());
        const bool current = combo_->currentIndex() == proxy->mapToSource(index).row() &&
                             combo_->currentText() == item.text;
        const bool enabled = item.state & QStyle::State_Enabled;
        const bool highlighted = item.state & (QStyle::State_MouseOver | QStyle::State_Selected);
        const QRect row = item.rect.adjusted(0, 1, 0, -1);
        const int y = row.center().y();
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        if (current || (enabled && highlighted)) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor(current ? "#deedfc" : "#edf2f7"));
            painter->drawRoundedRect(row, 6, 6);
        }
        if (current) {
            painter->setBrush(QColor("#2475b9"));
            painter->drawRoundedRect(QRectF(row.left() + 3, y - 8, 3, 16), 1.5, 1.5);
            painter->setPen(QPen(QColor("#245f96"), 1.6, Qt::SolidLine,
                                 Qt::RoundCap, Qt::RoundJoin));
            const int x = row.left() + 13;
            QPolygonF check;
            check << QPointF(x, y) << QPointF(x + 3, y + 3) << QPointF(x + 9, y - 3);
            painter->drawPolyline(check);
        }
        int x = row.left() + 33;
        if (!item.icon.isNull()) {
            item.icon.paint(painter, QRect(x, y - 10, 20, 20), Qt::AlignCenter,
                            enabled ? QIcon::Normal : QIcon::Disabled);
            x += 28;
        }
        if (current) item.font.setWeight(QFont::DemiBold);
        painter->setFont(item.font);
        painter->setPen(QColor(!enabled ? "#8795a5" : current ? "#194b80" : "#253548"));
        const bool showCopy = combo_->property("copyContextNames").toBool();
        if (showCopy && canCopy(index)) {
            static const auto copy = quickActionIcon(QuickActionIcon::Copy, false);
            const auto center = copyButtonRect(row).center();
            copy.paint(painter, QRect(center.x() - 9, center.y() - 9, 18, 18));
        }
        const QRect text(x, row.top(), qMax(0, row.right() - x - 7 - (showCopy ? copyWidth : 0)),
                         row.height());
        painter->drawText(text, Qt::AlignLeft | Qt::AlignVCenter,
                          QFontMetrics(item.font).elidedText(item.text, Qt::ElideMiddle, text.width()));
        painter->restore();
    }

private:
    ContextSelect* combo_;
};

} // namespace

ContextSelect::ContextSelect(QWidget* parent)
    : Select(parent), popup_(new QFrame(this, Qt::Popup | Qt::FramelessWindowHint)),
      search_(new TextInput(popup_)), list_(new QListView(popup_)),
      empty_(new QLabel("没有匹配的选项", popup_)), filter_(new QSortFilterProxyModel(popup_)) {
    setStyleSheet("QComboBox { border-radius:6px; }"
                  "QComboBox[connectionPicker=true]:enabled { background:#e8f2fc; border-color:#b6d0ea; }"
                  "QComboBox QLineEdit { border:0; padding:0; min-height:0; background:transparent; }");
    setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    popup_->setObjectName("contextPickerPopup");
    popup_->setStyleSheet(
        "QFrame#contextPickerPopup { background:white; border:1px solid #ccd7e3; border-radius:9px; }"
        "QLineEdit#contextPickerSearch { background:#f7f9fc; border:1px solid #d6e0ea; border-radius:6px; padding:4px 7px; }"
        "QLineEdit#contextPickerSearch:focus { border-color:#78a5d0; }"
        "QListView#contextPickerList { border:0; outline:0; background:white; }"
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
    list_->setObjectName("contextPickerList");
    list_->setModel(filter_);
    list_->setItemDelegate(new ContextRowDelegate(this));
    list_->setMouseTracking(true);
    list_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    list_->setUniformItemSizes(true);
    list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list_->setVerticalScrollMode(QAbstractItemView::ScrollPerItem);
    list_->installEventFilter(this);
    list_->viewport()->installEventFilter(this);
    layout->addWidget(list_);
    empty_->setObjectName("contextPickerEmpty");
    empty_->setAlignment(Qt::AlignCenter);
    empty_->setMinimumHeight(rowHeight);
    layout->addWidget(empty_);

    connect(search_, &QLineEdit::textChanged, this, [this](const QString& text) {
        filter_->setFilterFixedString(text.trimmed());
        layoutPopup(false);
        list_->setCurrentIndex(filter_->index(0, modelColumn(), list_->rootIndex()));
    });
    connect(list_, &QListView::clicked, this, &ContextSelect::selectRow);
    connect(this, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        refreshLabel();
        list_->viewport()->update();
    });
}

void ContextSelect::setSearchPlaceholder(const QString& text) {
    search_->setPlaceholderText(text);
    search_->setAccessibleName(text);
}

void ContextSelect::setNamesCopyable(bool copyable) {
    setProperty("copyContextNames", copyable);
    if (copyable) list_->setAccessibleDescription("选中一行后可按复制快捷键复制名称。");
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
    layoutPopup();
    if (!list_->currentIndex().isValid())
        list_->setCurrentIndex(filter_->index(0, modelColumn(), list_->rootIndex()));
    list_->viewport()->update();
}

void ContextSelect::showPopup() {
    if (!isEnabled() || popup_->isVisible()) return;
    if (opening) opening();
    filter_->setSourceModel(model());
    filter_->setFilterKeyColumn(modelColumn());
    list_->setModelColumn(modelColumn());
    list_->setRootIndex(filter_->mapFromSource(rootModelIndex()));
    {
        const QSignalBlocker blocker(search_);
        search_->clear();
    }
    filter_->setFilterFixedString({});
    layoutPopup();
    const auto current = filter_->mapFromSource(model()->index(currentIndex(), modelColumn(), rootModelIndex()));
    list_->setCurrentIndex(current.isValid() ? current : filter_->index(0, modelColumn(), list_->rootIndex()));
    popup_->show();
    search_->setFocus(Qt::PopupFocusReason);
    if (current.isValid()) list_->scrollTo(current, QAbstractItemView::EnsureVisible);
}

void ContextSelect::hidePopup() {
    popup_->hide();
    Select::hidePopup();
}

void ContextSelect::selectRow(const QModelIndex& index) {
    if (!index.isValid() || !(index.flags() & Qt::ItemIsEnabled) || !(index.flags() & Qt::ItemIsSelectable))
        return;
    const int row = filter_->mapToSource(index).row();
    hidePopup();
    if (row == currentIndex() && isEditable())
        setEditText(itemText(row));
    setCurrentIndex(row);
    emit activated(row);
}

bool ContextSelect::eventFilter(QObject* watched, QEvent* event) {
    if (watched == list_->viewport() && property("copyContextNames").toBool() &&
        (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonRelease)) {
        const auto* mouse = static_cast<QMouseEvent*>(event);
        const auto index = list_->indexAt(mouse->pos());
        if (mouse->button() == Qt::LeftButton && canCopy(index) &&
            copyButtonRect(list_->visualRect(index)).contains(mouse->pos())) {
            if (event->type() == QEvent::MouseButtonRelease) copyName(index);
            return true;
        }
    }
    if (event->type() == QEvent::KeyPress && (watched == search_ || watched == list_)) {
        const auto* key = static_cast<QKeyEvent*>(event);
        if (property("copyContextNames").toBool() && key->matches(QKeySequence::Copy) &&
            (watched == list_ || !search_->hasSelectedText()) && canCopy(list_->currentIndex())) {
            copyName(list_->currentIndex());
            return true;
        }
        switch (key->key()) {
        case Qt::Key_Escape:
            hidePopup();
            return true;
        case Qt::Key_Return:
        case Qt::Key_Enter:
            selectRow(list_->currentIndex());
            return true;
        case Qt::Key_Up:
        case Qt::Key_Down:
            if (watched == search_ && filter_->rowCount(list_->rootIndex())) {
                const int step = key->key() == Qt::Key_Down ? 1 : -1;
                const int row = qBound(0, list_->currentIndex().row() + step, filter_->rowCount(list_->rootIndex()) - 1);
                list_->setCurrentIndex(filter_->index(row, modelColumn(), list_->rootIndex()));
                list_->scrollTo(list_->currentIndex());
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
    const bool hasRows = filter_->rowCount(list_->rootIndex()) > 0;
    const int itemHeight = qMax(rowHeight, list_->fontMetrics().height() + 12);
    const int contentHeight = itemHeight * qMin(maximumRows, qMax(1, filter_->rowCount(list_->rootIndex())));
    const int chromeHeight = search_->sizeHint().height() + 23;
    const bool placeAbove = belowSpace < contentHeight + chromeHeight && aboveSpace > belowSpace;
    const int listHeight = qBound(0, (placeAbove ? aboveSpace : belowSpace) - chromeHeight, contentHeight);
    list_->setVisible(hasRows);
    empty_->setVisible(!hasRows);
    list_->setFixedHeight(listHeight);
    int popupWidth = popup_->width();
    if (fitWidth) {
        popupWidth = qMax(width(), 250);
        QFont labelFont = list_->font();
        labelFont.setWeight(QFont::DemiBold);
        const QFontMetrics metrics(labelFont);
        const int chromeWidth = 95 + (property("copyContextNames").toBool() ? copyWidth : 0);
        for (int row = 0; row < count() && popupWidth < available.width(); ++row)
            popupWidth = qMax(popupWidth, metrics.horizontalAdvance(itemText(row)) + chromeWidth);
    }
    popupWidth = qMin(popupWidth, available.width());
    const int x = qBound(available.left(), below.x(), available.right() - popupWidth + 1);
    popup_->resize(popupWidth, chromeHeight + (hasRows ? listHeight : rowHeight));
    popup_->move(x, placeAbove ? aboveY - popup_->height() : below.y());
}
} // namespace navidog::ui
