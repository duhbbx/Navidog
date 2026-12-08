#pragma once

#include <QFrame>
#include <QAbstractItemView>
#include <QEvent>
#include <QMenu>
#include <QPainter>

namespace quesail::ui {

inline constexpr int popupCornerRadius = 9;
inline constexpr auto popupFill = "#ffffff";
inline constexpr auto popupBorder = "#ccd7e3";

inline void preparePopupWindow(QWidget& widget) {
    // macOS can add a rectangular outline with its window shadow. The popup
    // draws its own edge, and the window only supplies transparent corners.
    widget.setWindowFlags(widget.windowFlags() | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
    widget.setAttribute(Qt::WA_TranslucentBackground);
}

inline void paintPopupSurface(QWidget& widget) {
    QPainter painter(&widget);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QColor(popupBorder));
    painter.setBrush(QColor(popupFill));
    painter.drawRoundedRect(QRectF(widget.rect()).adjusted(0.5, 0.5, -0.5, -0.5),
                            popupCornerRadius, popupCornerRadius);
}

class PopupSurface : public QFrame {
public:
    explicit PopupSurface(QWidget* parent, Qt::WindowFlags flags = Qt::Popup) : QFrame(parent, flags) {
        preparePopupWindow(*this);
    }

protected:
    void paintEvent(QPaintEvent*) override { paintPopupSurface(*this); }
};

inline QString popupSurfaceStyle() {
    return QStringLiteral("background:%1; border:1px solid %2; border-radius:%3px;")
        .arg(QLatin1String(popupFill), QLatin1String(popupBorder))
        .arg(popupCornerRadius);
}

class PopupListSurface final : public QObject {
public:
    explicit PopupListSurface(QAbstractItemView& view) : QObject(&view) {
        view.installEventFilter(this);
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() != QEvent::Paint) return false;
        // This paints the popup window. The list viewport paints the rows separately.
        paintPopupSurface(*static_cast<QWidget*>(watched));
        return true;
    }
};

inline void stylePopupList(QAbstractItemView& view) {
    preparePopupWindow(view);
    view.setStyleSheet("QAbstractItemView { border:1px solid transparent; padding:3px; outline:0; "
                       "background:transparent; }");
    new PopupListSurface(view);
}

class MenuPopupStyle final : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        // Includes menus created by Qt, such as submenus and line edit menus.
        if (event->type() == QEvent::Polish) {
            if (auto* menu = qobject_cast<QMenu*>(watched))
                preparePopupWindow(*menu);
        }
        return false;
    }
};

} // namespace quesail::ui
