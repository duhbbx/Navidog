#include "quesail/vector_service.hpp"
#include "quesail/search_index.hpp"
#include "connection_dialog.hpp"
#include "connection_form.hpp"
#include "quesail/http_services.hpp"
#include "quesail/manual_jdbc_profiles.hpp"
#include "quesail/native_wire_profiles.hpp"
#include <QFileDialog>
#include <QFileInfo>
#include <QFontInfo>
#include <QGridLayout>
#include <QInputDialog>
#include <QUrl>
#include <QListWidget>
#include <QMouseEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QResizeEvent>
#include <QTextDocument>
#include <QTextLayout>
#include <QUuid>
#include "message_dialog.hpp"
#include "quesail/secret_store.hpp"
#include "quesail/ssh_tunnel.hpp"
#include <QVBoxLayout>
#include <QCompleter>
#include <QStringListModel>
#include <functional>
#include <utility>

class ConnectionStatusLabel final : public QLabel {
public:
    explicit ConnectionStatusLabel(QWidget* parent) : QLabel(parent) {
        setObjectName("connectionTestResult");
        setTextFormat(Qt::PlainText);
        setTextInteractionFlags(Qt::TextSelectableByMouse);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        setFixedHeight(20);
    }

    void setMessageColor(const QString& color) {
        auto colors = palette();
        colors.setColor(QPalette::WindowText, color.isEmpty() ? QColor("#3e5c76") : QColor(color));
        if (colors != palette()) setPalette(colors);
    }

    void setMessage(const QString& message) {
        message_ = message.simplified();
        setAccessibleDescription(message);
        setToolTip(message.isEmpty() ? QString{} : Qt::convertFromPlainText(message, Qt::WhiteSpaceNormal));
        updateText();
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QLabel::resizeEvent(event);
        updateText();
    }

private:
    void updateText() {
        setText(fontMetrics().elidedText(message_, Qt::ElideRight, contentsRect().width()));
    }

    QString message_;
};

namespace {
using K=quesail::DatabaseKind;
bool initialDatabaseOnOwnTab(K kind) {
    return quesail::isMySqlFamily(kind) || quesail::isAnalyticalMySql(kind) || kind == K::SQLServer;
}
bool listsInitialDatabases(K kind) {
    return initialDatabaseOnOwnTab(kind) || quesail::usesNativePostgres(kind) ||
        quesail::usesPostgresDatabaseCatalogJdbc(kind) || quesail::isMongoFamily(kind) ||
        kind == K::ClickHouse || kind == K::Databend;
}
using namespace quesail::ui::connectionForm;
enum class ConnectionCategory {
    All, Relational, Analytics, Domestic, Lightweight, Document, Graph,
    TimeSeries, Messaging, Configuration, Remote, Custom
};

constexpr std::pair<ConnectionCategory, const char*> connectionCategories[]{
    {ConnectionCategory::All, "全部"},
    {ConnectionCategory::Relational, "关系型数据库"},
    {ConnectionCategory::Analytics, "数仓与分析"},
    {ConnectionCategory::Domestic, "国产数据库"},
    {ConnectionCategory::Lightweight, "轻量数据库"},
    {ConnectionCategory::Document, "文档、缓存与检索"},
    {ConnectionCategory::Graph, "图与向量"},
    {ConnectionCategory::TimeSeries, "时序数据库"},
    {ConnectionCategory::Messaging, "消息队列"},
    {ConnectionCategory::Configuration, "注册与配置"},
    {ConnectionCategory::Remote, "远程连接"},
    {ConnectionCategory::Custom, "自定义连接"}
};

ConnectionCategory connectionCategory(K kind) {
    using C = ConnectionCategory;
    switch (kind) {
    case K::Ssh: return C::Remote;
    case K::RisingWave: case K::Materialize: case K::Cloudberry: case K::ClickHouse: case K::Databend: case K::DatabricksSql:
    case K::SapHana: case K::Teradata: case K::Vertica: case K::Exasol: case K::Doris:
    case K::SelectDb: case K::StarRocks: case K::Redshift: case K::Snowflake:
    case K::Trino: case K::PrestoSql: case K::Hive: case K::Kyuubi: case K::Impala:
    case K::SparkSql: case K::Dremio: case K::BigQuery: case K::Kylin: case K::SingleStore:
    case K::Ignite2: case K::Ignite3: case K::Salesforce: case K::Phoenix:
        return C::Analytics;
    case K::OpenTenBase: case K::TiDB: case K::OceanBase: case K::OceanBaseOracle:
    case K::GoldenDb: case K::TdSql: case K::PolarDbMySql: case K::PolarDbPostgres:
    case K::GreatSql: case K::GBase8a: case K::GBase8s: case K::GBase8c:
    case K::IvorySql: case K::MogDb: case K::OpenGauss: case K::GaussDb: case K::KwDb: case K::Kingbase: case K::HighGo:
    case K::UxDb: case K::YashanDb: case K::Vastbase: case K::Dameng:
    case K::Inceptor: case K::ArgoDb: case K::Hologres: case K::SunDb: case K::Oscar: case K::XuguDb:
        return C::Domestic;
    case K::SQLite: case K::Rqlite: case K::Turso: case K::CloudflareD1: case K::DuckDb:
    case K::Access: case K::H2: case K::H2Legacy:
        return C::Lightweight;
    case K::Redis: case K::Valkey: case K::DocumentDb: case K::MongoDb: case K::DynamoDb: case K::Elasticsearch:
    case K::Easysearch: case K::OpenSearch: case K::Solr: case K::Couchbase: case K::Firestore: case K::CosmosDb: case K::RavenDb: case K::CouchDb: case K::Meilisearch:
    case K::HBase: case K::ManticoreSearch: case K::ScyllaDb: case K::Cassandra:
        return C::Document;
    case K::Qdrant: case K::Milvus: case K::Weaviate: case K::ChromaDb:
    case K::Neo4j: case K::NebulaGraph:
        return C::Graph;
    case K::TimescaleDb: case K::QuestDb: case K::Tdengine: case K::CnosDb: case K::IoTDb:
    case K::InfluxDb: case K::InfluxDb3: case K::VictoriaMetrics:
        return C::TimeSeries;
    case K::Pulsar: case K::Kafka: case K::RocketMq: case K::RabbitMq: case K::Mqtt: case K::Nats:
    case K::Artemis: case K::Sqs: case K::ServiceBus: case K::PubSub:
        return C::Messaging;
    case K::Etcd: case K::EtcdV2: case K::ZooKeeper: case K::Nacos: case K::Consul:
        return C::Configuration;
    case K::CustomJdbc: case K::JdbcX: case K::CustomMySql: case K::CustomPostgres:
        return C::Custom;
    default:
        return C::Relational;
    }
}

class ConnectionTypeCard final : public quesail::ui::Button {
public:
    ConnectionTypeCard(K kind, std::function<void()> advance)
        : Button(quesail::databaseKindName(kind), "choose_" + quesail::databaseKindKey(kind)),
          advance_(std::move(advance)) {
        setProperty("connectionCard",true);
        setIcon(quesail::ui::databaseIcon(kind));
        setIconSize(QSize(48,48));
        setToolTip(text());
        setCheckable(true);
        setAutoExclusive(true);
        setMinimumSize(105,108);
        setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);
    }

    QSize sizeHint() const override { return minimumSize(); }

protected:
    void mouseDoubleClickEvent(QMouseEvent* event) override {
        if (event->button() != Qt::LeftButton || !hitButton(event->pos())) {
            Button::mouseDoubleClickEvent(event);
            return;
        }
        event->accept();
        setChecked(true);
        advance_();
    }

    void paintEvent(QPaintEvent*) override {
        QStyleOptionToolButton option;
        initStyleOption(&option);
        option.icon = {};
        option.text.clear();
        QPainter painter(this);
        style()->drawComplexControl(QStyle::CC_ToolButton, &option, &painter, this);

        const QSize imageSize = iconSize();
        const QRect image((width() - imageSize.width()) / 2, 12,
                          imageSize.width(), imageSize.height());
        icon().paint(&painter, image.adjusted(-2, -2, 2, 2), Qt::AlignCenter,
                     isEnabled() ? QIcon::Normal : QIcon::Disabled);
        const QRect captionRect = rect().adjusted(6, image.bottom() + 7, -6, -8);
        QTextLayout caption(text(), font(), this);
        QTextOption textOption(Qt::AlignHCenter);
        textOption.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        caption.setTextOption(textOption);

        QFont captionFont = font();
        qreal captionHeight;
        // Fit long names into two lines at the narrowest card width.
        for (int pixelSize = QFontInfo(captionFont).pixelSize(); ; --pixelSize) {
            caption.beginLayout();
            captionHeight = 0;
            for (QTextLine line = caption.createLine(); line.isValid(); line = caption.createLine()) {
                line.setLineWidth(captionRect.width());
                line.setPosition(QPointF(0, captionHeight));
                captionHeight += line.height();
            }
            caption.endLayout();
            if (caption.lineCount() <= 2 || pixelSize <= 1)
                break;
            captionFont.setPixelSize(pixelSize - 1);
            caption.setFont(captionFont);
        }
        painter.setPen(option.palette.color(QPalette::ButtonText));
        caption.draw(&painter, QPointF(captionRect.left(),
                                       captionRect.top() + (captionRect.height() - captionHeight) / 2));
    }

private:
    std::function<void()> advance_;
};

class ConnectionDiagram final : public QWidget {
public:
    explicit ConnectionDiagram(QWidget* parent):QWidget(parent){setFixedHeight(122);}
protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);const int c=width()/2;
        p.setPen(QPen(QColor("#b6bcc2"),2));p.drawLine(c-70,46,c+70,46);p.setBrush(QColor("#b6bcc2"));p.drawEllipse(QPointF(c,46),3,3);
        p.setPen(QPen(QColor("#919aa3"),2));p.setBrush(QColor("#f0f2f4"));p.drawRoundedRect(QRectF(c-110,25,40,35),5,5);p.drawLine(c-100,69,c-80,69);p.drawLine(c-90,60,c-90,69);
        p.drawRect(QRectF(c+70,31,40,29));p.drawEllipse(QRectF(c+70,51,40,17));p.setBrush(QColor("#d6dce1"));p.drawEllipse(QRectF(c+70,23,40,17));
        p.setPen(QColor("#69727a"));p.drawText(QRect(c-130,80,80,22),Qt::AlignCenter,"Quesail");p.drawText(QRect(c+50,80,80,22),Qt::AlignCenter,"数据库");
    }
};
}

ConnectionDialog::ConnectionDialog(const quesail::ConnectionProfile& original,bool editing,const QVector<quesail::ConnectionGroup>& groups,quesail::QueryService& service,QWidget* parent,bool chooseTypeFirst)
    :Dialog(parent),original_(original),groups_(groups),service_(service),editing_(editing) {
    setObjectName("connectionDialog");
    setWindowTitle(editing ? "编辑连接" : "新建连接");
    resize(900, 714);
    setMinimumSize(850, 570);
    setStyleSheet(R"(
        QDialog#connectionDialog { background: #f1f6fa; }
        QDialog#connectionDialog QWidget { font-size: 13px; color: #172d46; }
        QWidget#connectionHeader, QWidget#connectionFooter {
            background: #ffffff; border: 0;
        }
        QWidget#connectionFooter { border-top: 1px solid #d7e2eb; }
        QDialog#connectionDialog QLabel#connectionTitle { font-size: 22px; font-weight: 650; }
        QLabel#connectionBadge { background: #e6f1f9; border: 1px solid #d5e7f5; border-radius: 11px; }
        QDialog#connectionDialog QLabel#connectionSectionTitle { font-size: 14px; font-weight: 650; }
        QDialog#connectionDialog QLabel#connectionHint, QDialog#connectionDialog QLabel#driverStatus { color: #536a7e; font-size: 12px; }
        QFrame#connectionSection { background: #ffffff; border: 1px solid #d7e2eb; border-radius: 9px; }
        QWidget#connectionFormCanvas, QScrollArea#connectionFormScroll { background: #f1f6fa; }
        QDialog#connectionDialog QLineEdit, QDialog#connectionDialog QComboBox,
        QDialog#connectionDialog QSpinBox, QDialog#connectionDialog QPlainTextEdit {
            padding: 4px 9px; min-height: 22px; border: 1px solid #c6d5e2;
            border-radius: 6px; background: #fcfdff; selection-background-color: #146397;
            selection-color: #ffffff;
        }
        QDialog#connectionDialog QComboBox { padding-right: 28px; }
        QDialog#connectionDialog QSpinBox { padding-right: 23px; }
        QDialog#connectionDialog QComboBox QLineEdit, QDialog#connectionDialog QSpinBox QLineEdit {
            padding: 0; min-height: 0; border: 0; background: transparent;
        }
        QDialog#connectionDialog QComboBox::drop-down {
            subcontrol-origin: padding; subcontrol-position: top right; width: 26px; border: 0;
        }
        QDialog#connectionDialog QComboBox::down-arrow {
            image: url(:/connection/icons/chevron-down.png); width: 13px; height: 13px;
        }
        QDialog#connectionDialog QSpinBox::up-button, QDialog#connectionDialog QSpinBox::down-button {
            subcontrol-origin: border; width: 20px; border: 0;
        }
        QDialog#connectionDialog QSpinBox::up-button { subcontrol-position: top right; }
        QDialog#connectionDialog QSpinBox::down-button { subcontrol-position: bottom right; }
        QDialog#connectionDialog QSpinBox::up-arrow {
            image: url(:/connection/icons/chevron-up.png); width: 11px; height: 11px;
        }
        QDialog#connectionDialog QSpinBox::down-arrow {
            image: url(:/connection/icons/chevron-down.png); width: 11px; height: 11px;
        }
        QDialog#connectionDialog QLineEdit:focus, QDialog#connectionDialog QComboBox:focus,
        QDialog#connectionDialog QSpinBox:focus, QDialog#connectionDialog QPlainTextEdit:focus { border-color: #2277ad; }
        QDialog#connectionDialog QLineEdit:disabled, QDialog#connectionDialog QComboBox:disabled,
        QDialog#connectionDialog QSpinBox:disabled { background: #edf2f6; color: #64778a; }
        QDialog#connectionDialog QCheckBox { spacing: 7px; }
        QDialog#connectionDialog QCheckBox:disabled { color: #66798a; }
        QDialog#connectionDialog QCheckBox::indicator {
            width: 15px; height: 15px; border: 1px solid #9eb3c5; border-radius: 4px; background: #ffffff;
        }
        QDialog#connectionDialog QCheckBox::indicator:hover, QDialog#connectionDialog QCheckBox::indicator:focus {
            border-color: #146397;
        }
        QDialog#connectionDialog QCheckBox::indicator:checked {
            background: #146397; border-color: #146397; image: url(:/connection/icons/check.png);
        }
        QDialog#connectionDialog QCheckBox::indicator:disabled { background: #edf2f6; border-color: #c6d5e2; }
        QDialog#connectionDialog QCheckBox::indicator:checked:disabled { background: #748da3; }
        QScrollArea#connectionFormScroll QScrollBar:vertical {
            background: transparent; width: 11px; margin: 4px 2px 4px 0;
        }
        QScrollArea#connectionFormScroll QScrollBar::handle:vertical {
            background: #aec3d4; border-radius: 4px; min-height: 26px;
        }
        QScrollArea#connectionFormScroll QScrollBar::handle:vertical:disabled { background: transparent; }
        QScrollArea#connectionFormScroll QScrollBar::add-line:vertical,
        QScrollArea#connectionFormScroll QScrollBar::sub-line:vertical { height: 0; }
        QScrollArea#connectionFormScroll QScrollBar::add-page:vertical,
        QScrollArea#connectionFormScroll QScrollBar::sub-page:vertical { background: transparent; }
        QDialog#connectionDialog QPushButton {
            padding: 4px 12px; min-height: 24px; border: 1px solid #c6d5e2;
            border-radius: 6px; background: #ffffff;
        }
        QDialog#connectionDialog QPushButton:hover { background: #edf5fc; border-color: #9bbcd5; }
        QDialog#connectionDialog QPushButton:focus { border-color: #2277ad; }
        QDialog#connectionDialog QPushButton[primary="true"] {
            background: #146397; border-color: #146397; color: #ffffff; font-weight: 600;
        }
        QDialog#connectionDialog QPushButton[primary="true"]:hover { background: #0d507e; }
        QDialog#connectionDialog QPushButton[primary="true"]:focus { border-color: #73bff2; }
        QDialog#connectionDialog QPushButton:disabled { color: #697d8f; background: #edf2f6; border-color: #d7e2eb; }
        QDialog#connectionDialog QPushButton[connectionIconOnly="true"] { padding: 4px 7px; }
        QDialog#connectionDialog QTabWidget::tab-bar { alignment: center; }
        QDialog#connectionDialog QTabWidget::pane { border: 0; border-top: 1px solid #d7e2eb; }
        QDialog#connectionDialog QTabBar::tab {
            background: transparent; border: 1px solid transparent; border-radius: 6px;
            padding: 7px 13px; margin: 8px 2px 7px 2px; color: #536a7e;
        }
        QDialog#connectionDialog QTabBar::tab:hover { background: #e7f0f8; }
        QDialog#connectionDialog QTabBar::tab:selected {
            background: #e0edf8; border-color: #c6ddf0; color: #144f7a; font-weight: 600;
        }
        QDialog#connectionDialog QTabBar::tab:focus { border-color: #2277ad; }
        QWidget#connectionFilters { background: #e8f0f7; }
        QDialog#connectionDialog QScrollArea#connectionCardScroll QScrollBar:vertical:disabled { background: transparent; }
        QDialog#connectionDialog QScrollArea#connectionCardScroll QScrollBar::handle:vertical:disabled { background: transparent; }
        QDialog#connectionDialog QToolButton[connectionCard="true"] {
            border: 1px solid #d7e2eb; border-radius: 8px; padding: 10px 4px; background: #ffffff;
        }
        QDialog#connectionDialog QToolButton[connectionCard="true"]:hover { background: #e9f3fb; border-color: #b5cde2; }
        QDialog#connectionDialog QToolButton[connectionCard="true"]:checked { background: #e0edf8; border-color: #5d9bc6; }
        QDialog#connectionDialog QToolButton[connectionCard="true"]:focus { border-color: #2277ad; }
    )");
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);layout->setSpacing(0);
    pages_=new QStackedWidget;pages_->setObjectName("connectionWizardPages");layout->addWidget(pages_);
    if (!editing_ || original_.driver == K::Unknown)
        buildPicker();
    if (picker_ && ((!editing_ && chooseTypeFirst) || original_.driver == K::Unknown)) {
        showPicker();
        return;
    }
    buildSettings();
    chooseDriver(original_.driver);
    showSettings();
}

void ConnectionDialog::buildPicker() {
    // The profile registries in the core are initialized before the wizard opens.
    static const auto kinds = [] {
        QVector<K> result{
            K::MySQL, K::PostgreSQL, K::SQLServer, K::Oracle, K::SQLite, K::OceanBase,
            K::MariaDB, K::TiDB, K::Dameng, K::H2, K::Kingbase, K::UxDb, K::Redis, K::Valkey,
            K::PolarDbMySql, K::PolarDbPostgres, K::GaussDb, K::Db2, K::DuckDb,
            K::ClickHouse, K::MongoDb, K::DocumentDb, K::OpenGauss, K::Doris, K::StarRocks,
            K::CockroachDb, K::YugabyteDb, K::Firebird, K::RabbitMq, K::Etcd, K::EtcdV2,
            K::Trino, K::PrestoSql, K::Databend, K::Kafka, K::ZooKeeper, K::CnosDb,
            K::Access, K::Tdengine, K::Ignite2, K::Ignite3, K::Hive, K::SparkSql,
            K::Cassandra, K::ScyllaDb, K::IoTDb, K::Neo4j, K::Iris, K::Cache, K::RocketMq,
            K::Spanner, K::SpannerPostgres, K::BigQuery, K::NebulaGraph, K::Mqtt, K::Nats, K::Ssh
        };
        for (const auto &service : quesail::httpServiceInfos())
            result << service.kind;
        for (const auto &preset : quesail::nativeWireProfiles())
            result << preset.kind;
        for (const auto &preset : quesail::manualJdbcProfiles())
            result << preset.kind;
        return result;
    }();

    picker_ = new QWidget(pages_);
    pages_->addWidget(picker_);
    auto* pickerLayout = new QVBoxLayout(picker_);
    pickerLayout->setContentsMargins(18,14,18,12);
    pickerLayout->setSpacing(12);
    auto* pickerTitle = new QLabel("新建连接");
    pickerTitle->setObjectName("connectionTitle");
    pickerLayout->addWidget(pickerTitle);

    auto* heading = new QHBoxLayout;
    auto* search = new quesail::ui::TextInput;
    search->setObjectName("connectionTypeSearch");
    search->setPlaceholderText("搜索连接类型");
    search->setClearButtonEnabled(true);
    search->setFixedWidth(270);
    search->addAction(icon("search"), QLineEdit::LeadingPosition);
    heading->addWidget(search);
    heading->addStretch();
    const auto totalLabel = QString("%1 个连接类型").arg(kinds.size());
    auto* typeCount = new QLabel(totalLabel);
    typeCount->setObjectName("connectionTypeCount");
    heading->addWidget(typeCount);
    pickerLayout->addLayout(heading);

    auto* body = new QHBoxLayout;
    body->setSpacing(12);
    pickerLayout->addLayout(body, 1);
    auto* categories = new quesail::ui::CategoryList;
    categories->setObjectName("connectionCategories");
    categories->setAccessibleName("连接类型分类");
    categories->setFixedWidth(164);
    categories->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    categories->setSpacing(2);
    categories->setStyleSheet(R"(
        QListWidget { background:#f3f6f9; border:1px solid #dce4ed; border-radius:6px; padding:5px; }
        QListWidget::item { padding:8px 11px; border:1px solid transparent; border-radius:4px; }
        QListWidget::item:hover { background:#e9f0f7; }
        QListWidget::item:selected { background:#d9e9f7; color:#234d70; font-weight:600; }
        QListWidget::item:focus { border-color:#aac7e0; }
    )");
    for (const auto& [category, label] : connectionCategories) {
        auto* item = new QListWidgetItem(QString::fromUtf8(label), categories);
        item->setData(Qt::UserRole, static_cast<int>(category));
    }
    categories->setCurrentRow(0);
    body->addWidget(categories);

    auto* content = new QStackedWidget;
    body->addWidget(content, 1);
    auto* cardScroll = new QScrollArea(content);
    cardScroll->setObjectName("connectionCardScroll");
    cardScroll->setWidgetResizable(true);
    cardScroll->setFrameShape(QFrame::NoFrame);
    cardScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // Reserve the scrollbar width before the first layout and while filtering.
    cardScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    auto* scrollbar = cardScroll->verticalScrollBar();
    scrollbar->setEnabled(false);
    connect(scrollbar, &QScrollBar::rangeChanged, scrollbar, [scrollbar](int minimum, int maximum) {
        scrollbar->setEnabled(maximum > minimum);
    });
    auto* cardPanel = new QWidget;
    auto* grid = new QGridLayout(cardPanel);
    grid->setAlignment(Qt::AlignTop);
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(10);
    grid->setContentsMargins(0,0,6,0);
    constexpr int columns = 5;
    for (int column = 0; column < columns; ++column)
        grid->setColumnStretch(column, 1);
    auto* empty = new QLabel("没有匹配的连接类型", content);
    empty->setAlignment(Qt::AlignCenter);
    content->addWidget(cardScroll);
    content->addWidget(empty);

    auto* pickerFooter = new QHBoxLayout;
    pickerFooter->setSpacing(8);
    auto* selectionIcon = new QLabel;
    selectionIcon->setObjectName("connectionTypeSelectionIcon");
    selectionIcon->setFixedSize(24, 24);
    selectionIcon->setAlignment(Qt::AlignCenter);
    selectionIcon->hide();
    pickerFooter->addWidget(selectionIcon);
    auto* selection = new QLabel;
    selection->setObjectName("connectionTypeSelection");
    pickerFooter->addWidget(selection);
    pickerFooter->addStretch();
    auto* cancel = new quesail::ui::PushButton("取消");
    pickerFooter->addWidget(cancel);
    next_ = new quesail::ui::PushButton("下一步");
    next_->setObjectName("connectionNext");
    next_->setProperty("primary",true);
    next_->setEnabled(false);
    auto nextIcon = icon("arrow-right");
    auto disabledArrow = nextIcon.pixmap(QSize(32, 32));
    {
        QPainter painter(&disabledArrow);
        painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
        painter.fillRect(disabledArrow.rect(), QColor("#61788e"));
    }
    nextIcon.addPixmap(disabledArrow, QIcon::Disabled);
    next_->setIcon(nextIcon);
    next_->setIconSize(QSize(16, 16));
    pickerFooter->addWidget(next_);
    pickerLayout->addLayout(pickerFooter);
    connect(cancel, &QPushButton::clicked, this, &ConnectionDialog::reject);
    connect(next_, &QPushButton::clicked, this, &ConnectionDialog::showSettings);

    QVector<ConnectionTypeCard*> cards;
    for (int i = 0; i < kinds.size(); ++i) {
        const auto kind = kinds[i];
        auto* card = new ConnectionTypeCard(kind, [this] { showSettings(); });
        grid->addWidget(card, i / columns, i % columns);
        cards << card;
        connect(card, &QToolButton::toggled, this, [this, card, kind, selectionIcon, selection](bool checked) {
            if (checked) {
                pendingKind_ = kind;
                selectionIcon->setPixmap(card->icon().pixmap(selectionIcon->size()));
                selectionIcon->show();
                selection->setText(QString("已选择 %1").arg(card->text()));
                next_->setEnabled(true);
            } else if (pendingKind_ == kind) {
                pendingKind_ = K::Unknown;
                selectionIcon->hide();
                selectionIcon->clear();
                selection->clear();
                next_->setEnabled(false);
            }
        });
    }
    cardScroll->setWidget(cardPanel);
    const auto filter = [search, categories, cards, grid, content, cardScroll, empty,
                         typeCount, totalLabel, scrollbar] {
        const auto* selectedCategory = categories->currentItem();
        const auto category = selectedCategory
            ? static_cast<ConnectionCategory>(selectedCategory->data(Qt::UserRole).toInt())
            : ConnectionCategory::All;
        const auto text = search->text().trimmed();
        int count = 0;
        for (int i = 0; i < cards.size(); ++i) {
            auto* card = cards[i];
            grid->removeWidget(card);
            const bool show = (category == ConnectionCategory::All ||
                               category == connectionCategory(kinds[i])) &&
                              card->text().contains(text, Qt::CaseInsensitive);
            if (!show && card->isChecked()) {
                card->setAutoExclusive(false);
                card->setChecked(false);
                card->setAutoExclusive(true);
            }
            card->setVisible(show);
            if (show) {
                grid->addWidget(card, count / columns, count % columns);
                ++count;
            }
        }
        scrollbar->setValue(scrollbar->minimum());
        if (count == 0)
            content->setCurrentWidget(empty);
        else
            content->setCurrentWidget(cardScroll);
        typeCount->setText(count == cards.size()
                               ? totalLabel
                               : QString("显示 %1 / %2 个连接类型").arg(count).arg(cards.size()));
    };
    connect(search, &QLineEdit::textChanged, this, [categories, filter](const QString& text) {
        if (!text.trimmed().isEmpty() && categories->currentRow() != 0)
            categories->setCurrentRow(0); // Category change refreshes the results.
        else
            filter();
    });
    connect(categories, &QListWidget::currentItemChanged, this, filter);
}

void ConnectionDialog::buildSettings() {
    using namespace quesail::ui;
    settings_ = new QWidget(pages_);
    auto* settingsLayout = new QVBoxLayout(settings_);
    settingsLayout->setContentsMargins(0, 0, 0, 0);
    settingsLayout->setSpacing(0);
    pages_->addWidget(settings_);

    auto* header = new QWidget;
    header->setObjectName("connectionHeader");
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(26, 15, 26, 15);
    headerLayout->setSpacing(12);
    badge_ = new QLabel;
    badge_->setObjectName("connectionBadge");
    badge_->setFixedSize(44, 44);
    badge_->setAlignment(Qt::AlignCenter);
    title_ = new QLabel;
    title_->setObjectName("connectionTitle");
    headerLayout->addWidget(badge_);
    headerLayout->addWidget(title_, 1);
    settingsLayout->addWidget(header);

    tabs_ = new QTabWidget;
    tabs_->setObjectName("connectionSettingsTabs");
    tabs_->setIconSize(QSize(15, 15));
    settingsLayout->addWidget(tabs_, 1);

    QVBoxLayout* generalColumn;
    generalPage_ = page(generalColumn, settings_);
    general_ = section(generalColumn, "连接地址", "server");
    redisMode_ = new Select;
    redisMode_->setObjectName("redisConnectionMode");
    redisMode_->addItems({"单机", "Sentinel", "Cluster"});
    redisMaster_ = new TextInput;
    redisMaster_->setObjectName("redisSentinelMaster");
    redisMaster_->setMaxLength(255);
    redisSeeds_ = new TextInput;
    redisSeeds_->setObjectName("redisExtraSeeds");
    redisSeeds_->setPlaceholderText("主机:端口，多个用逗号分隔");
    redisSentinelUser_ = new TextInput;
    redisSentinelUser_->setObjectName("redisSentinelUser");
    redisSentinelPassword_ = new PasswordInput;
    redisSentinelPassword_->setObjectName("redisSentinelPassword");
    redisSentinelAuth_ = new CheckBox("Sentinel 需要认证");
    redisSentinelAuth_->setObjectName("redisSentinelAuth");
    general_->addRow("连接模式", redisMode_);
    general_->addRow("备用节点", redisSeeds_);
    general_->addRow("Sentinel 主节点名", redisMaster_);
    general_->addRow(redisSentinelAuth_);
    general_->addRow("Sentinel 用户", redisSentinelUser_);
    general_->addRow("Sentinel 密码", redisSentinelPassword_);
    redisSentinelPassword_->setToolTip("仅在本次会话中使用");
    const auto updateRedisMode = [this] {
        const bool redis = quesail::isRedisFamily(kind_);
        const bool sentinel = redis && redisMode_->currentIndex() == int(quesail::RedisMode::Sentinel);
        showRow(general_, redisMode_, redis);
        showRow(general_, redisSeeds_, redis && redisMode_->currentIndex() != int(quesail::RedisMode::Standalone));
        showRow(general_, redisMaster_, sentinel);
        showRow(general_, redisSentinelAuth_, sentinel);
        showRow(general_, redisSentinelUser_, sentinel && redisSentinelAuth_->isChecked());
        showRow(general_, redisSentinelPassword_, sentinel && redisSentinelAuth_->isChecked());
    };
    connect(redisMode_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, updateRedisMode);
    connect(redisSentinelAuth_, &QCheckBox::toggled, this, updateRedisMode);
    credentials_ = section(generalColumn, "身份验证", "user-round");
    name_ = new TextInput;
    name_->setObjectName("connectionName");
    name_->setPlaceholderText("例如：本地开发库");
    host_ = new TextInput;
    host_->setObjectName("connectionHost");
    host_->setAccessibleName("主机");
    host_->setPlaceholderText("主机名或 IP 地址");
    port_ = new NumberInput;
    port_->setObjectName("connectionPort");
    port_->setAccessibleName("端口");
    port_->setRange(1, 65535);
    port_->setFixedSize(101, 34);
    host_->setFixedHeight(34);
    endpoint_ = new QWidget;
    auto* endpointLayout = inlineRow(endpoint_);
    endpointLayout->addWidget(host_, 1);
    endpointLayout->addWidget(port_);
    redisUri_ = new Button("URI", "redisConnectionUri", QuickActionIcon::Link);
    redisUri_->hide();
    endpointLayout->addWidget(redisUri_);
    connect(redisUri_, &QToolButton::clicked, this, [this] {
        bool accepted = false;
        const bool valkey=kind_==K::Valkey;
        const auto input = QInputDialog::getText(this, valkey ? "导入 Valkey URI" : "导入 Redis URI",
            valkey ? "输入 valkey:// 或 valkeys:// 地址。也支持 Redis URI。" : "输入 redis:// 或 rediss:// 地址。URI 可以包含凭据。",
            QLineEdit::Password, {}, &accepted);
        if (!accepted) return;
        const QUrl url(input.trimmed(), QUrl::StrictMode);
        const auto path = url.path(QUrl::FullyDecoded);
        const auto index = path.mid(1);
        bool numeric = false;
        const auto db = index.toInt(&numeric);
        const auto scheme=url.scheme();
        const bool acceptedScheme=scheme=="redis" || scheme=="rediss" ||
            (valkey && (scheme=="valkey" || scheme=="valkeys"));
        if (!url.isValid() || !acceptedScheme ||
            url.host().isEmpty() || url.port(6379) < 1 || url.port(6379) > 65535 ||
            url.hasQuery() || url.hasFragment() ||
            (!path.isEmpty() && path != "/" && (!path.startsWith('/') || !numeric || db < 0))) {
            setResult("URI 无效。请检查主机、端口和可选的数据库编号。");
            return;
        }
        host_->setText(url.host());
        port_->setValue(url.port(6379));
        database_->setText(numeric ? QString::number(db) : QStringLiteral("0"));
        user_->setText(url.userName(QUrl::FullyDecoded));
        password_->setText(url.password(QUrl::FullyDecoded));
        passwordless_->setChecked(false);
        extra_->savePassword->setChecked(false);
        const bool tls=scheme=="rediss" || scheme=="valkeys";
        tls_->setChecked(tls);
        setResult(tls ? "已填入地址。TLS 将校验服务器身份。" : "已填入连接地址。");
    });
    database_ = new TextInput;
    database_->setObjectName("databasePath");
    user_ = new TextInput;
    user_->setObjectName("connectionUser");
    password_ = new PasswordInput;
    password_->setObjectName("connectionPassword");
    passwordless_ = new CheckBox("此连接无需密码");
    passwordless_->setObjectName("connectionPasswordless");
    path_ = new QWidget;
    auto* pathLayout = inlineRow(path_);
    pathLayout->addWidget(database_, 1);
    browse_ = new PushButton("浏览");
    browse_->setObjectName("browseDatabase");
    buttonIcon(browse_, "folder-open");
    pathLayout->addWidget(browse_);
    generalDatabases_ = new Button("获取数据库列表", "loadGeneralDatabases", QuickActionIcon::Refresh);
    pathLayout->addWidget(generalDatabases_);
    databaseLabel_ = new QLabel;
    databaseLabel_->setBuddy(database_);

    extra_ = new ConnectionOptionsEditor(this);
    extra_->setSshDefaults(sshDefaults_);
    sshEnvironment_ = new quesail::ui::Select(extra_->sshPage);
    sshEnvironment_->setObjectName("sshEnvironmentSelect");
    sshEnvironment_->addItems({"按连接分组", "开发", "测试", "生产"});
    extra_->sshForm->addRow("环境", sshEnvironment_);
    editSshRoute_ = new quesail::ui::PushButton("配置跳板", extra_->sshPage);
    editSshRoute_->setObjectName("editSshRoute");
    extra_->sshForm->addRow("跳板链路", editSshRoute_);
    connect(editSshRoute_, &QPushButton::clicked, this, &ConnectionDialog::editSshRoute);
    updateSshRouteLabel();
    for (auto* formPage : {extra_->advancedPage, extra_->sslPage, extra_->sshPage,
                           extra_->httpPage, extra_->notesPage}) formPage->hide();
    advancedPage_ = extra_->advancedPage;
    auto* advanced = extra_->advancedForm;
    sslPage_ = extra_->sslPage;
    tls_ = extra_->tls;
    tls_->setObjectName("connectionTls");
    extra_->outputContext = [this] {
        quesail::ConnectionProfile value;
        value.name = name_->text();
        value.driver = kind_;
        value.database = database_->text();
        return quesail::ui::exportContext(value);
    };

    oceanBaseMode_ = new Select;
    oceanBaseMode_->setObjectName("oceanBaseTenantMode");
    oceanBaseMode_->addItem("MySQL 模式", QVariant::fromValue(K::OceanBase));
    oceanBaseMode_->addItem("Oracle 模式", QVariant::fromValue(K::OceanBaseOracle));
    h2Mode_ = new Select;
    h2Mode_->setObjectName("h2ConnectionMode");
    h2Mode_->addItems({"TCP 服务", "本地文件"});
    general_->addRow("名称", name_);
    const QString tenantHelp = "选择目标 OceanBase 租户的兼容模式。MySQL 兼容租户请选择 MySQL 模式，"
                               "Oracle 兼容租户请选择 Oracle 模式。此选项决定客户端使用的连接方式与 SQL 方言。";
    auto* tenantLabel = new QWidget;
    auto* tenantLabelLayout = inlineRow(tenantLabel);
    tenantLabelLayout->setSpacing(5);
    auto* tenantName = new QLabel("租户模式");
    tenantName->setBuddy(oceanBaseMode_);
    auto* tenantHint = new QLabel;
    tenantHint->setObjectName("oceanBaseTenantModeHelp");
    tenantHint->setPixmap(quickActionIcon(QuickActionIcon::Help, false).pixmap(QSize(15, 15)));
    tenantHint->setToolTip(Qt::convertFromPlainText(tenantHelp, Qt::WhiteSpaceNormal));
    tenantHint->setAccessibleName("租户模式说明");
    tenantHint->setAccessibleDescription(tenantHelp);
    oceanBaseMode_->setAccessibleName("租户模式");
    oceanBaseMode_->setAccessibleDescription(tenantHelp);
    tenantLabelLayout->addWidget(tenantName);
    tenantLabelLayout->addWidget(tenantHint);
    tenantLabelLayout->addStretch();
    general_->addRow(tenantLabel, oceanBaseMode_);
    general_->addRow("连接方式", h2Mode_);
    general_->addRow("连接类型", extra_->oracleAddress);
    auto* endpointLabel = new QLabel("主机与端口");
    endpointLabel->setBuddy(host_);
    general_->addRow(endpointLabel, endpoint_);
    oracleIdentity_ = new QWidget;
    auto* identityLayout = inlineRow(oracleIdentity_);
    identityLayout->addWidget(extra_->serviceName);
    identityLayout->addWidget(extra_->sid);
    identityLayout->addStretch();
    general_->addRow("连接标识", oracleIdentity_);
    general_->addRow(databaseLabel_, path_);

    credentials_->addRow("用户名", user_);
    credentials_->addRow("密码", password_);
    auto* passwordOptions = new QWidget;
    auto* passwordOptionsLayout = new QVBoxLayout(passwordOptions);
    passwordOptionsLayout->setContentsMargins(0, 0, 0, 0);
    passwordOptionsLayout->setSpacing(7);
    passwordOptionsLayout->addWidget(passwordless_);
    passwordOptionsLayout->addWidget(extra_->savePassword);
    credentials_->addRow(QString{}, passwordOptions);
    credentials_->addRow("角色", extra_->oracleRole);
    credentials_->addRow(QString{}, extra_->externalAuthentication);
    connect(h2Mode_,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this]{
        if(kind_==K::H2){
            database_->clear();
            updateDriver();
        }
    });
    connect(oceanBaseMode_,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this](int index){
        if(index<0 || !quesail::isOceanBase(kind_)) return;
        const auto target=oceanBaseMode_->itemData(index).value<K>();
        if(target!=kind_) chooseDriver(target);
    });
    group_=new quesail::ui::Select;group_->setObjectName("connectionGroup");group_->addItem("我的连接",QString{});for(const auto& g:groups_)group_->addItem(g.name,g.id);advanced->addRow("所属分组",group_);
    version_=new quesail::ui::Select;version_->setObjectName("versionSelect");advanced->addRow("服务端版本",version_);readOnly_=new quesail::ui::CheckBox("使用只读会话");readOnly_->setObjectName("connectionReadOnly");extra_->sessionForm->addRow(readOnly_);
    mongoAuthDatabase_ = new quesail::ui::TextInput;
    mongoAuthDatabase_->setObjectName("mongoAuthDatabase");
    mongoAuthDatabase_->setPlaceholderText("admin");
    advanced->addRow("认证数据库", mongoAuthDatabase_);
    driverNote_=new QLabel;driverNote_->setObjectName("driverStatus");driverNote_->setWordWrap(true);driverNote_->setTextFormat(Qt::PlainText);advanced->addRow("官方驱动",driverNote_);
    QVBoxLayout* databaseColumn;
    databasePage_ = page(databaseColumn, tabs_);
    databasePage_->hide();
    auto* databaseForm = section(databaseColumn, "默认数据库", "database");
    initialDatabase_ = new TextInput;
    initialDatabase_->setObjectName("initialDatabase");
    initialDatabase_->setPlaceholderText("可留空，连接后浏览数据库");
    auto* initialDatabaseRow = new QWidget;
    auto* initialDatabaseLayout = inlineRow(initialDatabaseRow);
    initialDatabaseLayout->addWidget(initialDatabase_, 1);
    initialDatabases_ = new Button("获取数据库列表", "loadInitialDatabases", QuickActionIcon::Refresh);
    initialDatabaseLayout->addWidget(initialDatabases_);
    databaseForm->addRow("初始数据库", initialDatabaseRow);
    const auto clearDatabaseNames = [this] {
        for (auto* edit : {initialDatabase_, database_})
            static_cast<QStringListModel*>(edit->completer()->model())->setStringList({});
    };
    for (auto* edit : {initialDatabase_, database_}) {
        auto* completer = new QCompleter(edit);
        completer->setModel(new QStringListModel(completer));
        completer->setCaseSensitivity(Qt::CaseInsensitive);
        completer->setCompletionMode(QCompleter::UnfilteredPopupCompletion);
        edit->setCompleter(completer);
    }
    for (auto* endpoint : {host_, user_, password_})
        connect(endpoint, &QLineEdit::textChanged, this, clearDatabaseNames);
    connect(port_, QOverload<int>::of(&QSpinBox::valueChanged), this, clearDatabaseNames);
    for (auto* refresh : {generalDatabases_, initialDatabases_})
        connect(refresh, &QToolButton::clicked, this, [this] { loadInitialDatabases(); });
    connect(&service_, &quesail::QueryService::catalogCompleted, this,
            [this](const QString& id, const quesail::CatalogResult& outcome) {
        if (id != databaseListId_ || !databaseListProfile_) return;
        databaseListId_.clear();
        const auto requested = std::exchange(databaseListProfile_, std::nullopt);
        setTesting(false);
        if (*requested != profile()) {
            setResult("连接设置已修改，请刷新数据库列表。");
            return;
        }
        if (outcome.cancelled || !outcome.error.isEmpty()) {
            setResult(outcome.cancelled ? "已停止读取数据库列表" : "读取数据库列表失败：" + outcome.error,
                      outcome.cancelled ? QString{} : QString("#a63d32"));
            return;
        }
        QStringList databases;
        for (const auto& node : outcome.nodes)
            if (node.kind == "database" && !node.name.isEmpty())
                databases << node.name;
        databases.removeDuplicates();
        databases.sort(Qt::CaseInsensitive);
        auto* field = initialDatabaseOnOwnTab(kind_) ? initialDatabase_ : database_;
        auto* completer = field->completer();
        static_cast<QStringListModel*>(completer->model())->setStringList(databases);
        setResult(databases.isEmpty() ? "服务器没有返回可用的数据库"
                                      : QString("已读取 %1 个数据库%2").arg(databases.size()).arg(outcome.truncated ? "（列表已截断）" : ""));
        if (!databases.isEmpty()) {
            field->setFocus();
            completer->setCompletionPrefix({});
            completer->complete();
        }
    });

    auto* actions = new QWidget;
    actions->setObjectName("connectionFooter");
    auto* actionsLayout = new QVBoxLayout(actions);
    actionsLayout->setContentsMargins(22, 11, 22, 11);
    actionsLayout->setSpacing(6);
    settingsLayout->addWidget(actions);
    result_ = new ConnectionStatusLabel(actions);
    actionsLayout->addWidget(result_);
    auto* footer = new QHBoxLayout;
    footer->setSpacing(8);
    actionsLayout->addLayout(footer);

    back_ = new PushButton("上一步", actions);
    back_->setObjectName("connectionBack");
    buttonIcon(back_, "arrow-left");
    if (editing_) back_->hide();
    footer->addWidget(back_);
    drivers_ = new PushButton("驱动与运行时", actions);
    drivers_->setObjectName("manageConnectionDriver");
    buttonIcon(drivers_, "settings-2");
    footer->addWidget(drivers_);
    footer->addStretch();
    auto* settingsCancel = new PushButton("取消", actions);
    settingsCancel->setObjectName("cancelConnection");
    footer->addWidget(settingsCancel);
    connect(settingsCancel, &QPushButton::clicked, this, &ConnectionDialog::reject);
    test_ = new PushButton("测试连接", actions);
    test_->setObjectName("testConnection");
    buttonIcon(test_, "plug-zap");
    footer->addWidget(test_);
    save_ = new PushButton("保存连接", actions);
    save_->setObjectName("saveConnection");
    save_->setProperty("primary", true);
    buttonIcon(save_, "check");
    footer->addWidget(save_);
    for (auto* button : {back_, drivers_, settingsCancel, test_, save_}) {
        button->setAutoDefault(button == save_);
        // Use the painted widget bounds instead of macOS style layout insets.
        button->setAttribute(Qt::WA_LayoutUsesWidgetRect);
        button->setFixedHeight(34);
        footer->setAlignment(button, Qt::AlignVCenter);
    }
    connect(drivers_, &QPushButton::clicked, this, [this] {
        if (!testing_) done(ManageDrivers);
    });
    connect(back_,&QPushButton::clicked,this,&ConnectionDialog::showPicker);connect(passwordless_,&QCheckBox::toggled,this,[this](bool checked){password_->setEnabled(!checked && kind_!=K::SQLite && !(kind_==K::Oracle && extra_->externalAuthentication->isChecked()));if(checked)extra_->savePassword->setChecked(false);extra_->savePassword->setEnabled(!checked && kind_!=K::SQLite && quesail::localSecretStoreAvailable());});
    connect(browse_,&QPushButton::clicked,this,[this]{auto file=QFileDialog::getOpenFileName(this,kind_==K::H2?"选择 H2 数据库":kind_==K::DuckDb?"选择 DuckDB 数据库":kind_==K::Access?"选择 Access 数据库":"选择 SQLite 数据库",database_->text(),kind_==K::H2?"H2 (*.mv.db)":kind_==K::DuckDb?"DuckDB (*.duckdb *.db);;所有文件 (*)":kind_==K::Access?"Access (*.mdb *.accdb)":"SQLite (*.db *.sqlite *.sqlite3);;所有文件 (*)");if(!file.isEmpty())database_->setText(file);});
    connect(save_, &QPushButton::clicked, this, [this] {
        if (validate()) accept();
    });
    connect(test_, &QPushButton::clicked, this, [this] {
        if (testing_ || !validate(false)) return;
        auto candidate = profile();
        const auto overrides = candidate.ssh.sessionOptions;
        if (candidate.driver == K::Ssh && resolveSshRoute_ && !resolveSshRoute_(candidate, true)) return;
        const auto id = QUuid::createUuid().toString();
        if (!service_.testConnection(candidate, id)) {
            setResult("正在处理其他数据库操作，请稍后重试。");
            return;
        }
        testId_ = id;
        candidate.ssh.sessionOptions = overrides;
        testedProfile_ = std::move(candidate);
        setTesting(true);
        setResult("正在测试连接…");
    });
    connect(&service_, &quesail::QueryService::connectionTestCompleted, this,
            [this](const QString& id, const quesail::QueryOutcome& outcome) {
        if (id != testId_ || !testedProfile_) return;
        testId_.clear();
        const auto tested = std::exchange(testedProfile_, std::nullopt);
        setTesting(false);
        if (*tested != profile()) {
            setResult("连接设置已修改，请重新测试。");
            return;
        }
        if (outcome.result.cancelled) {
            setResult("测试已停止");
            return;
        }
        if (!outcome.sshHostKey.isEmpty()) {
            const int hop = outcome.sshHostKeyHop;
            const auto &host = hop >= 0 ? tested->sshJumps.at(hop) : tested->ssh;
            const auto warning = QString("SSH 服务器：%1:%2\n指纹：%3\n\n请通过可信渠道核对指纹。%4")
                .arg(host.host).arg(host.port).arg(outcome.sshFingerprint,
                     outcome.sshHostKeyMismatch ? "已保存的密钥发生变化。是否替换并重新测试？"
                                                : "是否信任此密钥并重新测试？");
            if (quesail::ui::MessageDialog::warning(this, "核对 SSH 主机密钥", warning,
                                     QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes) {
                if (hop < 0) extra_->hostKey = outcome.sshHostKey;
                if (hop < 0 || (trustSshHop_ && trustSshHop_(tested->ssh.jumpIds.at(hop), outcome.sshHostKey))) {
                    test_->click();
                    return;
                }
            }
        }
        if (outcome.result.error.isEmpty())
            setResult(QString("连接成功 · %1 · %2 ms").arg(outcome.serverVersion)
                      .arg(outcome.result.elapsedMs), "#24734b");
        else
            setResult("连接失败：" + outcome.result.error, "#a63d32");
    });
    extra_->changed=[this]{if(!testing_)setResult({});
        if (kind_==K::SQLite) {
            const bool remote=extra_->sshEnabled();
            browse_->setVisible(!remote);
            databaseLabel_->setText(remote?"远端数据库文件：":"数据库文件：");
            database_->setPlaceholderText(remote?"填写 SSH 服务器上的绝对路径":"选择现有 SQLite 数据库文件");
        }
        bool oracle=kind_==K::Oracle;bool tns=oracle && extra_->oracleAddress->currentIndex()==1;host_->setEnabled(!tns);port_->setEnabled(!tns);oracleIdentity_->setEnabled(!tns);if(oracle)databaseLabel_->setText(tns?"网络服务名：":extra_->sid->isChecked()?"SID：":"服务名称：");bool external=oracle && extra_->externalAuthentication->isChecked();user_->setEnabled(!external);password_->setEnabled(!external && !passwordless_->isChecked());extra_->savePassword->setEnabled(!external && !passwordless_->isChecked() && kind_!=K::SQLite && quesail::localSecretStoreAvailable());};
    extra_->changed();
    alignLabels(this);
    auto invalidate=[this]{if(!testing_)setResult({});};for(auto* edit:{host_,database_,initialDatabase_,user_,password_})connect(edit,&QLineEdit::textChanged,this,invalidate);connect(port_,QOverload<int>::of(&QSpinBox::valueChanged),this,invalidate);connect(tls_,&QCheckBox::toggled,this,invalidate);connect(readOnly_,&QCheckBox::toggled,this,invalidate);connect(passwordless_,&QCheckBox::toggled,this,invalidate);
}
void ConnectionDialog::resumeAfterDriverManagement(const QString& jar) {
    if (!jar.isEmpty()) extra_->setJdbcDriverJar(jar);
    for (const auto& entry : quesail::driverRegistry()) if (entry.id == kind_) {
        driverNote_->setText(entry.provider + "\n" + entry.status);
        driverReady_ = entry.ready;
        test_->setEnabled(driverReady_ && !testing_);
        break;
    }
}

void ConnectionDialog::chooseDriver(K kind) {
    if(kind==K::Unknown)return;
    if(kind_!=K::Unknown)drafts_[int(kind_)]=profile();
    auto p=drafts_.value(int(kind),original_);
    if(!drafts_.contains(int(kind)) && quesail::isOceanBase(kind) && quesail::isOceanBase(kind_)) {
        p=drafts_.value(int(kind_));
        p.driver=kind;
        p.database.clear();
        p.user.clear();
        p.password.clear();
        p.advanced.initialSql.clear();
        p.advanced.socketFile.clear();
        p.advanced.charset.clear();
        p.advanced.keepAlive=false;
        p.advanced.compression=false;
        p.ssl.serverName.clear();
        p.http={};
        p.readOnly=false;
        p.savePassword=false;
        p.credentialSource=quesail::CredentialSource::Prompt;
    } else if(!drafts_.contains(int(kind)) && kind!=original_.driver){p.driver=kind;p.database.clear();p.password.clear();p.advanced={};p.ssl={};p.ssh={};p.http={};p.oracle={};p.jdbcDriverJar.clear();p.cacheJava.clear();p.h2File=false;p.iotdbTable=false;p.mongoAuthDatabase.clear();p.databendWarehouse.clear();p.kafkaSasl.clear();p.cnosTenant.clear();p.tdWsLibrary.clear();p.hiveHttpPath.clear();p.hivePrincipal.clear();p.hiveJava.clear();p.hiveKrb5Config.clear();p.cassandraConsistency.clear();p.savePassword=false;if(kind==K::SQLServer || kind==K::Oracle)p.ssl.verification=quesail::SslVerification::Identity;p.version=quesail::DatabaseVersion::Auto;p.user=(kind==K::MySQL || kind==K::MariaDB || kind==K::TiDB)?"root":quesail::usesNativePostgres(kind)?"postgres":kind==K::H2?"sa":"";p.credentialSource=quesail::CredentialSource::Prompt;for(const auto& d:quesail::driverRegistry())if(d.id==kind)p.port=d.defaultPort?d.defaultPort:5432;if(quesail::usesNativePostgres(kind))p.database="postgres";if(kind==K::Oracle)p.database="ORCL";
        if(kind==K::ClickHouse){p.user="default";p.database="default";p.tls=false;}
        if(kind==K::Nats || kind==K::PubSub || kind==K::ServiceBus || kind==K::Sqs || kind==K::Artemis) p.readOnly=true;
        if(kind==K::RocketMq){p.tls=false;p.readOnly=true;p.credentialSource=quesail::CredentialSource::Passwordless;}
        if(kind==K::Kafka || kind==K::ZooKeeper || quesail::isCqlFamily(kind))p.tls=false;
        if(quesail::isHiveThrift(kind))p.database="default";
        if(kind==K::Ignite2 || kind==K::Ignite3){p.database="PUBLIC";p.tls=false;}
        if(kind==K::BigQuery){p.host="bigquery.googleapis.com";p.tls=true;}
        if(quesail::isSpanner(kind)){p.host="spanner.googleapis.com";p.tls=true;p.credentialSource=quesail::CredentialSource::Passwordless;}
        if(quesail::isInterSystems(kind)){p.database="USER";p.tls=false;}
        if(kind==K::Neo4j){p.user="neo4j";p.database="neo4j";p.tls=false;}
        if(kind==K::NebulaGraph){p.user="root";p.tls=false;}
        if (const auto wire=quesail::nativeWireProfile(kind)) {
            p.user=QString::fromLatin1(wire->user);
            p.database=QString::fromLatin1(wire->database);
            p.tls=kind!=K::QuestDb && kind!=K::ManticoreSearch;
        }
        if(quesail::isHttpMetadataService(kind)){
            p.user.clear();
            p.tls=kind==K::Salesforce || kind==K::CloudflareD1 || kind==K::DynamoDb || kind==K::Turso;
            if(kind==K::CloudflareD1)p.host="api.cloudflare.com";
            if(kind==K::ServiceBus){p.host="management.azure.com";p.tls=true;}
            if(kind==K::PubSub){p.host="pubsub.googleapis.com";p.tls=true;}
            if(kind==K::Sqs){p.host="sqs.us-east-1.amazonaws.com";p.database="us-east-1";p.tls=true;}
            if(kind==K::DynamoDb){p.host="dynamodb.us-east-1.amazonaws.com";p.database="us-east-1";}
        }
        if(kind==K::Mqtt){p.user.clear();p.tls=false;p.readOnly=true;}
        if(kind==K::IoTDb){p.user="root";p.tls=false;}
        if(kind==K::Tdengine){p.user="root";p.tls=false;}
        if(kind==K::Access){p.tls=false;p.readOnly=true;p.credentialSource=quesail::CredentialSource::Passwordless;}
        if(kind==K::CnosDb){p.user="root";p.database="public";p.tls=false;}
        if(kind==K::Databend){p.user="root";p.database="default";p.tls=false;}
        if(kind==K::DocumentDb)p.tls=true;
        if(kind==K::MongoDb || kind==K::RabbitMq || quesail::isEtcd(kind) || quesail::isTrinoFamily(kind))p.tls=false;
        if(kind==K::Firebird){p.user="SYSDBA";p.tls=false;}
        if(kind==K::CockroachDb){p.user="root";p.database="defaultdb";}
        if(kind==K::YugabyteDb){p.user="yugabyte";p.database="yugabyte";}
        if(kind==K::OpenGauss)p.database="postgres";
        if(quesail::isAnalyticalMySql(kind))p.user="root";
        if(kind==K::DuckDb)p.tls=false;if((quesail::usesJdbcDriver(kind) && !quesail::isSpanner(kind)) || quesail::isRedisFamily(kind))p.tls=false;}
    kind_=kind;
    redisMode_->setCurrentIndex(int(p.redis.mode));
    redisSeeds_->setText(p.redis.extraSeeds.join(", "));
    redisMaster_->setText(p.redis.sentinelMaster);
    redisSentinelAuth_->setChecked(p.redis.sentinelAuthentication);
    redisSentinelUser_->setText(p.redis.sentinelUser);
    redisSentinelPassword_->setText(p.redis.sentinelPassword);
    sshJumpIds_ = p.ssh.jumpIds;
    sshEnvironment_->setCurrentIndex(int(p.ssh.environment));
    updateSshRouteLabel();
    {QSignalBlocker block(h2Mode_);h2Mode_->setCurrentIndex(p.h2File?1:0);}
    updateDriver();extra_->setProfile(p);mongoAuthDatabase_->setText(p.mongoAuthDatabase);name_->setText(p.name);host_->setText(p.host);port_->setValue(p.port);database_->setText(p.database);initialDatabase_->setText(p.database);user_->setText(p.user);password_->setText(p.password);version_->setCurrentIndex(qMax(0,version_->findData(QVariant::fromValue(p.version))));group_->setCurrentIndex(qMax(0,group_->findData(p.groupId)));tls_->setChecked(p.tls);readOnly_->setChecked(p.readOnly && readOnly_->isEnabled());passwordless_->setChecked(p.credentialSource==quesail::CredentialSource::Passwordless);password_->setEnabled(!passwordless_->isChecked());
    if (picker_) {
        const auto cardKind = quesail::isOceanBase(kind) ? K::OceanBase : kind;
        if (auto* card = picker_->findChild<QToolButton*>("choose_" + quesail::databaseKindKey(cardKind)))
            card->setChecked(true);
    }
}
void ConnectionDialog::updateDriver() {
    const bool standaloneSsh = kind_ == K::Ssh;
    showRow(extra_->sshForm, sshEnvironment_, standaloneSsh);
    showRow(extra_->sshForm, editSshRoute_, standaloneSsh);
    auto moveField = [this, standaloneSsh](QWidget* field, QFormLayout* normal, const QString& label, int sshRow) {
        auto* source = standaloneSsh ? normal : extra_->sshForm;
        auto* target = standaloneSsh ? extra_->sshForm : normal;
        if (!source->labelForField(field)) return;
        auto row = source->takeRow(field);
        delete row.labelItem->widget();
        delete row.labelItem;
        delete row.fieldItem;
        if (standaloneSsh) target->insertRow(sshRow, label, field);
        else if (field == name_) target->insertRow(0, label, field);
        else {
            int position = target->rowCount();
            QFormLayout::ItemRole role;
            target->getWidgetPosition(version_, &position, &role);
            target->insertRow(position, label, field);
        }
    };
    moveField(name_, general_, "名称", 0);
    moveField(group_, extra_->advancedForm, "所属分组", 1);
    name_->setPlaceholderText(standaloneSsh ? "例如：开发服务器" : "例如：本地开发库");
    alignLabels(extra_->sshPage);
    const bool h2=kind_==K::H2, h2File=h2 && h2Mode_->currentIndex()==1;
    const bool local=quesail::isFileDatabase(kind_), dbTab=initialDatabaseOnOwnTab(kind_);
    generalDatabases_->setVisible(!dbTab && listsInitialDatabases(kind_));
    for (auto* field : {initialDatabase_, database_})
        static_cast<QStringListModel*>(field->completer()->model())->setStringList({});
    mongoAuthDatabase_->setVisible(quesail::isMongoFamily(kind_));
    extra_->advancedForm->labelForField(mongoAuthDatabase_)->setVisible(quesail::isMongoFamily(kind_));
    {
        QSignalBlocker block(oceanBaseMode_);
        oceanBaseMode_->setCurrentIndex(kind_==K::OceanBaseOracle?1:0);
        showRow(general_, oceanBaseMode_, quesail::isOceanBase(kind_));
    }
    h2Mode_->setVisible(h2);
    general_->labelForField(h2Mode_)->setVisible(h2);
    user_->setPlaceholderText(quesail::isOceanBase(kind_)?"用户@租户 或 用户@租户#集群":QString{});
    badge_->setPixmap(quesail::ui::databaseIcon(kind_).pixmap(QSize(31, 31)));
    title_->setText(QString(editing_?"编辑连接（%1）":"新建连接（%1）").arg(quesail::databaseKindName(kind_)));
    while (tabs_->count()) tabs_->removeTab(0);
    if (standaloneSsh) {
        for (auto* page : {generalPage_, advancedPage_, sslPage_, databasePage_, extra_->httpPage})
            page->hide();
        tabs_->addTab(extra_->sshPage, icon("terminal"), "SSH");
        tabs_->addTab(extra_->notesPage, icon("sticky-note"), "备注");
        extra_->updateKind(kind_);
        drivers_->hide();
        driverReady_ = quesail::sshAvailable();
        test_->setEnabled(!testing_ && driverReady_);
        if (!testing_) setResult(driverReady_ ? QString{} : QStringLiteral("此构建未包含 SSH 支持"));
        return;
    }
    drivers_->show();
    tabs_->addTab(generalPage_, icon("server"), "常规");
    tabs_->addTab(advancedPage_, icon("sliders-horizontal"), "高级");
    if (dbTab) tabs_->addTab(databasePage_, icon("database"), "数据库");
    if (!quesail::isManualJdbc(kind_) && !local && kind_!=K::Firebird && kind_!=K::ZooKeeper && kind_!=K::RocketMq && kind_!=K::Ignite3 && kind_!=K::IoTDb && (!quesail::usesJdbcCatalog(kind_) || quesail::isSpanner(kind_)) && !quesail::isHiveThrift(kind_))
        tabs_->addTab(sslPage_, icon("shield-check"), "SSL");
    if (!quesail::isManualJdbc(kind_) && (kind_==K::SQLite || !local) && !h2File && kind_!=K::Kafka && kind_!=K::RocketMq && !quesail::isSpanner(kind_) && kind_!=K::BigQuery) tabs_->addTab(extra_->sshPage, icon("terminal"), "SSH");
    if (quesail::isMySqlFamily(kind_) || quesail::usesNativePostgres(kind_) || kind_ == K::SQLite)
        tabs_->addTab(extra_->httpPage, icon("globe"), "HTTP");
    tabs_->addTab(extra_->notesPage, icon("sticky-note"), "备注");
    extra_->updateKind(kind_);
    version_->clear();version_->addItem("自动检测",QVariant::fromValue(quesail::DatabaseVersion::Auto));for(const auto& v:quesail::versionsFor(kind_))version_->addItem(v.name,QVariant::fromValue(v.version));
    const auto httpService = quesail::httpServiceInfo(kind_);
    const bool searchAuthentication = httpService && httpService->auth == quesail::HttpServiceAuth::BasicOrApiKey;
    const bool httpToken = httpService && !searchAuthentication && httpService->auth != quesail::HttpServiceAuth::Basic &&
        httpService->auth != quesail::HttpServiceAuth::Dynamo && httpService->auth != quesail::HttpServiceAuth::Nacos &&
        httpService->auth != quesail::HttpServiceAuth::Influx;
    const bool hasCredentials = !local && kind_ != K::RocketMq && kind_ != K::RavenDb && !quesail::isSpanner(kind_);
    redisUri_->setVisible(quesail::isRedisFamily(kind_));
    const bool redis = quesail::isRedisFamily(kind_);
    const bool sentinel = redis && redisMode_->currentIndex() == int(quesail::RedisMode::Sentinel);
    showRow(general_, redisMode_, redis);
    showRow(general_, redisSeeds_, redis && redisMode_->currentIndex() != int(quesail::RedisMode::Standalone));
    showRow(general_, redisMaster_, sentinel);
    showRow(general_, redisSentinelAuth_, sentinel);
    showRow(general_, redisSentinelUser_, sentinel && redisSentinelAuth_->isChecked());
    showRow(general_, redisSentinelPassword_, sentinel && redisSentinelAuth_->isChecked());
    showRow(general_, endpoint_, !local && !h2File && !quesail::isManualJdbc(kind_));
    credentials_->parentWidget()->setVisible(hasCredentials);
    if (auto* label = qobject_cast<QLabel*>(credentials_->labelForField(user_)))
        label->setText((kind_ == K::DynamoDb || kind_ == K::Sqs) ? "Access Key ID：" : "用户名：");
    showRow(credentials_, user_, kind_ != K::BigQuery && !httpToken);
    user_->setToolTip(searchAuthentication ? "填写用户名可使用密码认证，留空时使用 API 密钥。" : QString{});
    if (auto* label = qobject_cast<QLabel*>(credentials_->labelForField(password_)))
        label->setText(kind_==K::ServiceBus?"Azure ARM 令牌：":kind_==K::BigQuery?"OAuth 访问令牌：":(kind_==K::DynamoDb || kind_==K::Sqs)?"Secret Access Key：":
                       kind_==K::InfluxDb?"密码或 API 令牌：":searchAuthentication?"密码或 API 密钥：":httpToken?"API 密钥或令牌：":"密码：");
    const bool initialPath=kind_!=K::ManticoreSearch && !dbTab && (!httpService || httpService->resourceLabel) && kind_!=K::Mqtt && kind_!=K::Nats && !quesail::isManualJdbc(kind_) && !(kind_==K::OceanBaseOracle || kind_==K::Dameng || kind_==K::RabbitMq || kind_==K::Kafka || kind_==K::RocketMq);
    port_->setToolTip(kind_==K::RocketMq ? "NameServer 端口，默认 9876。需要连通返回的 Broker 地址。" : kind_==K::RabbitMq ? "Management HTTP 端口，默认 15672。HTTPS 请填写管理端监听端口。" : QString{});
    showRow(general_, path_, initialPath);browse_->setVisible(local || h2File);databaseLabel_->setText(httpService && httpService->resourceLabel?QString::fromUtf8(httpService->resourceLabel):(local || h2File)?"数据库文件：":kind_==K::Oracle?"服务名称：":quesail::isRedisFamily(kind_)?"数据库编号：":(kind_==K::Ignite2 || kind_==K::Ignite3 || quesail::isHiveThrift(kind_))?"初始 Schema：":kind_==K::NebulaGraph?"初始图空间：":kind_==K::BigQuery?"项目与数据集：":quesail::isSpanner(kind_)?"数据库资源：":quesail::isInterSystems(kind_)?"Namespace：":quesail::isCqlFamily(kind_)?"初始 Keyspace：":kind_==K::ZooKeeper?"起始节点：":quesail::isEtcd(kind_)?"起始键前缀：":quesail::isTrinoFamily(kind_)?"初始 Catalog：":"初始数据库：");database_->setPlaceholderText(kind_==K::Nacos?"可选，填写有权限的命名空间 ID":kind_==K::Consul?"留空浏览全部键，或输入前缀":kind_==K::ChromaDb?"留空使用默认租户和数据库，或输入租户/数据库":kind_==K::VictoriaMetrics?"单节点留空，集群输入 accountID[:projectID]":kind_==K::InfluxDb3?"查询使用的默认数据库":kind_==K::InfluxDb?"默认组织（2.x）或数据库名称（1.x）":h2File?"选择现有 .mv.db 文件":kind_==K::DuckDb?"选择现有 DuckDB 文件":kind_==K::Access?"选择现有 MDB 或 ACCDB 文件":local?"选择现有 SQLite 数据库文件":kind_==K::Oracle?"例如 FREEPDB1":quesail::isRedisFamily(kind_)?"默认 0":kind_==K::IoTDb?"可选，树模型使用完整路径":kind_==K::BigQuery?"项目，或项目.数据集":quesail::isSpanner(kind_)?"projects/项目/instances/实例/databases/数据库":quesail::isInterSystems(kind_)?"例如 USER 或 %SYS":quesail::isCqlFamily(kind_)?"可选，留空浏览所有 Keyspace":kind_==K::ZooKeeper?"默认 /，请输入绝对 znode 路径":quesail::isEtcd(kind_)?"留空浏览根，或输入前缀":quesail::isTrinoFamily(kind_)?"可选，例如 tpch":kind_==K::Firebird?"服务端数据库别名或文件路径":quesail::isHiveThrift(kind_)?"默认 default":quesail::usesJdbcCatalog(kind_)?"输入数据库名称":"postgres");
    readOnly_->setText(kind_==K::Neo4j?"只读路由":"只读连接");
    readOnly_->setEnabled(kind_==K::Mqtt || kind_==K::PubSub || kind_==K::ServiceBus || kind_==K::Sqs || kind_==K::Artemis || kind_==K::Nats || kind_==K::RabbitMq || kind_==K::RocketMq || kind_==K::Kafka || kind_==K::Pulsar || kind_==K::ZooKeeper || kind_==K::Nacos || kind_==K::Consul || quesail::isEtcd(kind_) || quesail::supportsVectorService(kind_) || kind_==K::ManticoreSearch || kind_==K::Access || kind_==K::DynamoDb || kind_==K::InfluxDb3 || (kind_ != K::Dolt && !quesail::usesPostgresDatabaseCatalogJdbc(kind_) && kind_ != K::TdSql && (quesail::isRedisFamily(kind_) || quesail::supportsSearchIndexManagement(kind_) || kind_==K::Neo4j || (!quesail::isManualJdbc(kind_) && (!quesail::nativeWireProfile(kind_) || quesail::isMySqlFamily(kind_) || quesail::usesPostgresCatalogDdl(kind_)) && kind_!=K::IoTDb && kind_!=K::Tdengine && kind_!=K::Access && kind_!=K::CnosDb && kind_!=K::Databend && !quesail::isTrinoFamily(kind_) && !quesail::usesSchemaAtConnection(kind_) && kind_!=K::SQLServer && !quesail::isCommandDatabase(kind_) && kind_!=K::ClickHouse))));if(!readOnly_->isEnabled())readOnly_->setChecked(false);
    const bool oracle = kind_ == K::Oracle;
    showRow(general_, extra_->oracleAddress, oracle);
    showRow(general_, oracleIdentity_, oracle);
    showRow(credentials_, extra_->oracleRole, oracle);
    showRow(credentials_, extra_->externalAuthentication, oracle);
    extra_->savePassword->setVisible(hasCredentials);

    driverReady_ = false;
    for (const auto& driver : quesail::driverRegistry()) {
        if (driver.id != kind_) continue;
        driverNote_->setText(driver.provider + "\n" + driver.status);
        driverReady_ = driver.ready;
        break;
    }
    database_->setReadOnly(original_.id == "harbor-demo");
    browse_->setEnabled(original_.id != "harbor-demo");
    back_->setEnabled(!testing_ && original_.id != "harbor-demo");
    test_->setEnabled(!testing_ && driverReady_);
    if (!testing_) setResult({});
}
void ConnectionDialog::showSettings() {
    if (picker_ && pages_->currentWidget() == picker_) {
        if (pendingKind_ == K::Unknown)
            return;
        if (!settings_)
            buildSettings();
        const auto activeCard = quesail::isOceanBase(kind_) ? K::OceanBase : kind_;
        if (pendingKind_ != activeCard)
            chooseDriver(pendingKind_);
        next_->setDefault(false);
    }
    pages_->setCurrentWidget(settings_);
    name_->setFocus();
    save_->setDefault(true);
}

void ConnectionDialog::showPicker() {
    if (!picker_ || testing_)
        return;
    pages_->setCurrentWidget(picker_);
    if (settings_)
        save_->setDefault(false);
    next_->setDefault(true);
}

quesail::ConnectionProfile ConnectionDialog::profile() const {
    if (!settings_) {
        auto profile = original_;
        profile.driver = K::Unknown;
        return profile;
    }
    if (kind_ == K::Ssh) {
        quesail::ConnectionProfile p;
        p.driver = K::Ssh;
        extra_->apply(p);
        p.ssh.jumpIds = sshJumpIds_;
        p.ssh.environment = quesail::SshEnvironment(sshEnvironment_->currentIndex());
        p.id = original_.id;
        p.name = name_->text().trimmed();
        p.groupId = group_->currentData().toString();
        p.credentialStorePath = original_.credentialStorePath;
        p.host = p.ssh.host;
        p.port = p.ssh.port;
        p.user = p.ssh.user;
        p.tls = false;
        p.credentialSource = p.ssh.savePassword || p.ssh.savePassphrase
            ? quesail::CredentialSource::LocalEncrypted : quesail::CredentialSource::Prompt;
        p.secretsLoaded = original_.secretsLoaded || p.ssh.password != original_.ssh.password ||
            p.ssh.passphrase != original_.ssh.passphrase;
        return p;
    }
    auto p=original_;
    p.redis = {};
    if (quesail::isRedisFamily(kind_)) {
        p.redis.mode = quesail::RedisMode(redisMode_->currentIndex());
        if (p.redis.mode != quesail::RedisMode::Standalone) {
            for (const auto &seed : redisSeeds_->text().split(','))
                if (!seed.trimmed().isEmpty()) p.redis.extraSeeds << seed.trimmed();
        }
        if (p.redis.mode == quesail::RedisMode::Sentinel) {
            p.redis.sentinelMaster = redisMaster_->text().trimmed();
            p.redis.sentinelAuthentication = redisSentinelAuth_->isChecked();
            p.redis.sentinelUser = redisSentinelUser_->text().trimmed();
            if (p.redis.sentinelAuthentication) p.redis.sentinelPassword = redisSentinelPassword_->text();
        }
    }
    extra_->apply(p);p.name=name_->text().trimmed();p.groupId=group_->currentData().toString();p.driver=kind_;p.h2File=kind_==K::H2 && h2Mode_->currentIndex()==1;p.version=version_->currentData().value<quesail::DatabaseVersion>();p.host=host_->text().trimmed();p.port=port_->value();p.database=(quesail::isMySqlFamily(kind_) || quesail::isAnalyticalMySql(kind_) || kind_==K::SQLServer?initialDatabase_:database_)->text().trimmed();p.mongoAuthDatabase=quesail::isMongoFamily(kind_)?mongoAuthDatabase_->text().trimmed():QString{};p.user=user_->text().trimmed();p.password=password_->text();p.tls=tls_->isChecked();p.readOnly=readOnly_->isEnabled() && readOnly_->isChecked();p.savePassword=p.savePassword && !passwordless_->isChecked() && !(p.driver==K::Oracle && p.oracle.externalAuthentication);p.credentialSource=passwordless_->isChecked()?quesail::CredentialSource::Passwordless:(p.savePassword || p.ssh.savePassword || p.ssh.savePassphrase || p.http.savePassword || p.ssl.saveDamengKeystorePassword)?quesail::CredentialSource::LocalEncrypted:quesail::CredentialSource::Prompt;p.secretsLoaded=original_.secretsLoaded || password_->isModified() || p.password!=original_.password || p.ssh.password!=original_.ssh.password || p.ssh.passphrase!=original_.ssh.passphrase || p.http.password!=original_.http.password || p.ssl.damengKeystorePassword!=original_.ssl.damengKeystorePassword;p.credentialContainer.clear();p.credentialVariable.clear();if(p.driver==K::OceanBaseOracle || p.driver==K::Dameng || p.driver==K::ManticoreSearch || quesail::isManualJdbc(p.driver))p.database.clear();if(p.driver!=original_.driver){p.detectedVersion=quesail::DatabaseVersion::Unknown;p.serverVersion.clear();}if(quesail::usesNativePostgres(p.driver) && p.database.isEmpty())p.database="postgres";if(p.h2File){p.ssh.enabled=false;if(!p.database.isEmpty())p.database=QFileInfo(p.database).absoluteFilePath();}if((quesail::usesJdbcCatalog(p.driver) && !quesail::isSpanner(p.driver)) || p.driver==K::Firebird)p.tls=false;if(quesail::isFileDatabase(p.driver) && !p.http.enabled && !p.ssh.enabled && !p.database.isEmpty())p.database=QFileInfo(p.database).absoluteFilePath();return p;
}

void ConnectionDialog::configureSshRoutes(const QVector<quesail::ConnectionProfile> &profiles, const QString &id,
        std::function<bool(quesail::ConnectionProfile &, bool)> resolve,
        std::function<bool(const QString &, const QString &)> trust) {
    resolveSshRoute_ = std::move(resolve);
    trustSshHop_ = std::move(trust);
    for (const auto &candidate : profiles)
        if (candidate.driver == K::Ssh && candidate.id != id)
            sshRouteChoices_.insert(candidate.id, QString("%1  (%2@%3:%4)")
                .arg(candidate.name, candidate.ssh.user, candidate.ssh.host).arg(candidate.ssh.port));
    updateSshRouteLabel();
}

void ConnectionDialog::setSshDefaults(const quesail::SshSessionOptions &options) {
    sshDefaults_ = options;
    if (extra_) extra_->setSshDefaults(options);
}

void ConnectionDialog::updateSshRouteLabel() {
    if (!editSshRoute_) return;
    QStringList chain{QStringLiteral("本机")};
    for (const auto &id : sshJumpIds_) chain << sshRouteChoices_.value(id, QStringLiteral("连接已移除"));
    chain << QStringLiteral("目标主机");
    const auto route = chain.join("  →  ");
    editSshRoute_->setText(sshJumpIds_.isEmpty() ? QStringLiteral("直连 · 配置跳板")
        : QString("%1 层跳板 · 编辑链路").arg(sshJumpIds_.size()));
    editSshRoute_->setToolTip(Qt::convertFromPlainText(route));
    editSshRoute_->setAccessibleDescription(route);
}

void ConnectionDialog::editSshRoute() {
    using namespace quesail::ui;
    Dialog dialog(this);
    dialog.setWindowTitle("SSH 跳板链路");
    dialog.resize(520, 380);
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(new QLabel("本机 → 按下列顺序连接跳板 → 目标主机", &dialog));
    auto *route = new QListWidget(&dialog);
    route->setObjectName("sshJumpRoute");
    route->setDragDropMode(QAbstractItemView::InternalMove);
    layout->addWidget(route, 1);
    auto *row = new QHBoxLayout;
    auto *choices = new Select(&dialog);
    for (auto entry = sshRouteChoices_.cbegin(); entry != sshRouteChoices_.cend(); ++entry)
        choices->addItem(entry.value(), entry.key());
    row->addWidget(choices, 1);
    auto *add = new PushButton("添加跳板", &dialog);
    auto *remove = new PushButton("移除", &dialog);
    row->addWidget(add);
    row->addWidget(remove);
    layout->addLayout(row);
    auto append = [&](const QString &id) {
        auto *item = new QListWidgetItem(sshRouteChoices_.value(id, QStringLiteral("连接已移除")), route);
        item->setData(Qt::UserRole, id);
        route->setCurrentItem(item);
    };
    for (const auto &id : sshJumpIds_) append(id);
    auto update = [&] {
        bool available = choices->currentIndex() >= 0 && route->count() < quesail::maxSshJumpHosts;
        for (int index = 0; index < route->count() && available; ++index)
            if (route->item(index)->data(Qt::UserRole) == choices->currentData()) available = false;
        add->setEnabled(available);
        remove->setEnabled(route->currentRow() >= 0);
    };
    connect(choices, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, update);
    connect(route, &QListWidget::currentRowChanged, &dialog, update);
    connect(add, &QPushButton::clicked, &dialog, [&] { append(choices->currentData().toString()); update(); });
    connect(remove, &QPushButton::clicked, &dialog, [&] { delete route->takeItem(route->currentRow()); update(); });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Save)->setText("保存链路");
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &Dialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &Dialog::reject);
    layout->addWidget(buttons);
    update();
    if (dialog.exec() != QDialog::Accepted) return;
    sshJumpIds_.clear();
    for (int index = 0; index < route->count(); ++index) sshJumpIds_ << route->item(index)->data(Qt::UserRole).toString();
    updateSshRouteLabel();
    setResult({});
}
bool ConnectionDialog::validate(bool requireName) {
    auto p=profile();QString error;QWidget* focus=nullptr;
    if(requireName && p.name.isEmpty()){error="请填写连接名称。";focus=name_;}else if(kind_==K::Unknown){showPicker();return false;}else if(p.driver==K::Ssh){tabs_->setCurrentWidget(extra_->sshPage);}else if(p.driver==K::SQLite && !p.http.enabled && !p.ssh.enabled && (database_->text().trimmed().isEmpty() || !QFileInfo(p.database).isFile())){error="请选择已存在的 SQLite 数据库文件。";focus=database_;}else if(!quesail::isFileDatabase(p.driver) && !p.h2File && p.host.isEmpty() && !quesail::isManualJdbc(p.driver) && !(p.driver==K::Oracle && p.oracle.addressKind==quesail::OracleAddressKind::TNS)){error="请填写主机。";focus=host_;}else if(p.driver==K::Oracle && p.database.isEmpty()){error="请填写 Oracle 服务名称。";focus=database_;}
    if(error.isEmpty()){try{quesail::validateConnectionOptions(p);return true;}catch(const std::exception& e){error=QString::fromUtf8(e.what());}}tabs_->setCurrentWidget(p.driver==K::Ssh?extra_->sshPage:p.driver==K::Dameng && error.contains(".keystore")?sslPage_:quesail::usesJdbcDriver(p.driver) && (quesail::isManualJdbc(p.driver) || error.contains("JDBC JAR"))?advancedPage_:generalPage_);setResult(error, "#a63d32");if(focus)focus->setFocus();return false;
}
void ConnectionDialog::setResult(const QString& text, const QString& color) {
    result_->setMessageColor(color);
    result_->setMessage(text);
}

void ConnectionDialog::loadInitialDatabases() {
    if (testing_ || !listsInitialDatabases(kind_) || !validate(false)) return;
    const auto requested = profile();
    auto discovery = requested;
    discovery.database = quesail::usesNativePostgres(kind_) ? "postgres" : QString{};
    if (quesail::usesPostgresDatabaseCatalogJdbc(kind_))
        discovery.database = requested.database;
    discovery.advanced.initialSql.clear();
    quesail::CatalogNode root;
    root.kind = "connection";
    const auto id = QUuid::createUuid().toString();
    if (!service_.catalog(discovery, root, id, true)) {
        setResult("正在处理其他数据库操作，请稍后刷新。");
        return;
    }
    databaseListId_ = id;
    databaseListProfile_ = requested;
    setTesting(true);
    setResult("正在读取数据库列表…");
}

void ConnectionDialog::setTesting(bool value) {
    testing_ = value;
    back_->setEnabled(!value && original_.id != "harbor-demo");
    drivers_->setEnabled(!value);
    save_->setEnabled(!value);
    test_->setEnabled(!value && driverReady_);
    generalDatabases_->setEnabled(!value && driverReady_);
    initialDatabases_->setEnabled(!value && driverReady_);
}
void ConnectionDialog::reject(){if(testing_)service_.cancel();Dialog::reject();}
