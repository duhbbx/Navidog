#pragma once

#include <QAbstractItemView>
#include <QEvent>
#include <QFrame>
#include <QMenu>
#include <QPainter>

namespace quesail::ui {

inline constexpr int popupCornerRadius = 9;
inline constexpr auto popupFill = "#ffffff";
inline constexpr auto popupBorder = "#ccd7e3";

// 准备弹出窗口（popup）的辅助函数，把一个普通 QWidget 配置成适合作为自定义弹出窗口使用的状态
inline void preparePopupWindow(QWidget &widget) {
    // macOS can add a rectangular outline with its window shadow. The popup
    // draws its own edge, and the window only supplies transparent corners.
    // Qt::FramelessWindowHint：去掉操作系统绘制的标题栏和窗口边框。因为弹出窗口通常自己画圆角边框，系统的边框会与之冲突（出现"双边框"）。
    // Qt::NoDropShadowWindowHint：关闭系统自带的窗口阴影。注释里特别说明了原因——macOS 会给窗口加一个矩形阴影/轮廓，
    // 而这个 popup 是透明背景、自己画圆角边的，系统的矩形阴影会从透明圆角处"露出来"，形成难看的方形轮廓伪影。关掉它之后，阴影由控件自己负责绘制。
    // 注意这里用的是 widget.windowFlags() | ...，即保留调用方已有的标志（比如 Qt::Popup、Qt::Tool），只追加这两个，这是正确的做法
    widget.setWindowFlags(widget.windowFlags() | Qt::FramelessWindowHint |
                          Qt::NoDropShadowWindowHint);

    // 设置透明背景（setAttribute）
    // 让控件的背景透明。这样：
    // 圆角外的"角落"能真正透出后面的内容，而不是被默认调色板颜色填成不透明；
    // 边缘可以做抗锯齿，显示更平滑。
    widget.setAttribute(Qt::WA_TranslucentBackground);
}

inline void paintPopupSurface(QWidget &widget) {
    QPainter painter(&widget);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QColor(popupBorder));
    painter.setBrush(QColor(popupFill));
    painter.drawRoundedRect(
        QRectF(widget.rect()).adjusted(0.5, 0.5, -0.5, -0.5), popupCornerRadius,
        popupCornerRadius);
}

class PopupSurface : public QFrame {
  public:
    explicit PopupSurface(QWidget *parent, Qt::WindowFlags flags = Qt::Popup)
        : QFrame(parent, flags) {
        preparePopupWindow(*this);
    }

  protected:
    void paintEvent(QPaintEvent *) override { paintPopupSurface(*this); }
};

inline QString popupSurfaceStyle() {
    return QStringLiteral(
               "background:%1; border:1px solid %2; border-radius:%3px;")
        .arg(QLatin1String(popupFill), QLatin1String(popupBorder))
        .arg(popupCornerRadius);
}

class PopupListSurface final : public QObject {
  public:
    explicit PopupListSurface(QAbstractItemView &view) : QObject(&view) {
        view.installEventFilter(this);
    }

  protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (event->type() != QEvent::Paint)
            return false;
        // This paints the popup window. The list viewport paints the rows
        // separately.
        paintPopupSurface(*static_cast<QWidget *>(watched));
        return true;
    }
};

inline void stylePopupList(QAbstractItemView &view) {
    preparePopupWindow(view);
    view.setStyleSheet("QAbstractItemView { border:1px solid transparent; "
                       "padding:3px; outline:0; "
                       "background:transparent; }");
    new PopupListSurface(view);
}

// 这段代码是一个 Qt 事件过滤器，核心作用是：在 QMenu 即将被"打磨"（Polish）完成、准备显示之前，
// 拦截它并调用 preparePopupWindow() 对菜单的弹出窗口做统一定制
// 它是一个全局的、对所有 QMenu（含 Qt 内置菜单）生效的弹出窗口预处理钩子，
// 利用 Polish 时机在菜单显示前统一做窗口级定制，解决了"Qt 内部菜单无法在创建处定制"的问题。
// 常见用途包括：统一菜单圆角/阴影/透明度、设置弹出窗口类型以适配 Wayland/X11、修复多屏 DPI 下菜单位置错位等。
// 具体做什么，取决于 preparePopupWindow() 的实现。
class MenuPopupStyle final : public QObject {
  public:
    using QObject::QObject;

  protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        // Includes menus created by Qt, such as submenus and line edit menus.
        if (event->type() == QEvent::Polish) {
            if (auto *menu = qobject_cast<QMenu *>(watched))
                preparePopupWindow(*menu);
        }
        return false;
    }
};

} // namespace quesail::ui
