#include "quesail/analytical_jdbc.hpp"
#include "quesail/kylin_catalog.hpp"
#include "quesail/kyuubi_backend.hpp"
#include "components.hpp"
#include "connection_controller.hpp"
#include "main_window.hpp"
#include "quesail/native_wire_profiles.hpp"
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

bool MainWindow::showNamespaceChoice(quesail::DatabaseKind driver, const quesail::CatalogNode &node) const {
  return preferences_.objectNavigation.showSystemObjects || !quesail::isSystemCatalogNode(driver, node);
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
      it == profiles_.end() ? quesail::DatabaseKind::Unknown : it->driver,
      it == profiles_.end() || (!it->http.enabled && (!quesail::nativeWireProfile(it->driver) || quesail::isAnalyticalMySql(it->driver) || quesail::isMySqlFamily(it->driver) || quesail::usesPostgresCatalogDdl(it->driver)) && (!quesail::isManualJdbc(it->driver) || quesail::usesSchemaOnlyJdbc(it->driver) || it->driver==quesail::DatabaseKind::SunDb || it->driver==quesail::DatabaseKind::Oscar || it->driver==quesail::DatabaseKind::XuguDb || it->driver==quesail::DatabaseKind::Redshift || it->driver==quesail::DatabaseKind::Dremio || quesail::isH2Family(it->driver) || it->driver==quesail::DatabaseKind::HsqlDb || it->driver==quesail::DatabaseKind::Derby || quesail::hasAnalyticalJdbcWorkbench(it->driver)) && !quesail::isCommandDatabase(it->driver) && !quesail::usesRemoteSqliteDialect(it->driver) && it->driver!=quesail::DatabaseKind::ClickHouse && it->driver!=quesail::DatabaseKind::Databend && it->driver!=quesail::DatabaseKind::CnosDb && it->driver!=quesail::DatabaseKind::Access && it->driver!=quesail::DatabaseKind::Tdengine && it->driver!=quesail::DatabaseKind::Ignite2 && it->driver!=quesail::DatabaseKind::Ignite3 && !quesail::isHiveThrift(it->driver) && it->driver!=quesail::DatabaseKind::BigQuery && !quesail::isCqlFamily(it->driver) && it->driver!=quesail::DatabaseKind::IoTDb));
  if (it == profiles_.end())
    return;
  pane->setProperty("configuringQueryContext", true);
  const auto &p = *it;
  const bool schemaOnly = quesail::usesSchemaOnlyJdbc(p.driver) || p.driver==quesail::DatabaseKind::SunDb || p.driver==quesail::DatabaseKind::Oscar;
  const bool nacos=p.driver==quesail::DatabaseKind::Nacos;
  const bool consul=p.driver==quesail::DatabaseKind::Consul;
  const bool spark = quesail::canUseSparkObjectDialect(p);
  if ((p.driver==quesail::DatabaseKind::SparkSql || quesail::configuredKyuubiEngine(p)=="SPARK_SQL") &&
      pane->database.isEmpty()) pane->database="spark_catalog";
  if (p.driver==quesail::DatabaseKind::Kylin && pane->database.isEmpty())
    pane->database=quesail::metadataDatabase(p,{});
  if (schemaOnly)
    pane->database.clear();
  auto *redisScope = pane->findChild<QLabel *>("redisCommandScope");
  const bool redis = quesail::isRedisFamily(p.driver);
  const auto environment = redis ? connectionController_->sshEnvironment(p) : quesail::SshEnvironment::Inherit;
  const bool production = environment == quesail::SshEnvironment::Production;
  const auto environmentName = quesail::sshEnvironmentLabel(environment);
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
  const bool schemaOnDatabase = quesail::isStreamingSql(p.driver) || quesail::isInterSystems(p.driver) ||
                                p.driver==quesail::DatabaseKind::XuguDb || p.driver==quesail::DatabaseKind::Redshift || quesail::usesNativePostgres(p.driver) ||
                                quesail::usesPostgresDatabaseCatalogJdbc(p.driver) ||
                                (quesail::hasAnalyticalJdbcWorkbench(p.driver) && !quesail::analyticalJdbcDatabaseScope(p.driver)) || spark;
  if (p.http.enabled || quesail::isSpanner(p.driver) || (!schemaOnDatabase &&
                         !quesail::usesSchemaAtConnection(p.driver) && !quesail::isTrinoFamily(p.driver) && p.driver!=quesail::DatabaseKind::DuckDb))
    pane->schema.clear();
  const auto database = schemaOnly ? QString{} : pane->database.isEmpty() ? p.database : pane->database;
  pane->selectedExportContext = quesail::ui::exportContext(p, database, pane->schema);
  pane->updateEditorContext(p);
  metadata_->updateContext(*pane);
  auto databases = queryDatabases_.value(p.id),
       schemas = querySchemas_.value(schemaKey(p.id, database));
  if (!spark && !p.database.isEmpty())
    databases << p.database;
  for (const auto &n : navigation_->namespaces(p.id)) {
    if (n.kind == "database" || n.kind == "nebulaSpace" || n.kind=="nacosNamespace")
      databases << n.database;
    else if (n.kind == "schema" && ((quesail::usesSchemaAtConnection(p.driver) && !spark) ||
                                    quesail::hasAnalyticalJdbcWorkbench(p.driver) || ((p.driver==quesail::DatabaseKind::XuguDb || p.driver==quesail::DatabaseKind::Redshift) && database.isEmpty()) || n.database == database))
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
  const bool query = pane->kind == quesail::WorkspaceTabKind::Query;
  const bool dbSelectable = query && !consul && !quesail::usesRemoteSqliteDialect(p.driver) && (spark || p.driver==quesail::DatabaseKind::Impala || p.driver==quesail::DatabaseKind::Kylin || quesail::analyticalJdbcDatabaseScope(p.driver) || !quesail::isManualJdbc(p.driver)) && !quesail::isFileDatabase(p.driver) && !quesail::isRedisFamily(p.driver) &&
                            p.driver != quesail::DatabaseKind::RabbitMq && p.driver != quesail::DatabaseKind::Kafka && p.driver != quesail::DatabaseKind::RocketMq &&
                            p.driver != quesail::DatabaseKind::ZooKeeper && !quesail::isEtcd(p.driver) &&
                            (spark || !quesail::usesSchemaAtConnection(p.driver));
  const bool schemaSelectable = query && !p.http.enabled && p.driver!=quesail::DatabaseKind::Cache &&
                                !quesail::isSpanner(p.driver) &&
                                (schemaOnDatabase ||
                                 quesail::usesSchemaAtConnection(p.driver) || (quesail::hasAnalyticalJdbcWorkbench(p.driver) && !quesail::analyticalJdbcDatabaseScope(p.driver)) || quesail::isTrinoFamily(p.driver) || p.driver==quesail::DatabaseKind::DuckDb);
  pane->setContextEditable(dbSelectable, schemaSelectable);
  pane->databaseContext->setVisible(!schemaOnly && !consul && !quesail::usesRemoteSqliteDialect(p.driver));
  if (quesail::isFileDatabase(p.driver)) {
    QSignalBlocker block(pane->databaseContext);
    pane->databaseContext->clear();
    pane->databaseContext->addItem(QFileInfo(p.database).fileName(),
                                   p.database);
  } else
    fill(pane->databaseContext, database, databases, spark ? "默认 Catalog" : nacos ? "默认命名空间" : "默认数据库",
         showDatabase(database));
  if (schemaOnDatabase ||
      quesail::usesSchemaAtConnection(p.driver) || (quesail::hasAnalyticalJdbcWorkbench(p.driver) && !quesail::analyticalJdbcDatabaseScope(p.driver)) || quesail::isTrinoFamily(p.driver) || p.driver==quesail::DatabaseKind::DuckDb)
    fill(pane->schemaContext, pane->schema, schemas, p.driver==quesail::DatabaseKind::BigQuery ? "默认数据集" : "默认 Schema",
         showSchema(pane->schema));
  else {
    QSignalBlocker block(pane->schemaContext);
    pane->schemaContext->clear();
    pane->schemaContext->addItem(
        quesail::isMySqlFamily(p.driver)
            ? (database.isEmpty() ? "同数据库" : database)
        : p.driver == quesail::DatabaseKind::SQLite ? "main"
                                                   : "默认 Schema",
        QString{});
  }
  setContextHelp(pane->databaseContext,
      nacos ? "命名空间；可展开列表或输入 ID。" : spark ? "Spark Catalog，可展开读取或输入已配置的名称。"
      : p.driver == quesail::DatabaseKind::NebulaGraph ? "图空间；可输入名称或从左侧目录新建查询"
      : quesail::isInterSystems(p.driver) ? "切换 Namespace 后使用独立 SQL 会话"
      : quesail::usesSchemaOnlyJdbc(p.driver) ? "当前连接按 Schema 组织对象"
      : quesail::usesOracleSql(p.driver)
          ? "Oracle 服务 / SID / TNS 由连接决定，请切换连接来改变服务"
      : p.driver == quesail::DatabaseKind::SQLite
          ? p.database
          : "数据库；展开列表读取可访问数据库，也可以输入名称。切换会重建本标签"
            "会话。");
  setContextHelp(pane->schemaContext,
      p.driver==quesail::DatabaseKind::Cache ? "Caché 查询请使用 Schema 限定名称"
      : quesail::isSpanner(p.driver) ? "Spanner 查询按连接的方言执行，访问其他 Schema 时使用限定名称"
      : p.http.enabled ? "HTTP 不保留会话，请在 SQL 中使用 Schema 限定名称"
      : quesail::isMySqlFamily(p.driver)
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
  if (pane->executing || pane->editingResultRows() || service_.operationBusy() ||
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
    if (profile->driver==quesail::DatabaseKind::SparkSql || quesail::configuredKyuubiEngine(*profile)=="SPARK_SQL")
      pane->database="spark_catalog";
    else pane->database=profile->driver==quesail::DatabaseKind::Kyuubi ? QString{} : profile->database;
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
  const auto namespaceName = quesail::usesSchemaOnlyJdbc(profile->driver) ? pane->schema : pane->database;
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
                                   const quesail::CatalogNode &node,
                                   const quesail::CatalogResult &result,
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
        ((quesail::usesSchemaAtConnection(profile->driver) && !quesail::usesSparkObjectDialect(profile->driver)) || profile->driver == quesail::DatabaseKind::DuckDb))
      querySchemas_[schemaKey(id, quesail::usesSchemaOnlyJdbc(profile->driver) ? QString{} : profile->database)] = schemas;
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
  if (quesail::usesSchemaOnlyJdbc(p.driver) && !schemas)
    return;
  const auto database = quesail::usesSchemaOnlyJdbc(p.driver) ? QString{} : pane->database.isEmpty() ? p.database : pane->database;
  quesail::CatalogNode node;
  node.kind = schemas && (quesail::usesSparkObjectDialect(p.driver) || !quesail::usesSchemaAtConnection(p.driver)) && p.driver != quesail::DatabaseKind::DuckDb
                  ? "database"
                  : "connection";
  if (!schemas && p.driver==quesail::DatabaseKind::Nacos) node.kind="nacosNamespaces";
  node.database = database;
  const auto request = QUuid::createUuid().toString();
  if (service_.catalog(p, node, request)) {
    queryCatalogRequests_.insert(request, {pane, p.id, database, schemas});
    refreshWorkspaceActivity();
    status_->setText(schemas ? "正在读取 Schema 列表…" : p.driver==quesail::DatabaseKind::Nacos ?
        "正在读取命名空间…" : "正在读取数据库列表…");
  } else
    status_->setText("正在处理其他请求，请稍后重新展开列表");
}

void MainWindow::handleQueryCatalog(const QString &request,
                                    const quesail::CatalogResult &result) {
  auto requested = queryCatalogRequests_.take(request);
  quesail::CatalogNode node;
  node.database = requested.database;
  auto profile =
      std::find_if(profiles_.begin(), profiles_.end(), [&](const auto &p) {
        return p.id == requested.profileId;
      });
  node.kind = requested.schema && profile != profiles_.end() &&
                      (quesail::usesSparkObjectDialect(profile->driver) || !quesail::usesSchemaAtConnection(profile->driver)) && profile->driver != quesail::DatabaseKind::DuckDb
                  ? "database"
                  : "connection";
  if (!requested.schema && profile!=profiles_.end() && profile->driver==quesail::DatabaseKind::Nacos)
    node.kind="nacosNamespaces";
  cacheQueryCatalog(requested.profileId, node, result, requested.pane);
  auto currentDatabase =
      requested.pane ? requested.pane->database : QString{};
  if (currentDatabase.isEmpty() && profile != profiles_.end() && !quesail::usesSchemaOnlyJdbc(profile->driver))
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
