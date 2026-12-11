#pragma once
#include "popup_surface.hpp"
#include "quesail/database_types.hpp"
#include "quick_action_icons.hpp"
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProxyStyle>
#include <QPushButton>
#include <QRadioButton>
#include <QResizeEvent>
#include <QScreen>
#include <QShowEvent>
#include <QSpinBox>
#include <QStyleFactory>
#include <QStyleOption>
#include <QStyledItemDelegate>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <functional>
#include <utility>
class QSortFilterProxyModel;
class QStandardItemModel;

// Native Qt controls, central theme and consistent defaults. No browser runtime.
namespace quesail::ui {
// Non-activating hint placement shared by editor completion and diagnostics.
// Keep the entire caret line clear, including when Qt flips a popup upwards.
inline bool placeEditorHint(QWidget *hint, const QRect &caret, int gap) {
    auto *screen = QGuiApplication::screenAt(caret.center());
    if (!screen)
        screen = QGuiApplication::primaryScreen();
    if (!screen)
        return false;
    const auto available = screen->availableGeometry().adjusted(8, 8, -8, -8);
    const int below = qMax(0, available.bottom() - caret.bottom() - gap);
    const int above = qMax(0, caret.top() - gap - available.top());
    const bool down = below >= hint->height() || below >= above;
    const int room = down ? below : above;
    if (room < 28) {
        hint->hide();
        return false;
    }
    hint->resize(qMin(hint->width(), available.width()), qMin(hint->height(), room));
    const int x = qBound(available.left(), caret.left(), qMax(available.left(), available.right() - hint->width() + 1));
    const int y = down ? caret.bottom() + gap + 1 : caret.top() - gap - hint->height();
    hint->move(x, y);
    return true;
}
class DiagnosticCard final : public PopupSurface {
    QLabel *title_, *body_, *footer_;
    QTimer expiry_;
    QString fullMessage_;

public:
    explicit DiagnosticCard(QWidget *owner) : PopupSurface(owner, Qt::Tool | Qt::WindowDoesNotAcceptFocus) {
        setObjectName("sqlDiagnosticCard");
        setFocusPolicy(Qt::NoFocus);
        setAttribute(Qt::WA_ShowWithoutActivating);
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(15, 12, 15, 11);
        layout->setSpacing(7);
        title_ = new QLabel(this);
        title_->setObjectName("diagnosticCardTitle");
        body_ = new QLabel(this);
        body_->setObjectName("diagnosticCardBody");
        body_->setWordWrap(true);
        footer_ = new QLabel(this);
        footer_->setObjectName("diagnosticCardFooter");
        footer_->setWordWrap(true);
        for (auto *label : {title_, body_, footer_}) {
            label->setTextFormat(Qt::PlainText);
            layout->addWidget(label);
        }
        body_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        auto *copy = new QPushButton("复制详情", this);
        copy->setObjectName("copySqlDiagnostic");
        copy->setFocusPolicy(Qt::NoFocus);
        layout->addWidget(copy, 0, Qt::AlignRight);
        connect(copy, &QPushButton::clicked, this, [this] { QApplication::clipboard()->setText(fullMessage_); });
        setStyleSheet("QLabel{background:transparent;border:0;color:#263b50;font-size:12px;}"
                      "QLabel#diagnosticCardTitle{font-size:13px;font-weight:600;}"
                      "QLabel#diagnosticCardFooter{color:#718095;font-size:11px;}");
        expiry_.setSingleShot(true);
        connect(&expiry_, &QTimer::timeout, this, &QWidget::hide);
    }
    void present(const QString &title, const QString &body, const QString &footer, bool error, const QRect &caret) {
        title_->setText((error ? QString::fromUtf8("●  ") : QString::fromUtf8("ℹ  ")) + title);
        title_->setStyleSheet(error ? "color:#c03948" : "color:#a56a24");
        fullMessage_ = body.left(32768);
        body_->setText(body.size() <= 1600 ? body : body.left(1600) + "…");
        footer_->setText(footer);
        auto *screen = QGuiApplication::screenAt(caret.center());
        const int width = qMax(160, qMin(440, screen ? screen->availableGeometry().width() - 32 : 440));
        setFixedWidth(width);
        adjustSize();
        if (placeEditorHint(this, caret, 10)) {
            show();
            expiry_.start(12000);
        }
    }
    void leaveEditor() {
        if (isVisible() && !underMouse())
            expiry_.start(450);
    }

protected:
    bool event(QEvent *event) override {
        if (event->type() == QEvent::Enter)
            expiry_.stop();
        if (event->type() == QEvent::Leave)
            expiry_.start(450);
        return QFrame::event(event);
    }
};
inline QIcon databaseIcon(quesail::DatabaseKind kind) {
    using K = quesail::DatabaseKind;
    if (kind == K::Ssh)
        return quickActionIcon(QuickActionIcon::Terminal);
    auto artwork = quesail::databaseKindKey(kind);
    switch (kind) {
    case K::CustomJdbc:
        artwork = "jdbcx";
        break;
    case K::CustomMySql:
        artwork = "mysql";
        break;
    case K::IvorySql:
    case K::CustomPostgres:
        artwork = "postgres";
        break;
    case K::Doltgres:
        artwork = "dolt";
        break;
    case K::PolarDbX:
    case K::PolarDbXStandard:
        artwork = "polardb";
        break;
    case K::HsqlDb:
    case K::Derby:
        artwork = "jdbcx";
        break;
    case K::H2Legacy:
        artwork = "h2";
        break;
    case K::DatabricksSql:
        artwork = "databricks";
        break;
    case K::SapHana:
        artwork = "saphana";
        break;
    case K::Kylin:
        artwork = "apache-kylin";
        break;
    case K::GBase8a:
    case K::GBase8s:
    case K::GBase8c:
        artwork = "gbase";
        break;
    case K::XuguDb:
        artwork = "xugu";
        break;
    case K::Inceptor:
        artwork = "transwarp-inceptor";
        break;
    case K::ArgoDb:
        artwork = "hive";
        break;
    case K::InfluxDb3:
        artwork = "influxdb";
        break;
    case K::Cache:
        artwork = "iris";
        break;
    case K::SparkSql:
        artwork = "spark-logo";
        break;
    case K::Ignite2:
    case K::Ignite3:
        artwork = "apache-ignite";
        break;
    case K::NebulaGraph:
        artwork = "nebula";
        break;
    case K::SpannerPostgres:
        artwork = "spanner";
        break;
    case K::PrestoSql:
        artwork = "presto";
        break;
    case K::EtcdV2:
        artwork = "etcd";
        break;
    case K::PolarDbMySql:
    case K::PolarDbPostgres:
        artwork = "polardb";
        break;
    case K::OceanBaseOracle:
        artwork = "oceanbase";
        break;
    case K::Dameng:
        artwork = "dm";
        break;
    default:
        break;
    }
    const auto resource = ":/database-icons/" + artwork + ".png";
    if (QFile::exists(resource))
        return QIcon(resource);

    QColor color;
    QString label;
    switch (kind) {
    case K::MySQL:
        color = QColor("#388db3");
        label = "M";
        break;
    case K::MariaDB:
        color = QColor("#86634b");
        label = "m";
        break;
    case K::PostgreSQL:
        color = QColor("#426c97");
        label = "P";
        break;
    case K::Oracle:
        color = QColor("#cf5553");
        label = "O";
        break;
    case K::SQLServer:
        color = QColor("#9c5b63");
        label = "T";
        break;
    case K::SQLite:
        color = QColor("#459bb9");
        label = "S";
        break;
    case K::Dameng:
        color = QColor("#287e81");
        label = "DM";
        break;
    case K::TiDB:
        color = QColor("#986346");
        label = "Ti";
        break;
    case K::OceanBaseOracle:
    case K::OceanBase:
        color = QColor("#7469ad");
        label = "B";
        break;
    default:
        color = QColor("#748491");
        label = "?";
        break;
    }
    QPixmap pixmap(64, 64);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    p.scale(2, 2);
    p.setPen(QPen(color.darker(120), 1));
    p.setBrush(color.lighter(155));
    p.drawRect(QRectF(5, 8, 22, 17));
    p.drawEllipse(QRectF(5, 20, 22, 9));
    p.setBrush(color);
    p.drawEllipse(QRectF(5, 4, 22, 10));
    p.setPen(color.darker(170));
    p.setFont(QFont("Arial", 11, QFont::Bold));
    p.drawText(QRectF(5, 11, 22, 17), Qt::AlignCenter, label);
    return QIcon(pixmap);
}

// Connection pickers retain the native combo box icon slot and menu layout.
inline QIcon connectionListIcon(quesail::DatabaseKind kind) {
    static QHash<int, QIcon> icons;
    const auto key = static_cast<int>(kind);
    const auto existing = icons.constFind(key);
    if (existing != icons.cend())
        return existing.value();
    const auto artwork = databaseIcon(kind).pixmap(128, 128);
    const int margin = qMin(artwork.width(), artwork.height()) / 16;
    const QIcon icon(artwork.copy(artwork.rect().adjusted(margin, margin, -margin, -margin)));
    icons.insert(key, icon);
    return icon;
}

class EnlargedItemIconDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        QStyleOptionViewItem item(option);
        initStyleOption(&item, index);
        const auto *style = item.widget ? item.widget->style() : QApplication::style();
        const auto decoration = style->subElementRect(QStyle::SE_ItemViewItemDecoration, &item, item.widget);
        if (item.icon.isNull() || decoration.isEmpty()) {
            paintItemContents(painter, *style, item, index);
            return;
        }
        const auto text = style->subElementRect(QStyle::SE_ItemViewItemText, &item, item.widget);
        const auto artwork = artworkForPainting(item, index);
        static const QIcon emptyIcon = [] {
            QPixmap pixmap(64, 64);
            pixmap.fill(Qt::transparent);
            return QIcon(pixmap);
        }();
        item.icon = emptyIcon;
        paintItemContents(painter, *style, item, index);

        auto clip = item.rect;
        if (!item.text.isEmpty() && !text.isEmpty()) {
            if (decoration.right() < text.left())
                clip.setRight(text.left() - 1);
            else if (decoration.left() > text.right())
                clip.setLeft(text.right() + 1);
        }
        const auto mode = !(item.state & QStyle::State_Enabled)   ? QIcon::Disabled
                          : (item.state & QStyle::State_Selected) ? QIcon::Selected
                                                                  : QIcon::Normal;
        const auto state = item.state & QStyle::State_Open ? QIcon::On : QIcon::Off;
        painter->save();
        painter->setClipRect(clip, Qt::IntersectClip);
        artwork.paint(painter, artworkRect(decoration), Qt::AlignCenter, mode, state);
        painter->restore();
    }

protected:
    virtual void paintItemContents(QPainter *painter, const QStyle &style, const QStyleOptionViewItem &option,
                                   const QModelIndex &) const {
        style.drawControl(QStyle::CE_ItemViewItem, &option, painter, option.widget);
    }

    virtual QRect artworkRect(const QRect &decoration) const { return decoration.adjusted(-2, -2, 2, 2); }

    virtual QIcon artworkForPainting(const QStyleOptionViewItem &item, const QModelIndex &) const { return item.icon; }
};
#ifdef Q_OS_MACOS
bool showNativeContextMenu(QMenu *, QWidget *, const QPoint &);
#endif
inline QIcon objectIcon(const QString &kind, bool expandable = false) {
    using Icon = QuickActionIcon;
    static const QHash<QString, Icon> glyphs{{"connection", Icon::Plug},
                                             {"database", Icon::Database},
                                             {"schema", Icon::Folder},
                                             {"table", Icon::Tables},
                                             {"tables", Icon::Tables},
                                             {"newTable", Icon::NewTable},
                                             {"alterTable", Icon::EditTable},
                                             {"view", Icon::Views},
                                             {"views", Icon::Views},
                                             {"materializedView", Icon::Views},
                                             {"materializedViews", Icon::Views},
                                             {"function", Icon::Functions},
                                             {"functions", Icon::Functions},
                                             {"procedure", Icon::Procedures},
                                             {"procedures", Icon::Procedures},
                                             {"query", Icon::Query},
                                             {"refresh", Icon::Refresh},
                                             {"column", Icon::Columns},
                                             {"index", Icon::Key},
                                             {"indexes", Icon::Key},
                                             {"primaryKey", Icon::Key},
                                             {"uniqueKey", Icon::Key},
                                             {"redisKey", Icon::Key},
                                             {"redisKeys", Icon::Key},
                                             {"keys", Icon::Key},
                                             {"foreignKey", Icon::Link},
                                             {"foreignKeys", Icon::Link},
                                             {"check", Icon::Check},
                                             {"checks", Icon::Check},
                                             {"trigger", Icon::Automation},
                                             {"triggers", Icon::Automation},
                                             {"columns", Icon::Columns},
                                             {"parameter", Icon::Settings},
                                             {"parameters", Icon::Settings},
                                             {"package", Icon::Functions},
                                             {"packages", Icon::Functions},
                                             {"packageSpec", Icon::Functions},
                                             {"packageBody", Icon::Procedures},
                                             {"sequence", Icon::Sequence},
                                             {"sequences", Icon::Sequence},
                                             {"querySnippets", Icon::Query},
                                             {"querySnippet", Icon::Document},
                                             {"snippetGroup", Icon::Folder},
                                             {"tableGroup", Icon::Folder},
                                             {"users", Icon::Users},
                                             {"events", Icon::Events},
                                             {"event", Icon::Events},
                                             {"mongoCollection", Icon::Tables},
                                             {"mongoCollections", Icon::Tables},
                                             {"constraints", Icon::Check},
                                             {"vectorDatabase", Icon::Database},
                                             {"vectorCollection", Icon::Tables},
                                             {"vectorField", Icon::Columns},
                                             {"vectorIndex", Icon::Key},
                                             {"vectorPartition", Icon::Folder},
                                             {"vectorAlias", Icon::Link},
                                             {"vectorTenant", Icon::Users},
                                             {"vectorPropertyIndex", Icon::Key},
                                             {"hivePartition", Icon::Tables},
                                             {"hivePartitions", Icon::Tables},
                                             {"tdChildren", Icon::Tables},
                                             {"tdStables", Icon::Tables},
                                             {"iotdbDevice", Icon::Network},
                                             {"iotdbDevices", Icon::Network},
                                             {"iotdbMeasurements", Icon::Bi},
                                             {"neoLabel", Icon::Network},
                                             {"neoLabels", Icon::Network},
                                             {"neoType", Icon::Link},
                                             {"neoTypes", Icon::Link},
                                             {"nebulaSpace", Icon::Network},
                                             {"nebulaTag", Icon::Network},
                                             {"nebulaTags", Icon::Network},
                                             {"nebulaEdge", Icon::Link},
                                             {"nebulaEdges", Icon::Link},
                                             {"etcdDirectory", Icon::Folder},
                                             {"etcdKey", Icon::Key},
                                             {"etcdKeys", Icon::Key},
                                             {"consulKeys", Icon::Key},
                                             {"consulKey", Icon::Key},
                                             {"consulPrefix", Icon::Folder},
                                             {"nacosNamespaces", Icon::Folder},
                                             {"nacosNamespace", Icon::Folder},
                                             {"nacosConfig", Icon::Document},
                                             {"consulAcl", Icon::Protection},
                                             {"consulToken", Icon::Key},
                                             {"consulTokens", Icon::Key},
                                             {"consulRole", Icon::Users},
                                             {"consulRoles", Icon::Users},
                                             {"consulPolicy", Icon::Document},
                                             {"consulPolicies", Icon::Document},
                                             {"etcdStatus", Icon::Bi},
                                             {"zooNode", Icon::Network},
                                             {"zooStatus", Icon::Bi},
                                             {"nativeWireInfo", Icon::Plug},
                                             {"kafkaBrokers", Icon::Network},
                                             {"kafkaGroup", Icon::Users},
                                             {"kafkaGroups", Icon::Users},
                                             {"kafkaPartition", Icon::Tables},
                                             {"kafkaTopic", Icon::Message},
                                             {"kafkaTopics", Icon::Message},
                                             {"pulsarTenants", Icon::Users},
                                             {"pulsarTenant", Icon::Users},
                                             {"pulsarNamespace", Icon::Folder},
                                             {"pulsarTopic", Icon::Message},
                                             {"pulsarTopics", Icon::Message},
                                             {"pulsarPartitions", Icon::Tables},
                                             {"pulsarPartition", Icon::Tables},
                                             {"pulsarSubscriptions", Icon::Users},
                                             {"pulsarSubscription", Icon::Users},
                                             {"rocketQueue", Icon::Message},
                                             {"rabbitConsumers", Icon::Users},
                                             {"rocketBrokers", Icon::Network},
                                             {"rocketGroup", Icon::Users},
                                             {"rocketGroups", Icon::Users},
                                             {"rocketTopic", Icon::Message},
                                             {"rocketTopics", Icon::Message},
                                             {"rocketQueues", Icon::Sequence},
                                             {"rocketOffsets", Icon::Sequence},
                                             {"salesforceObjects", Icon::Tables},
                                             {"salesforceObject", Icon::Tables},
                                             {"salesforceField", Icon::Columns},
                                             {"mqttTopics", Icon::Message},
                                             {"mqttTopic", Icon::Message},
                                             {"pubSubTopic", Icon::Message},
                                             {"pubSubSubscription", Icon::Message},
                                             {"serviceBusQueue", Icon::Message},
                                             {"sqsQueue", Icon::Message},
                                             {"artemisQueue", Icon::Message},
                                             {"artemisAddress", Icon::Message},
                                             {"natsInfo", Icon::Info},
                                             {"natsStream", Icon::Message},
                                             {"natsConsumer", Icon::Message},
                                             {"rabbitQueue", Icon::Message},
                                             {"rabbitQueues", Icon::Message},
                                             {"rabbitBindings", Icon::Link},
                                             {"rabbitExchange", Icon::Compare},
                                             {"rabbitExchanges", Icon::Compare},
                                             {"rabbitOverview", Icon::Bi},
                                             {"rabbitVhost", Icon::Network},
                                             {"rabbitVhosts", Icon::Network}};
    const auto glyph = glyphs.constFind(kind);
    return quickActionIcon(glyph != glyphs.cend() ? *glyph : expandable ? Icon::Folder : Icon::Document, false);
}
inline void setActionIcon(QAction *action, QuickActionIcon icon) {
    action->setIcon(quickActionIcon(icon, false));
    action->setIconVisibleInMenu(true);
}
template <class... Args> QAction *addIconAction(QMenu &menu, QuickActionIcon icon, Args &&...args) {
    auto *action = menu.addAction(std::forward<Args>(args)...);
    setActionIcon(action, icon);
    return action;
}
inline QMenu *addIconMenu(QMenu &menu, QuickActionIcon icon, const QString &title) {
    auto *submenu = menu.addMenu(title);
    setActionIcon(submenu->menuAction(), icon);
    return submenu;
}
inline void setTextMenuIcons(QMenu &menu) {
    using Icon = QuickActionIcon;
    static const QHash<QString, Icon> icons{{"edit-undo", Icon::Undo},       {"edit-redo", Icon::Redo},
                                            {"edit-cut", Icon::Cut},         {"edit-copy", Icon::Copy},
                                            {"edit-paste", Icon::Paste},     {"edit-delete", Icon::Remove},
                                            {"select-all", Icon::SelectAll}, {"edit-select-all", Icon::SelectAll}};
    for (auto *action : menu.actions()) {
        const auto icon = icons.constFind(action->objectName());
        if (icon != icons.cend())
            setActionIcon(action, *icon);
    }
}
inline void setButtonIcon(QToolButton *button, QuickActionIcon icon, const QColor &foreground = {}) {
    button->setIcon(quickActionIcon(icon, false, foreground));
    button->setIconSize(QSize(15, 15));
    // Qt 会在带文字按钮的 sizeHint 里给文字加两个空格的宽度。
    // 图标和文字从起始边绘制时，这段留白落在文字末端，从左到右排列时在右侧。
    button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
}
class Button : public QToolButton {
public:
    Button(const QString &text, const QString &name = {}, QWidget *parent = nullptr) : QToolButton(parent) {
        setText(text);
        setObjectName(name);
        setCursor(Qt::PointingHandCursor);
        setToolButtonStyle(Qt::ToolButtonTextOnly);
    }
    Button(const QString &text, const QString &name, QuickActionIcon icon, QWidget *parent = nullptr)
        : Button(text, name, parent) {
        setButtonIcon(this, icon);
    }

    QSize sizeHint() const override {
        auto hint = QToolButton::sizeHint();
        QStyleOptionToolButton option;
        initStyleOption(&option);
        const auto reserved =
            QStyleOptionToolButton::HasMenu | QStyleOptionToolButton::MenuButtonPopup | QStyleOptionToolButton::Arrow;
        if (option.toolButtonStyle == Qt::ToolButtonTextBesideIcon && !option.icon.isNull() && !option.text.isEmpty() &&
            !(option.features & reserved)) {
            // 扣除 Qt 在文字末端多计的两个空格，保留样式表定义的内边距和最小宽度。
            const int extra = 2 * option.fontMetrics.horizontalAdvance(QLatin1Char(' '));
            hint.setWidth(qMax(minimumWidth(), hint.width() - extra));
        }
        return hint;
    }
};
class ToolbarMenu final : public QMenu {
public:
    explicit ToolbarMenu(QToolButton *anchor, Qt::AlignmentFlag alignment)
        : QMenu(anchor), anchor_(anchor), alignment_(alignment) {
        setObjectName("toolbarPopup");
        setSeparatorsCollapsible(true);
    }

protected:
    void showEvent(QShowEvent *event) override {
        QMenu::showEvent(event);
        if (!anchor_->isVisible())
            return; // Qt places nested menus opened from overflow.
        const auto anchor = QRect(anchor_->mapToGlobal(QPoint{}), anchor_->size());
        const auto *display = QGuiApplication::screenAt(anchor.center());
        if (!display)
            return;
        const auto screen = display->availableGeometry().adjusted(4, 4, -4, -4);
        constexpr int gap = 4;
        const int left = alignment_ == Qt::AlignRight ? anchor.right() + 1 - width() : anchor.left();
        const int below = anchor.bottom() + 1 + gap;
        const int above = anchor.top() - height() - gap;
        const int top = below + height() > screen.bottom() + 1 && above >= screen.top() ? above : below;
        move(qBound(screen.left(), left, qMax(screen.left(), screen.right() + 1 - width())),
             qBound(screen.top(), top, qMax(screen.top(), screen.bottom() + 1 - height())));
    }

private:
    QToolButton *anchor_;
    Qt::AlignmentFlag alignment_;
};
inline QMenu *attachToolbarMenu(QToolButton *button, Qt::AlignmentFlag alignment = Qt::AlignLeft) {
    button->setProperty("toolbarMenu", true);
    auto *menu = new ToolbarMenu(button, alignment);
    button->setMenu(menu);
    button->setPopupMode(QToolButton::InstantPopup);
    return menu;
}
inline void compactToolbarRow(QHBoxLayout *row, int top = 2, int bottom = 2, int sides = 4) {
    // 整行内容距离工具栏四周的外边距，顺序为左、上、右、下。
    row->setContentsMargins(sides, top, sides, bottom);
    // 相邻控件边框之间的间隙。按钮本身的内边距由 applyTheme 中的 padding 控制。
    row->setSpacing(1);
    if (auto *toolbar = row->parentWidget())
        toolbar->setProperty("compactToolbar", true);
}
// Compact command row with reachable overflow actions at narrow window sizes.
class OverflowStrip : public QWidget {
    QHBoxLayout *row_;
    Button *more_;
    QMenu *menu_;
    QList<QToolButton *> buttons_;
    QWidget *status_ = nullptr;
    bool pending_ = false;
    void schedule() {
        if (pending_)
            return;
        pending_ = true;
        QTimer::singleShot(0, this, [this] {
            pending_ = false;
            fit();
        });
    }
    void fit() {
        if (buttons_.isEmpty())
            return;
        const auto margins = row_->contentsMargins();
        const int gap = row_->spacing();
        const int available = width() - margins.left() - margins.right() + gap;
        int needed = status_ ? qMin(180, status_->sizeHint().width()) + gap : 0;
        for (int i = 0; i < row_->count(); ++i) {
            auto *widget = row_->itemAt(i)->widget();
            if (widget && widget != more_ && widget != status_ && !widget->isHidden() &&
                !buttons_.contains(qobject_cast<QToolButton *>(widget)))
                needed += qMax(widget->sizeHint().width(), widget->minimumWidth()) + gap;
        }
        QList<QToolButton *> eligible;
        for (auto *button : buttons_) {
            if (button->property("overflowExcluded").toBool()) {
                button->hide();
                continue;
            }
            eligible.append(button);
            needed += button->sizeHint().width() + gap;
        }
        int visible = eligible.size();
        if (visible && needed > available) {
            needed += more_->sizeHint().width() + gap;
            while (visible && needed > available)
                needed -= eligible[--visible]->sizeHint().width() + gap;
        }
        for (int i = 0; i < eligible.size(); ++i)
            eligible[i]->setVisible(i < visible);
        if (status_) {
            status_->setMaximumWidth(180);
            status_->setVisible(needed <= available);
        }
        more_->setVisible(visible < eligible.size());
    }

protected:
    void resizeEvent(QResizeEvent *e) override {
        QWidget::resizeEvent(e);
        schedule();
    }
    bool event(QEvent *e) override {
        if (e->type() == QEvent::LayoutRequest)
            schedule();
        return QWidget::event(e);
    }

public:
    explicit OverflowStrip(QWidget *parent = nullptr) : QWidget(parent) {
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        row_ = new QHBoxLayout(this);
        row_->setSizeConstraint(QLayout::SetNoConstraint);
        compactToolbarRow(row_);
        more_ = new Button("更多", "queryToolbarMore", this);
        menu_ = attachToolbarMenu(more_, Qt::AlignRight);
        more_->hide();
        connect(menu_, &QMenu::aboutToShow, this, [this] {
            menu_->clear();
            for (auto *button : buttons_)
                if (button->isHidden() && !button->property("overflowExcluded").toBool()) {
                    auto *action = button->menu() ? menu_->addMenu(button->menu()) : menu_->addAction(button->text());
                    action->setText(button->text());
                    action->setIcon(button->icon());
                    action->setIconVisibleInMenu(true);
                    action->setEnabled(button->isEnabled());
                    action->setToolTip(button->toolTip());
                    if (!button->menu()) {
                        action->setCheckable(button->isCheckable());
                        action->setChecked(button->isChecked());
                        if (button->isChecked())
                            setActionIcon(action, QuickActionIcon::Check);
                        QPointer<QToolButton> target(button);
                        connect(action, &QAction::triggered, this, [target] {
                            if (target)
                                target->click();
                        });
                    }
                }
        });
    }
    QHBoxLayout *row() const { return row_; }
    void complete(QList<QToolButton *> buttons, QWidget *status = nullptr) {
        buttons_ = std::move(buttons);
        status_ = status;
        if (status_)
            status_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        row_->addWidget(more_);
        schedule();
    }
    QSize minimumSizeHint() const override { return {100, QWidget::minimumSizeHint().height()}; }
};
class CategoryList : public QListWidget {
public:
    explicit CategoryList(QWidget *parent = nullptr) : QListWidget(parent) {
        setSelectionMode(QAbstractItemView::SingleSelection);
        setUniformItemSizes(true);
        setStyleSheet("QListWidget { border: 1px solid #d3dbe3; background: #f3f6f9; } QListWidget::item { padding: "
                      "12px 10px; } QListWidget::item:selected { background: #d9e9f7; color: #234d70; }");
    }
};
class TextInput : public QLineEdit {
public:
    using QLineEdit::QLineEdit;
};
class MultiLineInput : public QPlainTextEdit {
public:
    explicit MultiLineInput(QWidget *parent = nullptr) : QPlainTextEdit(parent) {
        setStyleSheet("QPlainTextEdit { background:#fff; border:1px solid #b7c6d5; "
                      "border-radius:4px; padding:5px 7px; } "
                      "QPlainTextEdit:focus { border-color:#2473aa; }");
    }
};
class Select : public QComboBox {
public:
    explicit Select(QWidget *parent = nullptr);
    void enableTextFilter();
    void showPopup() override;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void paintEvent(QPaintEvent *event) override {
        QStyleOptionComboBox option;
        initStyleOption(&option);
        if (property("elideCurrentText").toBool() && !isEditable()) {
            QPainter painter(this);
            style()->drawComplexControl(QStyle::CC_ComboBox, &option, &painter, this);
            const auto label =
                style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxEditField, this);
            const int iconWidth = option.currentIcon.isNull() ? 0 : option.iconSize.width() + 4;
            option.currentText =
                fontMetrics().elidedText(option.currentText, Qt::ElideRight, qMax(0, label.width() - iconWidth - 2));
            style()->drawControl(QStyle::CE_ComboBoxLabel, &option, &painter, this);
        } else {
            QComboBox::paintEvent(event);
        }
        const auto rect = style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxArrow, this);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(
            QPen(isEnabled() ? QColor("#52677d") : QColor("#a1adba"), 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        auto c = QRectF(rect).center();
        QPolygonF points;
        points << QPointF(c.x() - 3.5, c.y() - 1.5) << QPointF(c.x(), c.y() + 2) << QPointF(c.x() + 3.5, c.y() - 1.5);
        painter.drawPolyline(points);
    }
};
class ContextSelect : public Select {
public:
    enum class View { List, Tree };
    explicit ContextSelect(QWidget *parent = nullptr, View view = View::List);

    std::function<void()> opening;
    void setSearchPlaceholder(const QString &text);
    void setNamesCopyable(bool copyable);
    void addTreeItem(const QIcon &, const QString &label, const QString &path, const QString &id,
                     const QString &parentId, const QString &detail = {}, bool showIcon = true);
    void setGroupedPopupFooter(QWidget *footer);
    QSize sizeHint() const override;
    void refreshDisplay();
    void showPopup() override;
    void hidePopup() override;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    void updatePopupModel();
    void refreshLabel();
    void layoutPopup(bool fitWidth = true);
    void selectRow(const QModelIndex &index);

    QFrame *popup_;
    QLineEdit *search_;
    QAbstractItemView *options_;
    QTreeView *tree_;
    QStandardItemModel *treeModel_;
    QLabel *empty_;
    QSortFilterProxyModel *filter_;
    QWidget *footer_ = nullptr;
};
class DecimalInput : public QDoubleSpinBox {
public:
    using QDoubleSpinBox::QDoubleSpinBox;
};
class NumberInput : public QSpinBox {
public:
    using QSpinBox::QSpinBox;
};
class CheckBox : public QCheckBox {
public:
    using QCheckBox::QCheckBox;
};
class RadioButton : public QRadioButton {
public:
    using QRadioButton::QRadioButton;
};
class PushButton : public QPushButton {
public:
    using QPushButton::QPushButton;
};
class Dialog : public QDialog {
public:
    explicit Dialog(QWidget *parent = nullptr) : QDialog(parent) { setMinimumWidth(490); }
};
class DatabaseErrorDialog final : public Dialog {
    QPlainTextEdit *details_;

public:
    explicit DatabaseErrorDialog(QWidget *parent) : Dialog(parent) {
        setObjectName("databaseErrorDialog");
        setWindowModality(Qt::NonModal);
        resize(650, 290);

        auto *layout = new QVBoxLayout(this);
        details_ = new QPlainTextEdit(this);
        details_->setObjectName("databaseErrorDetails");
        details_->setAccessibleName("错误详情");
        details_->setReadOnly(true);
        details_->setLineWrapMode(QPlainTextEdit::WidgetWidth);
        layout->addWidget(details_, 1);

        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok, this);
        buttons->button(QDialogButtonBox::Ok)->setText("确定");
        auto *copy = new PushButton("复制完整错误", this);
        copy->setObjectName("copyDatabaseError");
        buttons->addButton(copy, QDialogButtonBox::ActionRole);
        layout->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(this, &QDialog::finished, details_, &QPlainTextEdit::clear);
        connect(copy, &QPushButton::clicked, this,
                [this] { QApplication::clipboard()->setText(details_->toPlainText()); });
    }

    void setError(const QString &title, const QString &detail) {
        setWindowTitle(title);
        details_->setPlainText(detail);
        details_->moveCursor(QTextCursor::Start);
    }
};
class FormButtons : public QDialogButtonBox {
public:
    explicit FormButtons(QWidget *parent = nullptr) : QDialogButtonBox(Save | Cancel, parent) {
        button(Save)->setText("保存");
        button(Save)->setDefault(true);
        button(Save)->setProperty("primary", true);
        button(Cancel)->setText("取消");
    }
};
class ContextMenu : public QMenu {
public:
    explicit ContextMenu(QWidget *parent = nullptr) : QMenu(parent) {
        setMinimumWidth(200);
        setSeparatorsCollapsible(true);
        setToolTipsVisible(false);
    }
    void execAt(const QPoint &globalPosition, QWidget *anchor, bool fitScreen = false) {
        auto position = globalPosition;
        bool useColumns = false;
        if (fitScreen) {
            const auto *screen = QGuiApplication::screenAt(position);
            if (!screen && anchor)
                screen = anchor->screen();
            if (screen) {
                const auto available = screen->availableGeometry().adjusted(4, 4, -4, -4);
                const auto preferred = sizeHint();
                useColumns = preferred.height() > available.height() || actions().size() * 22 > available.height();
                if (useColumns) {
                    auto *columnStyle = new ColumnStyle;
                    columnStyle->setParent(this);
                    setStyle(columnStyle);
                }
                const auto menuSize = sizeHint();
                position.setX(qBound(available.left(), position.x(),
                                     qMax(available.left(), available.right() - menuSize.width() + 1)));
                position.setY(qBound(available.top(), position.y(),
                                     qMax(available.top(), available.bottom() - menuSize.height() + 1)));
            }
        }
#ifdef Q_OS_MACOS
        if (!useColumns && QGuiApplication::platformName() == "cocoa" && showNativeContextMenu(this, anchor, position))
            return;
#else
        Q_UNUSED(useColumns);
#endif
        exec(position);
    }

private:
    class ColumnStyle final : public QProxyStyle {
    public:
        ColumnStyle() : QProxyStyle(QStyleFactory::create("Fusion")) {}
        int styleHint(StyleHint hint, const QStyleOption *option, const QWidget *widget,
                      QStyleHintReturn *result) const override {
            return hint == SH_Menu_Scrollable ? 0 : QProxyStyle::styleHint(hint, option, widget, result);
        }
    };
};
class ObjectTree : public QTreeWidget {
public:
    using QTreeWidget::indexFromItem;
    using QTreeWidget::itemFromIndex;
    using QTreeWidget::QTreeWidget;
    void afterDoubleClick(QTreeWidgetItem *item, std::function<void(QTreeWidgetItem *)> action) {
        if (!handlingDoubleClick_) {
            action(item);
            return;
        }
        const QPersistentModelIndex index = indexFromItem(item);
        afterRelease_ = [this, index, action = std::move(action)] {
            if (index.isValid())
                action(itemFromIndex(index));
        };
    }

protected:
    void mousePressEvent(QMouseEvent *event) override {
        afterRelease_ = {};
        QTreeWidget::mousePressEvent(event);
    }
    void mouseDoubleClickEvent(QMouseEvent *event) override {
        afterRelease_ = {};
        handlingDoubleClick_ = event->button() == Qt::LeftButton;
        QTreeWidget::mouseDoubleClickEvent(event);
        handlingDoubleClick_ = false;
    }
    void mouseReleaseEvent(QMouseEvent *event) override {
        const bool context = event->button() == Qt::RightButton
#ifdef Q_OS_MACOS
                             || (event->button() == Qt::LeftButton && event->modifiers().testFlag(Qt::MetaModifier))
#endif
            ;
        QTreeWidget::mouseReleaseEvent(event);
        // Tab changes and credential dialogs can move focus. Run them after
        // the double-click gesture has delivered its final release.
        if (event->button() == Qt::LeftButton && afterRelease_) {
            QTimer::singleShot(0, this, std::move(afterRelease_));
            afterRelease_ = {};
        }
        // Some native/assisted input paths deliver a secondary mouse click
        // without a QContextMenuEvent. Use the same viewport coordinates on
        // every platform; consume the later native event to avoid two menus.
        if (context && contextMenuPolicy() == Qt::CustomContextMenu) {
            event->accept();
            const auto point = event->pos();
            QTimer::singleShot(0, this, [this, point] {
                if (isVisible() && contextMenuPolicy() == Qt::CustomContextMenu)
                    emit customContextMenuRequested(point);
            });
        }
    }
    bool viewportEvent(QEvent *event) override {
        if (event->type() == QEvent::ContextMenu && contextMenuPolicy() == Qt::CustomContextMenu) {
            // QAbstractScrollArea can emit the custom menu signal directly for
            // a viewport event. Mouse releases already queue that signal.
            contextMenuEvent(static_cast<QContextMenuEvent *>(event));
            return true;
        }
        return QTreeWidget::viewportEvent(event);
    }
    void contextMenuEvent(QContextMenuEvent *event) override {
        if (contextMenuPolicy() != Qt::CustomContextMenu) {
            QTreeWidget::contextMenuEvent(event);
            return;
        }
        if (event->reason() == QContextMenuEvent::Keyboard)
            showKeyboardMenu();
        event->accept();
    }
    void keyPressEvent(QKeyEvent *event) override {
        if (event->key() == Qt::Key_Menu ||
            (event->key() == Qt::Key_F10 && event->modifiers().testFlag(Qt::ShiftModifier))) {
            showKeyboardMenu();
            event->accept();
            return;
        }
        QTreeWidget::keyPressEvent(event);
    }

private:
    bool handlingDoubleClick_ = false;
    std::function<void()> afterRelease_;
    void showKeyboardMenu() {
        emit customContextMenuRequested(currentItem() ? visualItemRect(currentItem()).center() : QPoint(8, 8));
    }
};
template <typename View> class DeferredItemView : public View {
public:
    using View::View;

    void afterDoubleClick(const QModelIndex &item, std::function<void(const QModelIndex &)> action) {
        if (!handlingDoubleClick_) {
            action(item);
            return;
        }
        const QPersistentModelIndex index(item);
        afterRelease_ = [this, index, action = std::move(action)] {
            if (this->isVisible() && index.isValid())
                action(index);
        };
    }

protected:
    void mousePressEvent(QMouseEvent *event) override {
        afterRelease_ = {};
        View::mousePressEvent(event);
    }

    void mouseDoubleClickEvent(QMouseEvent *event) override {
        afterRelease_ = {};
        handlingDoubleClick_ = event->button() == Qt::LeftButton;
        View::mouseDoubleClickEvent(event);
        handlingDoubleClick_ = false;
    }

    void mouseReleaseEvent(QMouseEvent *event) override {
        View::mouseReleaseEvent(event);
        if (event->button() == Qt::LeftButton && afterRelease_) {
            QTimer::singleShot(0, this, std::move(afterRelease_));
            afterRelease_ = {};
        }
    }

private:
    bool handlingDoubleClick_ = false;
    std::function<void()> afterRelease_;
};

using ObjectList = DeferredItemView<QListView>;

class ObjectGrid : public DeferredItemView<QTableView> {
public:
    using DeferredItemView<QTableView>::DeferredItemView;
    bool isEditingCell() const { return state() == QAbstractItemView::EditingState; }

protected:
    void mouseReleaseEvent(QMouseEvent *event) override {
        const bool context = event->button() == Qt::RightButton
#ifdef Q_OS_MACOS
                             || (event->button() == Qt::LeftButton && event->modifiers().testFlag(Qt::MetaModifier))
#endif
            ;
        DeferredItemView<QTableView>::mouseReleaseEvent(event);
        if (context && contextMenuPolicy() == Qt::CustomContextMenu) {
            event->accept();
            const auto point = event->pos();
            QTimer::singleShot(0, this, [this, point] {
                if (isVisible() && contextMenuPolicy() == Qt::CustomContextMenu)
                    emit customContextMenuRequested(point);
            });
        }
    }
    bool viewportEvent(QEvent *event) override {
        if (event->type() == QEvent::ContextMenu && contextMenuPolicy() == Qt::CustomContextMenu) {
            contextMenuEvent(static_cast<QContextMenuEvent *>(event));
            return true;
        }
        return QTableView::viewportEvent(event);
    }
    void contextMenuEvent(QContextMenuEvent *event) override {
        if (contextMenuPolicy() != Qt::CustomContextMenu) {
            QTableView::contextMenuEvent(event);
            return;
        }
        if (event->reason() == QContextMenuEvent::Keyboard)
            showKeyboardMenu();
        event->accept();
    }
    void keyPressEvent(QKeyEvent *event) override {
        if (event->key() == Qt::Key_Menu ||
            (event->key() == Qt::Key_F10 && event->modifiers().testFlag(Qt::ShiftModifier))) {
            showKeyboardMenu();
            event->accept();
            return;
        }
        QTableView::keyPressEvent(event);
    }

private:
    void showKeyboardMenu() {
        emit customContextMenuRequested(currentIndex().isValid() ? visualRect(currentIndex()).center() : QPoint(8, 8));
    }
};
inline void applyTheme(QWidget *widget) {
    widget->setStyleSheet(QStringLiteral(R"(
        QMainWindow, QDialog { background:#f8fafc; color:#253548; }
        QWidget { font-family:"PingFang SC","Segoe UI","Noto Sans CJK SC",sans-serif; font-size:12px; color:#253548; }
        /* 普通按钮的内边距。两个值依次是上下、左右，作用于边框与图标、文字之间。 */
        QToolButton, QPushButton { padding:4px 9px; border:1px solid transparent; border-radius:3px; background:transparent; }
        QToolButton:hover, QPushButton:hover { background:#e7edf5; border-color:#d1dbe7; }
        QToolButton:disabled, QPushButton:disabled { color:#a1adba; }
        QToolButton#runQuery { background:#295f9b; color:white; padding:4px 14px; }
        QToolButton#runQuery:hover { background:#214e80; }
        QToolButton#runQuery:disabled { background:#99b1cb; }
        QToolButton#stopQuery { color:#ad4d42; }
        QToolButton#stopQuery:disabled { color:#a1adba; }
        QLineEdit, QComboBox, QSpinBox { border:1px solid #ccd7e3; border-radius:3px; background:white; padding:3px 7px; min-height:18px; }
        QLineEdit:focus, QComboBox:focus { border-color:#628cba; }
        QComboBox { padding-right:25px; }
        QComboBox::drop-down { border:0; width:22px; }
        QComboBox::down-arrow { image:none; width:0; height:0; }
        QCheckBox { spacing:7px; }
        QTreeWidget { border:0; background:#f1f5f9; outline:0; }
        QTreeWidget::item { padding:2px 3px; }
        QTreeWidget::item:selected { background:#dce8f5; color:#244f7e; }
        QTreeWidget::item:hover { background:#e6eef7; }
        QTabWidget::tab-bar { alignment:left; }
        QToolButton#closeWorkspaceTab { font-size:15px; min-width:14px; padding:0px 2px; margin:0px; }
        QWidget#globalToolbar { background:#f0f1f3; border-bottom:1px solid #cbd2d9; }
        /* compactToolbarRow 标记的工具栏按钮使用紧凑内边距，每边 4px。 */
        QWidget[compactToolbar="true"] QToolButton, QWidget[compactToolbar="true"] QPushButton { padding:4px 4px; }
        QWidget#globalToolbar QToolButton { border-radius:6px; min-width:38px; padding:4px 4px; }
        QWidget#globalToolbar QToolButton[categorySelected="true"] { background:#deedf9; border-color:#bdd8ed; color:#194c79; }
        QWidget#globalToolbar QToolButton:hover { background:#e7eff6; border-color:#cadceb; }
        /* 下拉工具按钮单独设置左右内边距，右侧留给菜单箭头。 */
        QToolButton[toolbarMenu="true"] { border-radius:6px; padding-left:9px; padding-right:22px; }
        QWidget[compactToolbar="true"] QToolButton[toolbarMenu="true"] { padding-left:4px; padding-right:18px; }
        QWidget#globalToolbar QToolButton[toolbarMenu="true"] { padding-right:18px; }
        QToolButton[toolbarMenu="true"]:pressed, QToolButton[toolbarMenu="true"]:open { background:#deedf9; border-color:#bdd8ed; }
        QToolButton[toolbarMenu="true"]::menu-indicator {
            image:url(:/action-icons/chevron-down.png); width:12px; height:12px;
            subcontrol-origin:padding; subcontrol-position:right center; right:6px;
        }
        QToolButton#openModels::menu-indicator { subcontrol-position:right bottom; right:8px; bottom:6px; }
        QToolButton#queryToolbarMore { background:#f8fafc; border:1px solid #d6e2eb; }
        QToolButton#queryToolbarMore:hover, QToolButton#queryToolbarMore:open { background:#e7f0f8; border-color:#bcd5e9; }
        /* 查询 Pane 的运行按钮覆盖紧凑样式，左右内边距为 7px。 */
        QWidget#queryToolbar QToolButton#runQuery { padding:4px 7px; }
        QWidget#queryViewToolbar QToolButton:checked { background:#e6f0f9; border-color:#c8daea; }
        QToolButton[primary="true"] { background:#295f9b; color:white; }
        QToolButton[primary="true"]:disabled { background:#aebdca; }
        QPushButton[primary="true"] { background:#295f9b; color:white; }
        QPushButton[primary="true"]:hover { background:#214e80; }
        QLineEdit:disabled, QComboBox:disabled, QSpinBox:disabled { background:#edf2f7; color:#8795a5; }
        QMenu { %1 padding:5px; font-size:13px; }
        QMenu::item { padding:3px 24px 3px 10px; margin:0px 1px; border-radius:3px; color:#252525; }
        QMenu::item:selected { background:#2878d8; color:white; }
        QMenu::item:disabled { color:#999999; }
        QMenu::separator { height:1px; background:#d7d7d7; margin:5px 8px; }
        QMenu#toolbarPopup { font-size:12px; }
        QMenu#toolbarPopup::item { color:#253548; border-radius:5px; padding:6px 22px 6px 8px; margin:1px 0; }
        QMenu#toolbarPopup::item:selected { background:#e6f1fb; color:#194c79; }
        QMenu#toolbarPopup::item:disabled { color:#8795a5; }
        QTabWidget::pane { border:0; background:white; }
        QTabBar::tab { background:#edf2f7; padding:5px 12px; border-right:1px solid #dce4ec; min-width:65px; }
        QTabBar::tab:selected { background:white; color:#245c99; border-top:2px solid #3674b8; padding-top:3px; }
        QTabBar#workspaceTabBar[compactWorkspaceTabs="true"]::tab { padding:3px 6px; min-width:22px; }
        QTabBar#workspaceTabBar[compactWorkspaceTabs="true"]::tab:selected { padding-top:1px; }
        QToolButton#workspaceNewTab, QToolButton#workspaceTabPicker { padding:3px 5px; }
        QPlainTextEdit { background:white; border:0; selection-background-color:#dceafa; padding:10px 4px; }
        QPlainTextEdit[sqlTextViewport="true"] { padding:0; margin:0; }
        QTableView { background:white; alternate-background-color:#f8fafc; border:0; gridline-color:#e5ebf1; selection-background-color:#dceafa; selection-color:#253548; }
        QHeaderView::section { background:#edf2f7; color:#52677d; border:0; border-right:1px solid #dce4ec; border-bottom:1px solid #d5dfe9; padding:4px 7px; }
        QSplitter::handle { background:#dce4ed; height:4px; width:1px; }
        QStatusBar { background:#eaf0f6; border-top:1px solid #d5dfe9; }
        QStatusBar::item { border:0; }
        QLabel#muted { color:#7e8fa2; }
        QLabel#brand { font-size:18px; font-weight:600; letter-spacing:-0.2px; }
        QLabel#sectionTitle { font-weight:600; }
        QWidget#appHeader { background:#ffffff; border-bottom:1px solid #dce4ed; }
        QWidget#queryViewToolbar, QWidget#objectsToolbar, QWidget#queryToolbar, QWidget#tableToolbar, QWidget#dataToolbar, QWidget#dataFilterToolbar, QWidget#resultHeader { background:#f2f4f6; border-bottom:1px solid #dce4ed; }
        QWidget#snippetMetadata { background:#f8fafc; border-bottom:1px solid #dce4ed; }
        QWidget#snippetEditorToolbar { background:#f2f5f8; border-bottom:1px solid #dce4ed; }
        QWidget#snippetDatabaseScope { background:#edf3f8; border:1px solid #d6e2ec; border-radius:5px; }
        QLabel#snippetFieldLabel { font-weight:600; color:#385671; }
        QLabel#snippetEditorHint { color:#586e83; border-bottom:1px solid #e0e8ef; }
        QWidget#snippetEditorToolbar QToolButton:checked { background:#e0effb; border-color:#bdd6ed; color:#245c92; }
        QFrame#objectBrowserDetails { background:#f2f6fa; border-left:1px solid #d9e4ee; }
        QLabel#objectInspectorName { font-size:15px; font-weight:650; color:#244462; }
        QLabel#objectInspectorScope, QLabel#objectDefinitionStatus, QLabel#objectPropertyKey { color:#536d85; }
        QLabel#objectPropertySection { font-weight:650; color:#395d7c; padding-top:6px; }
        QScrollBar:vertical { width:10px; background:#f4f7fa; }
        QScrollBar::handle:vertical { background:#c3cfdb; min-height:30px; border-radius:4px; margin:2px; }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height:0; }
    )")
                              .arg(popupSurfaceStyle()));
}
} // namespace quesail::ui
