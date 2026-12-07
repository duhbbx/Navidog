#include "components.hpp"
#include <QCompleter>

namespace quesail::ui {
namespace {
constexpr int rowPadding = 12;
constexpr int trailingSpace = 27;
constexpr int popupGap = 4;

class SelectRowDelegate final : public QStyledItemDelegate {
public:
    SelectRowDelegate(Select* combo, QAbstractItemView* view) : QStyledItemDelegate(view), combo_(combo) {}

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        if (isSeparator(index)) return {0, 7};
        auto size = QStyledItemDelegate::sizeHint(option, index);
        size.rwidth() += rowPadding + trailingSpace + 8;
        size.setHeight(qMax(30, size.height() + 10));
        return size;
    }

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override {
        QStyleOptionViewItem item(option);
        initStyleOption(&item, index);
        const QRect row = item.rect.adjusted(3, 1, -3, -1);
        const int center = row.center().y();
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        if (isSeparator(index)) {
            painter->setPen(QColor("#dce5ef"));
            painter->drawLine(row.left() + 8, center, row.right() - 8, center);
            painter->restore();
            return;
        }

        const auto selected = combo_->model()->index(combo_->currentIndex(), combo_->modelColumn(),
                                                      combo_->rootModelIndex());
        const bool sameItem = index == selected ||
            (index.model() != selected.model() && selected.isValid() && selected.data().toString() == item.text);
        const bool current = sameItem && (!combo_->isEditable() || combo_->currentText() == item.text);
        const bool enabled = item.state.testFlag(QStyle::State_Enabled);
        const bool highlighted = enabled && (item.state & (QStyle::State_MouseOver | QStyle::State_Selected));
        if (current || highlighted) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(QColor(current ? "#deedfc" : "#edf3f8"));
            painter->drawRoundedRect(row, 5, 5);
        }

        int left = row.left() + rowPadding;
        if (!item.icon.isNull()) {
            const QRect icon(left, center - 8, 16, 16);
            item.icon.paint(painter, QStyle::visualRect(item.direction, row, icon), Qt::AlignCenter,
                            enabled ? QIcon::Normal : QIcon::Disabled);
            left += 23;
        }
        if (current) item.font.setWeight(QFont::DemiBold);
        painter->setFont(item.font);
        painter->setPen(QColor(!enabled ? "#8796a7" : current ? "#194b80" : "#253548"));
        const QRect label(left, row.top(), qMax(0, row.right() - trailingSpace - left + 1), row.height());
        const auto text = QFontMetrics(item.font).elidedText(item.text, Qt::ElideRight, label.width());
        painter->drawText(QStyle::visualRect(item.direction, row, label),
                          QStyle::visualAlignment(item.direction, Qt::AlignLeft | Qt::AlignVCenter), text);
        if (current) {
            const QRect mark(row.right() - 22, center - 7, 14, 14);
            const auto position = QStyle::visualRect(item.direction, row, mark).center();
            painter->setPen(QPen(QColor(enabled ? "#245f96" : "#8796a7"), 1.6, Qt::SolidLine,
                                 Qt::RoundCap, Qt::RoundJoin));
            const QPointF checkmark[] = {position + QPoint(-4, 0), position + QPoint(-1, 3),
                                         position + QPoint(5, -3)};
            painter->drawPolyline(checkmark, 3);
        }
        painter->restore();
    }

private:
    static bool isSeparator(const QModelIndex& index) {
        return index.data(Qt::AccessibleDescriptionRole) == QStringLiteral("separator");
    }

    Select* combo_;
};

void styleSelectRows(Select* combo, QAbstractItemView* view) {
    view->setMouseTracking(true);
    view->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    view->setItemDelegate(new SelectRowDelegate(combo, view));
}
}

Select::Select(QWidget* parent) : QComboBox(parent) {
    // Use Qt's item view popup on macOS as well, so it can share the row styles.
    setStyleSheet("QComboBox { combobox-popup:0; border-radius:6px; }"
                  "QComboBox QLineEdit { border:0; padding:0; min-height:0; background:transparent; }");
}

void Select::enableTextFilter() {
    auto* suggestions = completer();
    if (!suggestions) return;
    suggestions->setCompletionMode(QCompleter::PopupCompletion);
    suggestions->setFilterMode(Qt::MatchContains);
    suggestions->setCaseSensitivity(Qt::CaseInsensitive);
    suggestions->setMaxVisibleItems(maxVisibleItems());
    auto* choices = suggestions->popup();
    choices->setObjectName("selectFilterPopup");
    styleSelectRows(this, choices);
    choices->setStyleSheet(
        "QAbstractItemView#selectFilterPopup { background:#ffffff; border:1px solid #d1dce7; "
        "border-radius:8px; padding:3px; outline:0; }");
    choices->installEventFilter(this);
}

void Select::showPopup() {
    if (!count()) return;
    auto* choices = view();
    auto* popup = choices->window();
    if (popup != window() && choices->objectName() != "selectPopupList") {
        choices->setObjectName("selectPopupList");
        styleSelectRows(this, choices);
        popup->setObjectName("selectPopup");
        popup->setAttribute(Qt::WA_TranslucentBackground);
        popup->installEventFilter(this);
        popup->setStyleSheet(
            "QFrame#selectPopup { border:1px solid transparent; padding:3px; }"
            "QAbstractItemView#selectPopupList { border:0; outline:0; background:transparent; }");
    }
    QComboBox::showPopup();
    if (popup == window() || !popup->isVisible()) return;

    const auto* display = QGuiApplication::screenAt(mapToGlobal(rect().center()));
    if (!display) display = screen();
    if (!display) return;
    const auto available = display->availableGeometry().adjusted(5, 5, -5, -5);
    const QRect anchor(mapToGlobal(QPoint{}), size());
    const int below = anchor.bottom() + 1 + popupGap;
    const int above = anchor.top() - popupGap;
    const int belowSpace = available.bottom() + 1 - below;
    const int aboveSpace = above - available.top();
    const bool placeAbove = popup->height() > belowSpace && aboveSpace > belowSpace;
    const int height = qMin(popup->height(), placeAbove ? aboveSpace : belowSpace);
    if (height <= 0) return;
    const int preferred = qMax(width(), choices->sizeHintForColumn(modelColumn()) + 16);
    popup->resize(qMin(preferred, available.width()), height);
    const int alignment = layoutDirection() == Qt::RightToLeft ? anchor.right() + 1 - popup->width() : anchor.left();
    const int x = qBound(available.left(), alignment, qMax(available.left(), available.right() + 1 - popup->width()));
    popup->move(x, placeAbove ? above - popup->height() : below);
    choices->scrollTo(choices->currentIndex());
}

bool Select::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::Show && watched->objectName() == "selectFilterPopup")
        static_cast<QWidget*>(watched)->setFont(font());
    if (event->type() == QEvent::Paint && watched->objectName() == "selectPopup") {
        // Qt's native popup paints its own frame differently on macOS and Windows.
        auto* popup = static_cast<QWidget*>(watched);
        QPainter painter(popup);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QColor("#d1dce7"));
        painter.setBrush(Qt::white);
        painter.drawRoundedRect(QRectF(popup->rect()).adjusted(0.5, 0.5, -0.5, -0.5), 8, 8);
        return true;
    }
    return QComboBox::eventFilter(watched, event);
}
} // namespace quesail::ui
