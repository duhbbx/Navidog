#include "navidog/analytical_jdbc.hpp"
#include "navidog/kylin_catalog.hpp"
#include "navidog/kyuubi_backend.hpp"
#include "components.hpp"
#include "connection_controller.hpp"
#include "main_window.hpp"
#include "navidog/native_wire_profiles.hpp"
#include "query_session_controller.hpp"
#include "metadata_controller.hpp"
#include "navigation_pane.hpp"
#include "query_pane.hpp"
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QUuid>
#include <algorithm>

namespace {
QString schemaKey(const QString &id, const QString &db) {
  return id + QChar(0x1f) + db;
}
QString selectedValue(QComboBox *combo) {
  const auto value = combo->currentData();
  return combo->currentIndex() >= 0 && value.isValid() &&
                 combo->itemText(combo->currentIndex()) == combo->currentText()
             ? value.toString()
             : combo->currentText().trimmed();
}
void fill(QComboBox *combo, const QString &current, QStringList values,
          const QString &defaultLabel, bool showCurrent) {
  QSignalBlocker block(combo);
  combo->clear();
  combo->setPlaceholderText({});
  combo->addItem(defaultLabel, QString{});
  if (showCurrent)
    values << current;
  values.removeAll(QString{});
  values.removeDuplicates();
  values.sort(Qt::CaseInsensitive);
  for (const auto &value : values) {
    combo->addItem(value, value);
    combo->setItemData(combo->count() - 1, "<qt>" + value.toHtmlEscaped() + "</qt>", Qt::ToolTipRole);
  }
  if (!showCurrent && !current.isEmpty()) {
    combo->setCurrentIndex(-1);
    if (auto *edit = combo->lineEdit()) {
      combo->setEditText(current);
      edit->setModified(false);
    } else {
      combo->setPlaceholderText(current);
    }
    return;
  }
  combo->setCurrentIndex(qMax(0, combo->findData(current)));
}
void setContextHelp(QComboBox *combo, const QString &help) {
  combo->setToolTip(QStringLiteral("<b>%1</b><br>%2")
                       .arg(combo->currentText().toHtmlEscaped(), help.toHtmlEscaped()));
}
} // namespace

bool MainWindow::showNamespaceChoice(navidog::DatabaseKind driver, const navidog::CatalogNode &node) const {
  return preferences_.objectNavigation.showSystemObjects || !navidog::isSystemCatalogNode(driver, node);
}

void MainWindow::configureQueryContext(QueryPane *pane, bool preserveInput) {
  const bool pendingDatabase = preserveInput &&
                               pane->databaseContext->lineEdit() &&
                               pane->databaseContext->lineEdit()->isModified();
  const auto databaseInput = pane->databaseContext->currentText();
  const bool pendingSchema = preserveInput && pane->schemaContext->lineEdit() &&
                             pane->schemaContext->lineEdit()->isModified();
  const auto schemaInput = pane->schemaContext->currentText();
  auto it =
      std::find_if(profiles_.begin(), profiles_.end(),
                   [&](const auto &p) { return p.id == pane->profileId; });
  pane->setConnectionCapabilities(
      it == profiles_.end() ? navidog::DatabaseKind::Unknown : it->driver,
      it == profiles_.end() || (!it->http.enabled && (!navidog::nativeWireProfile(it->driver) || navidog::isAnalyticalMySql(it->driver) || navidog::isMySqlFamily(it->driver) || navidog::usesPostgresCatalogDdl(it->driver)) && (!navidog::isManualJdbc(it->driver) || navidog::usesSchemaOnlyJdbc(it->driver) || it->driver==navidog::DatabaseKind::SunDb || it->driver==navidog::DatabaseKind::Oscar || it->driver==navidog::DatabaseKind::XuguDb || it->driver==navidog::DatabaseKind::Redshift || it->driver==navidog::DatabaseKind::Dremio || navidog::isH2Family(it->driver) || it->driver==navidog::DatabaseKind::HsqlDb || it->driver==navidog::DatabaseKind::Derby || navidog::hasAnalyticalJdbcWorkbench(it->driver)) && !navidog::isCommandDatabase(it->driver) && !navidog::usesRemoteSqliteDialect(it->driver) && it->driver!=navidog::DatabaseKind::ClickHouse && it->driver!=navidog::DatabaseKind::Databend && it->driver!=navidog::DatabaseKind::CnosDb && it->driver!=navidog::DatabaseKind::Access && it->driver!=navidog::DatabaseKind::Tdengine && it->driver!=navidog::DatabaseKind::Ignite2 && it->driver!=navidog::DatabaseKind::Ignite3 && !navidog::isHiveThrift(it->driver) && it->driver!=navidog::DatabaseKind::BigQuery && !navidog::isCqlFamily(it->driver) && it->driver!=navidog::DatabaseKind::IoTDb));
  if (it == profiles_.end())
    return;
  pane->setProperty("configuringQueryContext", true);
  const auto &p = *it;
  const bool schemaOnly = navidog::usesSchemaOnlyJdbc(p.driver) || p.driver==navidog::DatabaseKind::SunDb || p.driver==navidog::DatabaseKind::Oscar;
  const bool nacos=p.driver==navidog::DatabaseKind::Nacos;
  const bool consul=p.driver==navidog::DatabaseKind::Consul;
  const bool spark = navidog::canUseSparkObjectDialect(p);
  if ((p.driver==navidog::DatabaseKind::SparkSql || navidog::configuredKyuubiEngine(p)=="SPARK_SQL") &&
      pane->database.isEmpty()) pane->database="spark_catalog";
  if (p.driver==navidog::DatabaseKind::Kylin && pane->database.isEmpty())
    pane->database=navidog::metadataDatabase(p,{});
  if (schemaOnly)
    pane->database.clear();
  auto *redisScope = pane->findChild<QLabel *>("redisCommandScope");
  const bool redis = navidog::isRedisFamily(p.driver);
  const auto environment = redis ? connectionController_->sshEnvironment(p) : navidog::SshEnvironment::Inherit;
  const bool production = environment == navidog::SshEnvironment::Production;
  const auto environmentName = navidog::sshEnvironmentLabel(environment);
  QString scope = environmentName;
  if (redis && (p.readOnly || production)) scope += (scope.isEmpty() ? "" : " · ") + QStringLiteral("只读");
  if (!scope.isEmpty() && !redisScope) {
    auto *row = dynamic_cast<QHBoxLayout *>(pane->connection->parentWidget()->layout());
    if (row) {
      redisScope = new QLabel;
      redisScope->setObjectName("redisCommandScope");
      redisScope->setTextFormat(Qt::PlainText);
      row->insertWidget(row->indexOf(pane->connection) + 1, redisScope);
    }
  }
  if (redisScope) {
    redisScope->setText(scope);
    redisScope->setVisible(!scope.isEmpty());
    redisScope->setStyleSheet(production
        ? (pane->palette().window().color().lightness() < 128 ? "color:#ff9b91" : "color:#9c3028")
        : QString{});
  }
  const bool schemaOnDatabase = navidog::isStreamingSql(p.driver) || navidog::isInterSystems(p.driver) ||
                                p.driver==navidog::DatabaseKind::XuguDb || p.driver==navidog::DatabaseKind::Redshift || navidog::usesNativePostgres(p.driver) ||
                                navidog::usesPostgresDatabaseCatalogJdbc(p.driver) ||
                                (navidog::hasAnalyticalJdbcWorkbench(p.driver) && !navidog::analyticalJdbcDatabaseScope(p.driver)) || spark;
  if (p.http.enabled || navidog::isSpanner(p.driver) || (!schemaOnDatabase &&
                         !navidog::usesSchemaAtConnection(p.driver) && !navidog::isTrinoFamily(p.driver) && p.driver!=navidog::DatabaseKind::DuckDb))
    pane->schema.clear();
  const auto database = schemaOnly ? QString{} : pane->database.isEmpty() ? p.database : pane->database;
  pane->selectedExportContext = navidog::ui::exportContext(p, database, pane->schema);
  pane->updateEditorContext(p);
  metadata_->updateContext(*pane);
  auto databases = queryDatabases_.value(p.id),
       schemas = querySchemas_.value(schemaKey(p.id, database));
  if (!spark && !p.database.isEmpty())
    databases << p.database;
  for (const auto &n : navigation_->namespaces(p.id)) {
    if (n.kind == "database" || n.kind == "nebulaSpace" || n.kind=="nacosNamespace")
      databases << n.database;
    else if (n.kind == "schema" && ((navidog::usesSchemaAtConnection(p.driver) && !spark) ||
                                    navidog::hasAnalyticalJdbcWorkbench(p.driver) || ((p.driver==navidog::DatabaseKind::XuguDb || p.driver==navidog::DatabaseKind::Redshift) && database.isEmpty()) || n.database == database))
      schemas << n.schema;
  }
  const auto showDatabase = [&](const QString &name) {
    return showNamespaceChoice(p.driver, {"database", name, name});
  };
  const auto showSchema = [&](const QString &name) {
    return showNamespaceChoice(p.driver, {"schema", name, database, name});
  };
  databases.erase(std::remove_if(databases.begin(), databases.end(),
                                 [&](const auto &name) { return !showDatabase(name); }), databases.end());
  schemas.erase(std::remove_if(schemas.begin(), schemas.end(),
                               [&](const auto &name) { return !showSchema(name); }), schemas.end());
  const bool query = pane->kind == navidog::WorkspaceTabKind::Query;
  const bool dbSelectable = query && !consul && !navidog::usesRemoteSqliteDialect(p.driver) && (spark || p.driver==navidog::DatabaseKind::Impala || p.driver==navidog::DatabaseKind::Kylin || navidog::analyticalJdbcDatabaseScope(p.driver) || !navidog::isManualJdbc(p.driver)) && !navidog::isFileDatabase(p.driver) && !navidog::isRedisFamily(p.driver) &&
                            p.driver != navidog::DatabaseKind::RabbitMq && p.driver != navidog::DatabaseKind::Kafka && p.driver != navidog::DatabaseKind::RocketMq &&
                            p.driver != navidog::DatabaseKind::ZooKeeper && !navidog::isEtcd(p.driver) &&
                            (spark || !navidog::usesSchemaAtConnection(p.driver));
  const bool schemaSelectable = query && !p.http.enabled && p.driver!=navidog::DatabaseKind::Cache &&
                                !navidog::isSpanner(p.driver) &&
                                (schemaOnDatabase ||
                                 navidog::usesSchemaAtConnection(p.driver) || (navidog::hasAnalyticalJdbcWorkbench(p.driver) && !navidog::analyticalJdbcDatabaseScope(p.driver)) || navidog::isTrinoFamily(p.driver) || p.driver==navidog::DatabaseKind::DuckDb);
  pane->setContextEditable(dbSelectable, schemaSelectable);
  pane->databaseContext->setVisible(!schemaOnly && !consul && !navidog::usesRemoteSqliteDialect(p.driver));
  if (navidog::isFileDatabase(p.driver)) {
    QSignalBlocker block(pane->databaseContext);
    pane->databaseContext->clear();
    pane->databaseContext->addItem(QFileInfo(p.database).fileName(),
                                   p.database);
  } else
    fill(pane->databaseContext, database, databases, spark ? "默认 Catalog" : nacos ? "默认命名空间" : "默认数据库",
         showDatabase(database));
  if (schemaOnDatabase ||
      navidog::usesSchemaAtConnection(p.driver) || (navidog::hasAnalyticalJdbcWorkbench(p.driver) && !navidog::analyticalJdbcDatabaseScope(p.driver)) || navidog::isTrinoFamily(p.driver) || p.driver==navidog::DatabaseKind::DuckDb)
    fill(pane->schemaContext, pane->schema, schemas, p.driver==navidog::DatabaseKind::BigQuery ? "默认数据集" : "默认 Schema",
         showSchema(pane->schema));
  else {
    QSignalBlocker block(pane->schemaContext);
    pane->schemaContext->clear();
    pane->schemaContext->addItem(
        navidog::isMySqlFamily(p.driver)
            ? (database.isEmpty() ? "同数据库" : database)
        : p.driver == navidog::DatabaseKind::SQLite ? "main"
                                                   : "默认 Schema",
        QString{});
  }
  setContextHelp(pane->databaseContext,
      nacos ? "命名空间；可展开列表或输入 ID。" : spark ? "Spark Catalog，可展开读取或输入已配置的名称。"
      : p.driver == navidog::DatabaseKind::NebulaGraph ? "图空间；可输入名称或从左侧目录新建查询"
      : navidog::isInterSystems(p.driver) ? "切换 Namespace 后使用独立 SQL 会话"
      : navidog::usesSchemaOnlyJdbc(p.driver) ? "当前连接按 Schema 组织对象"
      : navidog::usesOracleSql(p.driver)
          ? "Oracle 服务 / SID / TNS 由连接决定，请切换连接来改变服务"
      : p.driver == navidog::DatabaseKind::SQLite
          ? p.database
          : "数据库；展开列表读取可访问数据库，也可以输入名称。切换会重建本标签"
            "会话。");
  setContextHelp(pane->schemaContext,
      p.driver==navidog::DatabaseKind::Cache ? "Caché 查询请使用 Schema 限定名称"
      : navidog::isSpanner(p.driver) ? "Spanner 查询按连接的方言执行，访问其他 Schema 时使用限定名称"
      : p.http.enabled ? "HTTP 不保留会话，请在 SQL 中使用 Schema 限定名称"
      : navidog::isMySqlFamily(p.driver)
          ? "MySQL / MariaDB 的 Schema 与数据库相同，使用左侧数据库列表切换"
      : schemaSelectable ? "默认 "
                           "Schema；展开读取列表，也可以输入名称。切换会重建本"
                           "标签会话，并核对未提交事务。"
                         : "此引擎的默认 Schema 不能独立切换，请使用限定名称");
  if (pendingDatabase && dbSelectable) {
    QSignalBlocker block(pane->databaseContext);
    pane->databaseContext->setEditText(databaseInput);
    pane->databaseContext->lineEdit()->setModified(true);
  }
  if (pendingSchema && schemaSelectable) {
    QSignalBlocker block(pane->schemaContext);
    pane->schemaContext->setEditText(schemaInput);
    pane->schemaContext->lineEdit()->setModified(true);
  }
  pane->databaseContext->refreshDisplay();
  pane->schemaContext->refreshDisplay();
  pane->setProperty("configuringQueryContext", false);
  pane->updateWorkspaceActivity({service_.busy(), service_.operationBusy()});
}

bool MainWindow::changeQueryContext(QueryPane *pane, QueryContextPart part) {
  if (workspaceCloseFlow_ || pane->property("closingWorkspace").toBool() ||
      pane->property("configuringQueryContext").toBool() ||
      pane->changingContext)
    return false;
  const auto id =
      part == QueryContextPart::Connection ? pane->connection->currentData().toString()
                                           : pane->profileId;
  auto profile = std::find_if(profiles_.begin(), profiles_.end(),
                              [&](const auto &p) { return p.id == id; });
  if (profile == profiles_.end())
    return false;
  const auto database =
      part == QueryContextPart::Database ? selectedValue(pane->databaseContext)
                                        : pane->database;
  const auto schema =
      part == QueryContextPart::Schema ? selectedValue(pane->schemaContext)
                                      : pane->schema;
  if ((part == QueryContextPart::Connection && id == pane->profileId) ||
      (part == QueryContextPart::Database &&
       database == (pane->database.isEmpty() ? profile->database : pane->database)) ||
      (part == QueryContextPart::Schema && schema == pane->schema))
    return true;
  QScopedValueRollback<bool> changing(pane->changingContext, true);
  if (pane->executing || service_.operationBusy() ||
      !querySessions_->release(*pane)) {
    {
      QSignalBlocker block(pane->connection);
      pane->connection->setCurrentIndex(
          pane->connection->findData(pane->profileId));
    }
    configureQueryContext(pane);
    return false;
  }
  if (part == QueryContextPart::Connection) {
    pane->profileId = id;
    if (profile->driver==navidog::DatabaseKind::SparkSql || navidog::configuredKyuubiEngine(*profile)=="SPARK_SQL")
      pane->database="spark_catalog";
    else pane->database=profile->driver==navidog::DatabaseKind::Kyuubi ? QString{} : profile->database;
    pane->schema.clear();
  } else if (part == QueryContextPart::Database) {
    pane->database = database;
    pane->schema.clear();
  } else
    pane->schema = schema;
  configureQueryContext(pane);
  {
    QSignalBlocker block(connection_);
    connection_->setCurrentIndex(connection_->findData(pane->profileId));
  }
  const auto namespaceName = navidog::usesSchemaOnlyJdbc(profile->driver) ? pane->schema : pane->database;
  const auto label = namespaceName.isEmpty() ? QString("查询") : namespaceName + " · 查询";
  pane->setProperty("queryBaseTitle", label);
  emit pane->documentChanged();
  const auto index = tabs_->indexOf(pane);
  if (index >= 0 && pane->script.path.isEmpty()) {
    QStringList scope{profile->name, pane->database, pane->schema};
    scope.removeAll(QString{});
    tabs_->setTabToolTip(index, scope.join(" / "));
  }
  status_->setText("查询上下文已切换，SQL 草稿已保留");
  return true;
}

void MainWindow::cacheQueryCatalog(const QString &id,
                                   const navidog::CatalogNode &node,
                                   const navidog::CatalogResult &result,
                                   const QueryPane *requestingPane) {
  if (!result.error.isEmpty() || result.cancelled)
    return;
  QStringList databases, schemas;
  for (const auto &n : result.nodes) {
    if (n.kind == "database" || n.kind=="nacosNamespace")
      databases << n.database;
    if (n.kind == "schema")
      schemas << n.schema;
  }
  if (node.kind == "connection") {
    auto profile = std::find_if(profiles_.begin(), profiles_.end(),
                                [&](const auto &p) { return p.id == id; });
    if (profile != profiles_.end() &&
        ((navidog::usesSchemaAtConnection(profile->driver) && !navidog::usesSparkObjectDialect(profile->driver)) || profile->driver == navidog::DatabaseKind::DuckDb))
      querySchemas_[schemaKey(id, navidog::usesSchemaOnlyJdbc(profile->driver) ? QString{} : profile->database)] = schemas;
    else
      queryDatabases_[id] = databases;
  } else if (node.kind=="nacosNamespaces")
    queryDatabases_[id]=databases;
  else if (node.kind == "database")
    querySchemas_[schemaKey(id, node.database)] = schemas;
  for (int i = 0; i < tabs_->count(); ++i)
    if (auto *p = dynamic_cast<QueryPane *>(tabs_->widget(i));
        p && p != requestingPane && p->profileId == id && !p->databaseContext->hasFocus() &&
        !p->schemaContext->hasFocus())
      configureQueryContext(p, true);
}

void MainWindow::requestQueryCatalog(QueryPane *pane, bool schemas) {
  if (pane->executing || service_.operationBusy())
    return;
  auto profile =
      std::find_if(profiles_.begin(), profiles_.end(),
                   [&](const auto &p) { return p.id == pane->profileId; });
  if (profile == profiles_.end())
    return;
  if (service_.catalogBusy()) {
    status_->setText(
        "正在读取其他对象，请稍后重新展开列表；可继续编辑 SQL 或新建查询");
    return;
  }
  if (!promptPassword(*profile))
    return;
  auto p = *profile;
  if (navidog::usesSchemaOnlyJdbc(p.driver) && !schemas)
    return;
  const auto database = navidog::usesSchemaOnlyJdbc(p.driver) ? QString{} : pane->database.isEmpty() ? p.database : pane->database;
  navidog::CatalogNode node;
  node.kind = schemas && (navidog::usesSparkObjectDialect(p.driver) || !navidog::usesSchemaAtConnection(p.driver)) && p.driver != navidog::DatabaseKind::DuckDb
                  ? "database"
                  : "connection";
  if (!schemas && p.driver==navidog::DatabaseKind::Nacos) node.kind="nacosNamespaces";
  node.database = database;
  const auto request = QUuid::createUuid().toString();
  if (service_.catalog(p, node, request)) {
    queryCatalogRequests_.insert(request, {pane, p.id, database, schemas});
    refreshWorkspaceActivity();
    status_->setText(schemas ? "正在读取 Schema 列表…" : p.driver==navidog::DatabaseKind::Nacos ?
        "正在读取命名空间…" : "正在读取数据库列表…");
  } else
    status_->setText("正在处理其他请求，请稍后重新展开列表");
}

void MainWindow::handleQueryCatalog(const QString &request,
                                    const navidog::CatalogResult &result) {
  auto requested = queryCatalogRequests_.take(request);
  navidog::CatalogNode node;
  node.database = requested.database;
  auto profile =
      std::find_if(profiles_.begin(), profiles_.end(), [&](const auto &p) {
        return p.id == requested.profileId;
      });
  node.kind = requested.schema && profile != profiles_.end() &&
                      (navidog::usesSparkObjectDialect(profile->driver) || !navidog::usesSchemaAtConnection(profile->driver)) && profile->driver != navidog::DatabaseKind::DuckDb
                  ? "database"
                  : "connection";
  if (!requested.schema && profile!=profiles_.end() && profile->driver==navidog::DatabaseKind::Nacos)
    node.kind="nacosNamespaces";
  cacheQueryCatalog(requested.profileId, node, result, requested.pane);
  auto currentDatabase =
      requested.pane ? requested.pane->database : QString{};
  if (currentDatabase.isEmpty() && profile != profiles_.end() && !navidog::usesSchemaOnlyJdbc(profile->driver))
    currentDatabase = profile->database;
  if (requested.pane && requested.pane->profileId == requested.profileId &&
      currentDatabase == requested.database)
    configureQueryContext(requested.pane, true);
  if (!result.error.isEmpty())
    showError("读取查询上下文失败", result.error);
  status_->setText(result.cancelled         ? "对象加载已停止"
                   : result.error.isEmpty() ? "查询上下文列表已更新"
                                            : "读取列表失败；可重新展开重试");
}
