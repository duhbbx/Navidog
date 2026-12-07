#include "hover_details.hpp"

#include <QGridLayout>
#include <QGuiApplication>
#include <QHelpEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QScreen>
#include <QToolTip>
#include <QVBoxLayout>
#include <utility>

namespace quesail::ui {

HoverDetails::HoverDetails(QWidget& surface, Placement placement, Resolve resolve)
    : QFrame(&surface, Qt::ToolTip | Qt::FramelessWindowHint | Qt::WindowTransparentForInput |
                           Qt::WindowDoesNotAcceptFocus),
      surface_(surface), placement_(placement), resolve_(std::move(resolve)),
      layout_(new QVBoxLayout(this)) {
    setObjectName("hoverDetailsCard");
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setAttribute(Qt::WA_TranslucentBackground);
    setFocusPolicy(Qt::NoFocus);
    setStyleSheet(R"(
        QWidget#hoverDetailsHeader { background:#eef5fc; border:none; border-radius:5px; }
        QLabel { background:transparent; border:none; color:#20384f; }
        QLabel#hoverDetailsTitle { font-weight:600; }
        QLabel#hoverDetailsKey { color:#536b81; }
    )");
    setFont(surface.font());
    layout_->setContentsMargins(9, 9, 9, 10);
    layout_->setSpacing(8);
    expiry_.setSingleShot(true);
    connect(&expiry_, &QTimer::timeout, this, &QWidget::hide);
    surface_.setMouseTracking(true);
    surface_.installEventFilter(this);
}

void HoverDetails::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QColor("#d4e1ed"));
    painter.setBrush(Qt::white);
    painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 9, 9);
}

bool HoverDetails::eventFilter(QObject* watched, QEvent* event) {
    if (watched == &surface_ && event->type() == QEvent::ToolTip) {
        const auto* help = static_cast<QHelpEvent*>(event);
        const auto content = resolve_(help->pos());
        if (!content.title.isEmpty() && present(content, help->globalPos()))
            return true;
        hide();
    }

    if (!isVisible()) return false;
    switch (event->type()) {
    case QEvent::MouseMove:
        if (watched == &surface_) {
            const auto* mouse = static_cast<QMouseEvent*>(event);
            if (!anchor_.contains(mouse->pos()) || mouse->buttons() != Qt::NoButton) {
                hide();
            } else if (placement_ == Placement::FollowCursor) {
                positionCard(mouse->globalPos());
                expiry_.start();
            }
        }
        break;
    case QEvent::Leave:
        if (watched == &surface_) hide();
        break;
    case QEvent::Hide:
    case QEvent::Move:
    case QEvent::Resize:
    case QEvent::Wheel:
    case QEvent::MouseButtonPress:
    case QEvent::KeyPress:
    case QEvent::ContextMenu:
    case QEvent::WindowDeactivate:
        hide();
        break;
    default:
        break;
    }
    return false;
}

bool HoverDetails::present(const Content& content, const QPoint& cursor) {
    anchor_ = content.anchor.intersected(surface_.rect());
    if (anchor_.isEmpty()) return false;
    const QRect anchor(surface_.mapToGlobal(anchor_.topLeft()), anchor_.size());
    auto* screen = QGuiApplication::screenAt(placement_ == Placement::FollowCursor ? cursor : anchor.center());
    if (!screen) screen = QGuiApplication::primaryScreen();
    if (!screen) return false;
    const auto bounds = screen->availableGeometry().adjusted(8, 8, -8, -8);

    const QFontMetrics metrics(font());
    int keyWidth = 0;
    int valueWidth = 0;
    for (const auto& row : content.rows) {
        keyWidth = qMax(keyWidth, metrics.horizontalAdvance(row.first));
        valueWidth = qMax(valueWidth, metrics.horizontalAdvance(row.second.simplified()));
    }
    const int idealWidth = qMax(metrics.horizontalAdvance(content.title) + 65,
                                keyWidth + valueWidth + 48);
    const int width = qMin(bounds.width(), qBound(200, idealWidth, 460));
    if (width < 100) return false;

    while (auto* item = layout_->takeAt(0)) {
        delete item->widget();
        delete item;
    }
    auto* header = new QWidget(this);
    header->setObjectName("hoverDetailsHeader");
    auto* titleRow = new QHBoxLayout(header);
    titleRow->setContentsMargins(8, 6, 8, 6);
    titleRow->setSpacing(7);
    if (!content.icon.isNull()) {
        auto* glyph = new QLabel(header);
        glyph->setPixmap(content.icon.pixmap(18, 18));
        titleRow->addWidget(glyph);
    }
    auto* title = new QLabel(header);
    title->setObjectName("hoverDetailsTitle");
    title->setTextFormat(Qt::PlainText);
    title->setAccessibleDescription(content.title);
    title->setText(title->fontMetrics().elidedText(content.title.simplified(), Qt::ElideRight, width - 62));
    titleRow->addWidget(title, 1);
    layout_->addWidget(header);

    if (!content.rows.isEmpty()) {
        auto* body = new QWidget(this);
        auto* rows = new QGridLayout(body);
        rows->setContentsMargins(8, 0, 8, 0);
        rows->setHorizontalSpacing(12);
        rows->setVerticalSpacing(5);
        rows->setColumnStretch(1, 1);
        int rowIndex = 0;
        for (const auto& row : content.rows) {
            auto* key = new QLabel(row.first, body);
            key->setObjectName("hoverDetailsKey");
            key->setTextFormat(Qt::PlainText);
            auto* value = new QLabel(body);
            value->setTextFormat(Qt::PlainText);
            value->setText(value->fontMetrics().elidedText(row.second.simplified(), Qt::ElideMiddle,
                                                          qMax(0, width - keyWidth - 48)));
            value->setAccessibleDescription(row.second);
            rows->addWidget(key, rowIndex, 0);
            rows->addWidget(value, rowIndex++, 1);
        }
        layout_->addWidget(body);
    }

    setFixedWidth(width);
    adjustSize();
    positionCard(cursor);

    if (window_ != surface_.window()) {
        if (window_) window_->removeEventFilter(this);
        window_ = surface_.window();
        if (window_ != &surface_) window_->installEventFilter(this);
    }
    QToolTip::hideText();
    show();
    expiry_.start(12000);
    return true;
}

void HoverDetails::positionCard(const QPoint& cursor) {
    const QRect anchor(surface_.mapToGlobal(anchor_.topLeft()), anchor_.size());
    const bool follow = placement_ == Placement::FollowCursor;
    auto* screen = QGuiApplication::screenAt(follow ? cursor : anchor.center());
    if (!screen) screen = surface_.screen();
    if (!screen) return;
    const auto bounds = screen->availableGeometry().adjusted(8, 8, -8, -8);
    const int gap = follow ? 14 : 8;
    int x = follow ? cursor.x() + gap : anchor.left();
    int y = follow ? cursor.y() + gap : anchor.bottom() + gap + 1;
    if (follow && x + width() > bounds.right() + 1)
        x = cursor.x() - gap - width();
    if (y + height() > bounds.bottom() + 1)
        y = (follow ? cursor.y() : anchor.top()) - gap - height();
    move(qBound(bounds.left(), x, qMax(bounds.left(), bounds.right() - width() + 1)),
         qBound(bounds.top(), y, qMax(bounds.top(), bounds.bottom() - height() + 1)));
}

} // namespace quesail::ui
