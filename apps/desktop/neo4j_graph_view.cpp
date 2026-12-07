#include "neo4j_graph_view.hpp"
#include <QGraphicsItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineF>
#include <QMap>
#include <QPainterPath>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <cmath>

namespace {
constexpr int maxNodes = 96, maxRelationships = 160, maxScannedRows = 250;
struct Graph {
    QMap<QString,QJsonObject> nodes,relationships;
    bool capped = false;
    void addNode(const QString &id,const QJsonObject &node) {
        if (id.isEmpty()) return;
        if (nodes.contains(id) && node.isEmpty()) return;
        if (!nodes.contains(id) && nodes.size() >= maxNodes) { capped = true; return; }
        nodes.insert(id,node);
    }
    void add(const QJsonObject &item) {
        const auto kind = item["kind"].toString();
        if (kind == "node") {
            addNode(item["id"].toString(),item);
        } else if (kind == "relationship") {
            const auto id = item["id"].toString();
            if (id.isEmpty() || relationships.contains(id)) return;
            if (relationships.size() >= maxRelationships) { capped = true; return; }
            const auto source = item["source"].toString(), target = item["target"].toString();
            addNode(source,{});
            addNode(target,{});
            if (nodes.contains(source) && nodes.contains(target)) relationships.insert(id,item);
        } else if (kind == "path") {
            for (const auto &node : item["nodes"].toArray()) {
                if (node.toObject()["kind"].toString() == "node") add(node.toObject());
            }
            for (const auto &relationship : item["relationships"].toArray()) {
                if (relationship.toObject()["kind"].toString() == "relationship") add(relationship.toObject());
            }
        }
    }
};
class GraphView final : public QGraphicsView {
public:
    explicit GraphView(QWidget *parent) : QGraphicsView(parent) {
        setRenderHint(QPainter::Antialiasing);
        setDragMode(ScrollHandDrag);
        setTransformationAnchor(AnchorUnderMouse);
        setObjectName("neo4jGraphView");
        setAccessibleName("查询结果关系图");
    }
protected:
    void wheelEvent(QWheelEvent *event) override {
        const auto factor = event->angleDelta().y() > 0 ? 1.15 : 1 / 1.15;
        const auto next = transform().m11()*factor;
        if (next > 0.2 && next < 4) scale(factor,factor);
        event->accept();
    }
};
QString tooltip(const QString &title,const QJsonObject &item) {
    auto result = title;
    const auto properties = item["properties"].toObject();
    if (!properties.isEmpty()) result += '\n' + QString::fromUtf8(QJsonDocument(properties).toJson(QJsonDocument::Indented));
    return "<pre>" + result.left(4096).toHtmlEscaped() + "</pre>";
}
}

QWidget *neo4jGraphView(const quesail::QueryResult &result,QWidget *parent) {
    QVector<int> columns;
    for (int i=0;i<result.columnTypes.size();++i) {
        const auto &type = result.columnTypes[i];
        if (type=="NODE" || type=="RELATIONSHIP" || type=="PATH") columns << i;
    }
    if (columns.isEmpty()) return nullptr;
    Graph graph;
    const int rows = qMin<qsizetype>(maxScannedRows,result.rows.size());
    for (int i=0;i<rows;++i)
        for (const auto column : columns) {
            const auto document = QJsonDocument::fromJson(result.rows[i].value(column).toString().toUtf8());
            if (document.isObject()) graph.add(document.object());
        }
    if (graph.nodes.isEmpty()) return nullptr;
    auto *page = new QWidget(parent);
    page->setObjectName("neo4jGraphResults");
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(6,6,6,6);
    auto *view = new GraphView(page);
    auto *scene = new QGraphicsScene(view);
    view->setScene(scene);
    layout->addWidget(view,1);
    auto summary = QString("%1 个节点 · %2 条关系").arg(graph.nodes.size()).arg(graph.relationships.size());
    if (graph.capped || rows<result.rows.size() || result.truncated || result.cellTruncated)
        summary += " · 结果已截断";
    summary += " · 滚轮缩放，拖动平移";
    layout->addWidget(new QLabel(summary,page));

    QMap<QString,QPointF> positions;
    constexpr qreal nodeRadius = 20;
    constexpr double fullTurn = 6.2831853071795864769;
    const auto radius = qMax(65.0, double(graph.nodes.size())*13);
    int i = 0;
    for (auto it=graph.nodes.cbegin();it!=graph.nodes.cend();++it,++i) {
        const auto theta = fullTurn*i/graph.nodes.size();
        positions.insert(it.key(),graph.nodes.size()==1 ? QPointF{} : QPointF(radius*std::cos(theta),radius*std::sin(theta)));
    }
    const auto color = view->palette().color(QPalette::Text);
    const QPen edgePen(QColor("#64748b"),1.6);
    for (auto it=graph.relationships.cbegin();it!=graph.relationships.cend();++it) {
        const auto &edge = it.value();
        const auto from = positions.value(edge["source"].toString());
        const auto to = positions.value(edge["target"].toString());
        const auto type = edge["type"].toString();
        const auto tip = tooltip(type + '\n' + it.key(),edge);
        QPointF labelAt;
        if (from == to) {
            QPainterPath loop(from+QPointF(-9,-17));
            loop.cubicTo(from+QPointF(-52,-67),from+QPointF(52,-67),from+QPointF(9,-17));
            scene->addPath(loop,edgePen)->setToolTip(tip);
            labelAt = from + QPointF(0,-60);
        } else {
            const QLineF line(from,to);
            const auto direction = (to-from)/line.length();
            const auto tail = from + direction*nodeRadius;
            const auto head = to - direction*nodeRadius;
            scene->addLine(QLineF(tail,head),edgePen)->setToolTip(tip);
            const QPointF side(-direction.y(),direction.x());
            QPolygonF arrow;
            arrow << head << head-direction*9+side*4 << head-direction*9-side*4;
            scene->addPolygon(arrow,Qt::NoPen,edgePen.color())->setToolTip(tip);
            labelAt = (tail+head)/2;
        }
        auto *label = scene->addSimpleText(type.left(28));
        label->setBrush(color);
        label->setPos(labelAt - QPointF(label->boundingRect().width()/2,18));
        label->setToolTip(tip);
    }
    for (auto it=graph.nodes.cbegin();it!=graph.nodes.cend();++it) {
        const auto at = positions.value(it.key());
        QStringList labels;
        for (const auto &label : it.value()["labels"].toArray()) labels << label.toString();
        const auto name = it.value()["properties"].toObject()["name"].toString();
        const auto title = !name.isEmpty() ? name : labels.isEmpty() ? QString("节点") : labels.join(" · ");
        const auto tip = tooltip(title+'\n'+it.key(),it.value());
        auto *circle = scene->addEllipse(QRectF(at-QPointF(nodeRadius,nodeRadius),QSizeF(2*nodeRadius,2*nodeRadius)),
                                        QPen(QColor("#0e7490"),1.8),QColor("#dff6fa"));
        circle->setToolTip(tip);
        auto *text = scene->addSimpleText(title.left(24));
        text->setBrush(color);
        text->setPos(at+QPointF(-text->boundingRect().width()/2,nodeRadius+3));
        text->setToolTip(tip);
    }
    scene->setSceneRect(scene->itemsBoundingRect().adjusted(-35,-35,35,35));
    return page;
}
