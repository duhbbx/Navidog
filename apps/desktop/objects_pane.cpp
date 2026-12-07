#include "objects_pane.hpp"
#include "navidog/sequence_design.hpp"
#include "navidog/source_design.hpp"
#include "components.hpp"
#include "editor.hpp"
#include <QApplication>
#include <QClipboard>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QScrollArea>
#include <QSet>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QSplitter>
#include <QStandardItemModel>
#include <QTableView>
#include <QTabWidget>
#include <QUuid>
#include <QVBoxLayout>
namespace {
QString kindTitle(const QString &kind) {
  if (kind == "mongoCollection")
    return "集合";
  if (kind == "redisKey")
    return "Redis 键";
  if (kind == "table")
    return "表";
  if (kind == "materializedView")
    return "物化视图";
  if (kind == "view")
    return "视图";
  if (kind == "function" || kind == "builtin")
    return "函数";
  if (kind == "trigger") return "触发器";
  if (kind == "package") return "包";
  if (kind == "packageSpec") return "包头";
  if (kind == "packageBody") return "包体";
  if (kind == "sequence") return "序列";
  if (kind == "procedure")
    return "存储过程";
  if (kind == "tableGroup")
    return "表分组";
  if (kind == "database")
    return "数据库";
  if (kind == "schema")
    return "Schema";
  return kind;
}

bool sameObject(const navidog::CatalogNode &a, const navidog::CatalogNode &b) {
  return a.kind == b.kind && a.database == b.database && a.schema == b.schema &&
         a.name == b.name && a.object == b.object && a.key == b.key;
}

QLabel *inspectionLabel(const QString &name = {}) {
  auto *label = new QLabel;
  label->setObjectName(name);
  label->setTextFormat(Qt::PlainText);
  label->setWordWrap(true);
  return label;
}

constexpr int sortRole = Qt::UserRole + 1;
QStandardItem *textItem(const QString &value) {
  auto *item = new QStandardItem(value);
  item->setData(value, sortRole);
  item->setToolTip(value);
  return item;
}
} // namespace
ObjectsPane::ObjectsPane(QWidget *parent) : WorkspacePane(parent) {
  setObjectName("objectsBrowser");
  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  auto *toolbar = new QWidget;
  toolbar->setObjectName("objectsToolbar");
  auto *tools = new QHBoxLayout(toolbar);
  navidog::ui::compactToolbarRow(tools, 3, 3);
  auto control = [&](QString label, QString name, navidog::ui::QuickActionIcon icon) {
    auto *value = new navidog::ui::Button(label, name, icon);
    tools->addWidget(value);
    return value;
  };
  open_ = control("打开", "openBrowserObject", navidog::ui::QuickActionIcon::Open);
  design_ = control("设计", "designBrowserObject", navidog::ui::QuickActionIcon::EditTable);
  create_ = control("新建对象", "newBrowserObject", navidog::ui::QuickActionIcon::Add);
  remove_ = control("删除", "deleteBrowserObject", navidog::ui::QuickActionIcon::Remove);
  refresh_ = control("刷新", "refreshBrowserObjects", navidog::ui::QuickActionIcon::Refresh);
  tools->addStretch();
  connection_ = new navidog::ui::ContextSelect;
  connection_->setObjectName("objectConnection");
  connection_->setAccessibleName("连接");
  connection_->setSearchPlaceholder("搜索连接");
  connection_->setMaximumWidth(170);
  scope_ = new navidog::ui::ContextSelect;
  scope_->setObjectName("objectScope");
  scope_->setMaximumWidth(190);
  tools->addWidget(connection_);
  tools->addWidget(scope_);
  connect(connection_, qOverload<int>(&QComboBox::activated), this, [this](int index) {
    emit connectionRequested(connection_->itemData(index).toString());
  });
  connect(scope_, qOverload<int>(&QComboBox::activated), this, [this](int index) {
    const auto node = scope_->itemData(index).value<navidog::CatalogNode>();
    if (!node.kind.isEmpty()) emit scopeRequested(node);
  });
  auto *filter = new navidog::ui::TextInput;
  filter->setObjectName("objectListFilter");
  filter->setPlaceholderText("筛选对象…");
  filter->setClearButtonEnabled(true);
  filter->addAction(navidog::ui::quickActionIcon(navidog::ui::QuickActionIcon::Search, false),
                    QLineEdit::LeadingPosition);
  filter->setMaximumWidth(240);
  tools->addWidget(filter);
  layout->addWidget(toolbar);
  auto *split = new QSplitter;
  split->setObjectName("objectBrowserSplit");
  split->setChildrenCollapsible(false);
  list_ = new navidog::ui::ObjectGrid;
  list_->setObjectName("objectList");
  model_ = new QStandardItemModel(this);
  proxy_ = new QSortFilterProxyModel(this);
  proxy_->setSourceModel(model_);
  proxy_->setSortRole(sortRole);
  proxy_->setFilterKeyColumn(-1);
  proxy_->setFilterCaseSensitivity(Qt::CaseInsensitive);
  list_->setModel(proxy_);
  list_->setSelectionBehavior(QAbstractItemView::SelectRows);
  list_->setSelectionMode(QAbstractItemView::SingleSelection);
  list_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  list_->setAlternatingRowColors(true);
  list_->setSortingEnabled(true);
  list_->sortByColumn(0, Qt::AscendingOrder);
  list_->verticalHeader()->hide();
  list_->verticalHeader()->setDefaultSectionSize(24);
  list_->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft |
                                                 Qt::AlignVCenter);
  list_->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
  list_->horizontalHeader()->setStretchLastSection(true);
  configureColumns();
  split->addWidget(list_);
  auto *details = new QFrame;
  details->setObjectName("objectBrowserDetails");
  details->setMinimumWidth(245);
  auto *detailsLayout = new QVBoxLayout(details);
  detailsLayout->setContentsMargins(12, 11, 12, 8);
  detailsLayout->setSpacing(9);
  auto *identity = new QHBoxLayout;
  identity->setSpacing(8);
  inspectorIcon_ = new QLabel;
  inspectorIcon_->setFixedSize(26, 26);
  identity->addWidget(inspectorIcon_, 0, Qt::AlignTop);
  auto *titles = new QVBoxLayout;
  titles->setSpacing(2);
  inspectorName_ = inspectionLabel("objectInspectorName");
  inspectorScope_ = inspectionLabel("objectInspectorScope");
  for (auto *label : {inspectorName_, inspectorScope_}) {
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    titles->addWidget(label);
  }
  identity->addLayout(titles, 1);
  detailsLayout->addLayout(identity);

  inspector_ = new QTabWidget;
  inspector_->setObjectName("objectInspectorTabs");
  auto *scroll = new QScrollArea;
  scroll->setWidgetResizable(true);
  scroll->setFrameShape(QFrame::NoFrame);
  scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  auto *propertyPage = new QWidget;
  properties_ = new QFormLayout(propertyPage);
  properties_->setContentsMargins(9, 9, 9, 9);
  properties_->setHorizontalSpacing(9);
  properties_->setVerticalSpacing(7);
  properties_->setRowWrapPolicy(QFormLayout::WrapLongRows);
  properties_->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
  scroll->setWidget(propertyPage);
  using Icon = navidog::ui::QuickActionIcon;
  inspector_->addTab(scroll, navidog::ui::quickActionIcon(Icon::Info, false), "属性");

  auto *definitionPage = new QWidget;
  auto *definitionLayout = new QVBoxLayout(definitionPage);
  definitionLayout->setContentsMargins(0, 5, 0, 0);
  definitionLayout->setSpacing(2);
  auto *definitionTools = new QHBoxLayout;
  definitionStatus_ = inspectionLabel("objectDefinitionStatus");
  definitionStatus_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  definitionTools->addWidget(definitionStatus_, 1);
  reloadDefinition_ = new navidog::ui::Button("刷新", "reloadObjectDefinition", Icon::Refresh);
  reloadDefinition_->setToolTip("重新读取对象定义");
  definitionTools->addWidget(reloadDefinition_, 0, Qt::AlignTop);
  definitionLayout->addLayout(definitionTools);
  definition_ = new SqlReadOnlyView;
  definition_->setObjectName("objectDefinitionPreview");
  definition_->setMinimumWidth(0);
  definitionLayout->addWidget(definition_->withActions(), 1);
  inspector_->addTab(definitionPage, navidog::ui::quickActionIcon(Icon::Document, false), "DDL");
  detailsLayout->addWidget(inspector_, 1);
  split->addWidget(details);
  split->setStretchFactor(0, 1);
  split->setStretchFactor(1, 0);
  split->setSizes({850, 285});
  layout->addWidget(split, 1);
  count_ = new QLabel("请选择导航树中的表、视图、函数或存储过程目录");
  count_->setObjectName("objectBrowserCount");
  count_->setContentsMargins(12, 6, 12, 6);
  layout->addWidget(count_);
  connect(filter, &QLineEdit::textChanged, this, [this](const QString &text) {
    proxy_->setFilterFixedString(text);
    updateSelection();
    updateCount();
  });
  detailsTimer_.setSingleShot(true);
  detailsTimer_.setInterval(220);
  connect(&detailsTimer_, &QTimer::timeout, this, &ObjectsPane::requestDefinition);
  connect(inspector_, &QTabWidget::currentChanged, this, &ObjectsPane::scheduleDefinition);
  connect(reloadDefinition_, &QToolButton::clicked, this, [this] {
    resetInspection();
    requestDefinition();
  });
  connect(list_->selectionModel(), &QItemSelectionModel::currentChanged, this,
          [this] { updateSelection(); });
  connect(list_, &QTableView::doubleClicked, this,
          [this](const QModelIndex &index) {
            list_->afterDoubleClick(
                index, [this](const QModelIndex &activated) {
                  const auto node = activated.siblingAtColumn(0)
                                        .data(Qt::UserRole)
                                        .value<navidog::CatalogNode>();
                  if (open_->isEnabled() && !node.object.isEmpty())
                    emit actionRequested("open", node);
                });
          });
  for (auto pair : {qMakePair(open_, QString("open")),
                    qMakePair(design_, QString("design")),
                    qMakePair(remove_, QString("delete"))})
    connect(pair.first, &QToolButton::clicked, this,
            [this, action = pair.second] {
              emit actionRequested(action, selectedNode());
            });
  connect(create_, &QToolButton::clicked, this,
          [this] { emit actionRequested("create", folder); });
  connect(refresh_, &QToolButton::clicked, this, [this] {
    resetInspection();
    updateProperties();
    emit actionRequested("refresh", folder);
    scheduleDefinition();
  });
  list_->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(list_, &QWidget::customContextMenuRequested, this,
          [this](QPoint position) {
            auto index = list_->indexAt(position);
            if (index.isValid())
              list_->setCurrentIndex(index);
            emit contextRequested(index.isValid() ? selectedNode() : folder,
                                  list_->viewport()->mapToGlobal(position));
          });
  auto *copy = new QShortcut(QKeySequence::Copy, list_);
  connect(copy, &QShortcut::activated, this, [this] {
    auto n = selectedNode();
    if (!n.object.isEmpty())
      QApplication::clipboard()->setText(n.object);
  });
  auto *enter = new QShortcut(QKeySequence(Qt::Key_Return), list_);
  connect(enter, &QShortcut::activated, this, [this] {
    if (open_->isEnabled())
      emit actionRequested("open", selectedNode());
  });
  updateSelection();
}
void ObjectsPane::setContext(const navidog::ConnectionProfile &p,
                             const navidog::CatalogNode &node) {
  const bool changed = profileId != p.id || driver_ != p.driver || folder.kind != node.kind ||
                       folder.database != node.database ||
                       folder.schema != node.schema || folder.key != node.key;
  profileId = p.id;
  database = node.database;
  folder = node;
  connectionName_ = p.name;
  driver_ = p.driver;
  definition_->setDatabaseKind(driver_);
  contextAvailable_ = true;
  if (changed) {
    waitingForFolder = false;
    const QSignalBlocker blocker(list_->selectionModel());
    list_->setCurrentIndex({});
    list_->clearSelection();
    findChild<QLineEdit *>("objectListFilter")->clear();
  }
  const bool statistics = navidog::isMySqlFamily(driver_) &&
                          (node.kind == "tables" || node.kind == "tableGroup");
  if (showTableStatistics_ != statistics) {
    showTableStatistics_ = statistics;
    configureColumns();
  }
  const bool tables = node.kind == "tables" || node.kind == "tableGroup";
  if (tables)
    definitionOnly_ = navidog::usesExtendedCatalog(p.driver) && !navidog::hasExtendedTableDesigner(p.driver);
  else if (node.kind == "sequences")
    definitionOnly_ = !navidog::supportsSequenceAlter(p.driver);
  else {
    auto type = node.kind;
    if (type.endsWith('s')) type.chop(1);
    definitionOnly_ = !navidog::supportsSourceDesign(p.driver, type);
  }
  const bool sequenceActions = node.kind == "sequences" && navidog::supportsSequences(p.driver);
  writable_ = !p.readOnly && !p.http.enabled && !navidog::isCommandDatabase(p.driver) &&
              (!definitionOnly_ || sequenceActions);
  design_->setText(node.kind=="sequences" ? "参数" : definitionOnly_ ? "定义" : "设计");
  create_->setText(node.kind == "tables" || node.kind == "tableGroup" ? "新建表"
                   : node.kind == "views"     ? "新建视图"
                   : node.kind == "materializedViews" ? "新建物化视图"
                   : node.kind == "functions" ? "新建函数"
                   : node.kind == "triggers" ? "新建触发器"
                   : node.kind == "packages" ? "新建包"
                   : node.kind == "sequences" ? "新建序列"
                                              : "新建存储过程");
  updateSelection();
}
void ObjectsPane::setContextChoices(const QVector<navidog::ConnectionProfile>& connections,
                                    const QVector<navidog::CatalogNode>& scopes, bool available,
                                    bool showCurrent) {
  contextAvailable_ = available;
  const QSignalBlocker connectionUpdates(connection_);
  const QSignalBlocker scopeUpdates(scope_);
  connection_->clear();
  for (const auto& connection : connections)
    connection_->addItem(navidog::ui::connectionListIcon(connection.driver), connection.name, connection.id);
  connection_->setCurrentIndex(connection_->findData(profileId));
  connection_->setToolTip(connection_->currentText().toHtmlEscaped());

  const bool schemaOnly = navidog::usesSchemaAtConnection(driver_) || driver_ == navidog::DatabaseKind::DuckDb;
  const QString scopeLabel = schemaOnly ? "Schema" : "数据库 / Schema";
  scope_->setAccessibleName(scopeLabel);
  scope_->setSearchPlaceholder("搜索" + scopeLabel);
  scope_->clear();
  scope_->setPlaceholderText({});
  int selection = -1;
  if (!available && folder.database.isEmpty() && folder.schema.isEmpty())
    scope_->addItem("选择" + scopeLabel);
  for (const auto& node : scopes) {
    if (schemaOnly && node.kind != "schema") continue;
    const auto label = node.schema.isEmpty() ? node.name
        : schemaOnly || node.database.isEmpty() ? node.schema : node.database + " / " + node.schema;
    if (node.database == folder.database && node.schema == folder.schema)
      selection = scope_->count();
    scope_->addItem(navidog::ui::objectIcon(node.kind, true), label, QVariant::fromValue(node));
  }
  if (selection < 0 && (!folder.database.isEmpty() || !folder.schema.isEmpty())) {
    const auto label = folder.schema.isEmpty() ? folder.database : folder.schema;
    if (showCurrent) {
      selection = scope_->count();
      scope_->addItem(label);
    } else {
      scope_->setPlaceholderText(label);
    }
  }
  scope_->setCurrentIndex(selection < 0 && showCurrent ? 0 : selection);
  scope_->setVisible(!scopes.isEmpty() || !folder.database.isEmpty() || !folder.schema.isEmpty()
                     || schemaOnly || !available);
  scope_->setToolTip((showCurrent ? scope_->currentText() : scope_->placeholderText()).toHtmlEscaped());
  connection_->refreshDisplay();
  scope_->refreshDisplay();
  updateCount();
  updateSelection();
}

void ObjectsPane::setNodes(const QVector<navidog::CatalogNode> &nodes,
                           bool loaded, bool truncated) {
  loaded_ = loaded;
  truncated_ = truncated;
  total_ = nodes.size();
  const auto previous = selectedNode();
  const QSignalBlocker blocker(list_->selectionModel());
  model_->removeRows(0, model_->rowCount());
  int selected = -1;
  for (const auto &node : nodes) {
    auto *name = textItem(navidog::catalogNodeLabel(node));
    name->setIcon(navidog::ui::objectIcon(node.kind));
    name->setData(QVariant::fromValue(node), Qt::UserRole);
    QList<QStandardItem *> row{name};
    if (showTableStatistics_) {
      for (const auto &field : navidog::catalogTableFields()) {
        if (!field.listWidth) continue;
        const auto raw = node.tableProperties.value(field.key);
        const auto value = navidog::catalogTableValue(field, raw);
        auto *cell = textItem(value.isEmpty() ? QString("—") : value);
        if (field.format != navidog::CatalogTableField::Format::Text) {
          cell->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
          cell->setData(value.isEmpty() ? QVariant{} : QVariant::fromValue(raw.toULongLong()), sortRole);
          if (!value.isEmpty())
            cell->setToolTip(navidog::catalogTableValue(field, raw, true));
        } else cell->setData(raw, sortRole);
        row.append(cell);
      }
    } else {
      row << textItem(kindTitle(node.kind))
          << textItem(node.schema.isEmpty() ? node.database : node.schema)
          << textItem(node.detail);
    }
    model_->appendRow(row);
    if (sameObject(node, previous))
      selected = model_->rowCount() - 1;
  }
  if (selected >= 0)
    list_->setCurrentIndex(proxy_->mapFromSource(model_->index(selected, 0)));
  updateCount();
  updateSelection();
}

void ObjectsPane::configureColumns() {
  QStringList labels{"名称"};
  QVector<int> widths{showTableStatistics_ ? 220 : 245};
  if (showTableStatistics_) {
    for (const auto &field : navidog::catalogTableFields()) {
      if (!field.listWidth) continue;
      labels << QString::fromUtf8(field.label);
      widths << field.listWidth;
    }
  } else {
    labels << "类型" << "Schema / 数据库" << "说明 / 参数";
    widths << 84 << 140 << 165;
  }
  model_->setColumnCount(labels.size());
  model_->setHorizontalHeaderLabels(labels);
  if (showTableStatistics_)
    model_->horizontalHeaderItem(1)->setToolTip("来自数据库目录的统计，InnoDB 等引擎可能返回估算值。");
  for (int i = 0; i < widths.size(); ++i)
    list_->setColumnWidth(i, widths.at(i));
  list_->sortByColumn(0, Qt::AscendingOrder);
}
navidog::CatalogNode ObjectsPane::selectedNode() const {
  auto index = list_->currentIndex();
  if (!index.isValid())
    return {};
  auto source = proxy_->mapToSource(index);
  return model_->index(source.row(), 0)
      .data(Qt::UserRole)
      .value<navidog::CatalogNode>();
}
void ObjectsPane::setBusy(bool value) {
  busy_ = value;
  updateSelection();
}
void ObjectsPane::updateSelection() {
  const auto node = selectedNode();
  const bool selected =
      QStringList{"table", "view", "materializedView", "function", "procedure", "trigger", "sequence", "package", "builtin", "mongoCollection", "redisKey"}.contains(node.kind);
  open_->setEnabled(!busy_ && selected);
  const bool specialView=driver_==navidog::DatabaseKind::ClickHouse && node.kind=="view" && !node.detail.isEmpty() && node.detail!="View";
  const bool metadataOnly=(driver_==navidog::DatabaseKind::SQLite && node.kind=="builtin") || (navidog::isRoutineObject(node.kind) && !navidog::supportsSourceDesign(driver_,node.kind) && navidog::supportsObjectProperties(driver_,node.kind));
  design_->setText(node.kind=="sequence" ? "参数" : node.kind == "materializedView" || metadataOnly ? "属性" : definitionOnly_ ? "定义" : "设计");
  design_->setEnabled(!busy_ && selected && !specialView && (writable_ || definitionOnly_ || metadataOnly || node.kind=="sequence" || node.kind == "materializedView" || (node.kind=="view" && navidog::supportsSourceDesign(driver_,"view"))));
  remove_->setEnabled(!busy_ && writable_ && selected && !specialView && !metadataOnly && !navidog::isPackageMember(node) && !((driver_==navidog::DatabaseKind::Inceptor || driver_==navidog::DatabaseKind::ArgoDb) && node.tableProperties.value("routineOverloads").toInt()>1));
  create_->setEnabled(!busy_ && writable_ && contextAvailable_);
  connection_->setEnabled(!busy_ && connection_->count() > 0);
  scope_->setEnabled(!busy_ && scope_->count() > 0 &&
                     (scope_->count() > 1 || scope_->itemData(0).isValid()));
  refresh_->setEnabled(!busy_ && !profileId.isEmpty());
  const bool changed = !sameObject(node, inspectedNode_);
  const bool propertiesChanged = node.tableProperties != inspectedNode_.tableProperties ||
                                 node.detail != inspectedNode_.detail;
  inspectedNode_ = node;
  if (changed) resetInspection();
  if (changed || propertiesChanged || inspectorName_->text().isEmpty()) updateProperties();
  scheduleDefinition();
}

void ObjectsPane::updateProperties() {
  while (properties_->rowCount()) properties_->removeRow(0);
  const auto &node = inspectedNode_;
  if (node.name.isEmpty()) {
    inspectorIcon_->clear();
    inspectorIcon_->hide();
    inspectorName_->setText("选择对象");
    inspectorScope_->clear();
    return;
  }
  inspectorIcon_->setPixmap(navidog::ui::objectIcon(node.kind).pixmap(24, 24));
  inspectorIcon_->show();
  inspectorName_->setText(node.name);
  inspectorName_->setToolTip(node.name);
  inspectorScope_->setText(kindTitle(node.kind));
  QSet<QString> shown;
  const auto add = [&](const QString &title, const QString &value) {
    if (shown.contains(title)) return;
    shown.insert(title);
    auto *key = inspectionLabel("objectPropertyKey");
    key->setText(title);
    auto *text = inspectionLabel("objectPropertyValue");
    const auto detail = std::find_if(inspectedDetails_.properties.cbegin(), inspectedDetails_.properties.cend(),
        [&](const auto& property) { return property.first==title && !property.second.isEmpty(); });
    text->setText(value.isEmpty() && detail!=inspectedDetails_.properties.cend() ? detail->second : value);
    text->setTextInteractionFlags(Qt::TextSelectableByMouse);
    if (title == "目录行数")
      text->setToolTip("来自数据库目录的统计，InnoDB 等引擎可能返回估算值。");
    properties_->addRow(key, text);
  };
  add("连接", connectionName_);
  add("数据库", node.database);
  if (node.schema.isEmpty() || node.schema != node.database) add("Schema", node.schema);
  if (node.kind != "table") add("注释", node.comment);
  if (node.kind == "table") {
    auto *heading = inspectionLabel("objectPropertySection");
    heading->setText("表统计与存储");
    properties_->addRow(heading);
    for (const auto &field : navidog::catalogTableFields())
      add(QString::fromUtf8(field.label), navidog::catalogTableValue(field, node.tableProperties.value(field.key), true));
  } else if (node.kind != "table") {
    add("说明 / 参数", node.detail);
  }
  for (const auto &property : inspectedDetails_.properties) {
    const auto &key = property.first;
    if (key != "名称" && key != "对象类型" && key != "连接" && key != "数据库" && key != "Schema" &&
        !(node.kind == "table" && key == "所属表"))
      add(key, property.second);
  }
}

void ObjectsPane::resetInspection() {
  detailsTimer_.stop();
  detailsRequest_.clear();
  inspectedDetails_ = {};
  detailsLoaded_ = false;
  definition_->setSourceSql({});
  definitionStatus_->clear();
}

void ObjectsPane::scheduleDefinition() {
  const bool selected = !inspectedNode_.object.isEmpty() || !inspectedNode_.name.isEmpty();
  const bool supported = selected && navidog::supportsObjectProperties(driver_, inspectedNode_.kind);
  reloadDefinition_->setEnabled(supported && detailsRequest_.isEmpty() && !busy_);
  if (!supported) {
    definition_->setPlaceholderText(selected ? "此对象没有可预览的定义" : "选择对象查看定义");
    detailsTimer_.stop();
  } else if (!detailsLoaded_ && detailsRequest_.isEmpty()) {
    definition_->setPlaceholderText("正在准备对象定义…");
    if (inspector_->currentIndex() == 1 && isVisible() && !busy_ && !detailsTimer_.isActive())
      detailsTimer_.start();
  }
}

void ObjectsPane::requestDefinition() {
  if (inspector_->currentIndex() != 1 || !isVisible() || busy_ || detailsLoaded_ ||
      !detailsRequest_.isEmpty() || !navidog::supportsObjectProperties(driver_, inspectedNode_.kind)) return;
  detailsRequest_ = QUuid::createUuid().toString(QUuid::Id128);
  definitionStatus_->setText("正在读取…");
  reloadDefinition_->setEnabled(false);
  const auto node = inspectedNode_;
  const auto request = detailsRequest_;
  emit detailsRequested(node, request);
}

void ObjectsPane::showDetails(const QString &request, const navidog::CatalogObjectDetails &details) {
  if (request != detailsRequest_) return;
  detailsRequest_.clear();
  detailsLoaded_ = true;
  inspectedDetails_ = details;
  definition_->setSourceSql(details.sql);
  definition_->setPlaceholderText("未取得独立的 SQL 定义");
  const auto notice = details.cancelled ? QString("读取已取消")
                    : details.error.isEmpty() ? details.warning : details.error;
  definitionStatus_->setText(notice.left(360));
  definitionStatus_->setToolTip(notice);
  updateProperties();
  scheduleDefinition();
}

void ObjectsPane::showEvent(QShowEvent *event) {
  WorkspacePane::showEvent(event);
  scheduleDefinition();
}
QJsonObject ObjectsPane::sessionState() const {
  return {{"kind", "objects"},         {"profileId", profileId},
          {"database", database},      {"folderKind", folder.kind},
          {"folderName", folder.name}, {"schema", folder.schema},
          {"key", folder.key}};
}

void ObjectsPane::updateCount() {
  if (!contextAvailable_) {
    count_->setText(scope_->count() > 1 ? "请选择数据库或 Schema 下的对象目录"
                                       : "对象目录未就绪，点击刷新读取连接或 Schema");
    return;
  }
  count_->setText(!loaded_
                      ? "目录尚未加载；点击刷新读取对象"
                      : QString("显示 %1 / %2 个对象%3")
                            .arg(proxy_->rowCount())
                            .arg(total_)
                            .arg(truncated_ ? " · 目录已达到显示上限" : ""));
}
