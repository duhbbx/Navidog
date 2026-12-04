#pragma once

#include <QFrame>
#include <QIcon>
#include <QList>
#include <QPair>
#include <QPointer>
#include <QTimer>
#include <functional>

class QVBoxLayout;

namespace navidog::ui {

class HoverDetails final : public QFrame {
public:
    enum class Placement { FollowCursor, Below };
    struct Content {
        QRect anchor;
        QIcon icon;
        QString title;
        QList<QPair<QString, QString>> rows;
    };
    using Resolve = std::function<Content(const QPoint&)>;

    HoverDetails(QWidget& surface, Placement placement, Resolve resolve);

protected:
    void paintEvent(QPaintEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    bool present(const Content& content, const QPoint& cursor);
    void positionCard(const QPoint& cursor);

    QWidget& surface_;
    Placement placement_;
    Resolve resolve_;
    QPointer<QWidget> window_;
    QRect anchor_;
    QVBoxLayout* layout_;
    QTimer expiry_;
};

} // namespace navidog::ui
