#pragma once

#include "quesail/er_model.hpp"
#include <QSet>
#include <QWidget>
#include <functional>
#include <optional>

class QImage;

namespace quesail::ui::er {
struct CardAnnotations {
    int table;
    QRectF tableNote;
    qreal fieldsTop;
    qreal contentBottom;
};
QImage groupImage(const quesail::er::Project&, const quesail::er::Graph&,
                  const quesail::er::Arrangement&, const quesail::er::SpatialIndex&,
                  const quesail::er::Group&);

class Canvas final : public QWidget {
public:
    explicit Canvas(QWidget* parent = nullptr);
    void reset(const quesail::er::Project&, const quesail::er::Graph&, quesail::er::Arrangement,
               quesail::er::SpatialIndex, bool keepCardState = false);
    void select(int table, bool locate);
    void fit();
    void zoom(qreal factor);
    bool canShowAnnotations() const;
    bool annotationsVisible() const;
    void setAnnotationsVisible(bool visible);
    const quesail::er::Arrangement& arrangement() const { return expanded_ ? expanded_->scene : arrangement_; }
    std::function<void(int)> selected;
    std::function<void(int)> opened;
    std::function<void(int,const QPointF&)> moved;
    std::function<void(qreal)> zoomed;
    std::function<void()> annotationStateChanged;
protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void mouseDoubleClickEvent(QMouseEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
private:
    const quesail::er::Project* project_ = nullptr;
    const quesail::er::Graph* graph_ = nullptr;
    quesail::er::Arrangement arrangement_;
    quesail::er::SpatialIndex index_;
    struct ExpandedLayout {
        quesail::er::Arrangement scene;
        quesail::er::SpatialIndex index;
        QHash<int,CardAnnotations> annotations;
    };
    std::optional<ExpandedLayout> expanded_;
    QSet<quesail::er::EntityId> expandedFields_;
    bool showComments_ = false;
    QHash<int, QVector<QPointF>> routes_;
    QPointF origin_, anchor_, draggingStart_, last_;
    qreal scale_ = 1;
    int selection_ = -1, dragging_ = -1;
    int pressedCard_ = -1, pendingOpen_ = -1;
    bool pan_ = false, dragged_ = false, fitted_ = true;
    QPointF world(const QPointF&) const;
    int hit(const QPointF&) const;
    bool hitsFieldsLink(int table, const QPointF& point) const;
    void rebuildExpandedLayout(int anchorTable = -1);
    void zoomAt(qreal factor, const QPointF&);
};
}
