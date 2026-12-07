#include "quesail/analytical_jdbc.hpp"
#include "olap_routines.hpp"
#include "quesail/olap_workbench.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/table_design.hpp"
#include "quesail/view_design.hpp"
#include "quesail/trigger_design.hpp"
#include "extended_catalog.hpp"
#include "table_design_internal.hpp"
#include "quesail/document_commands.hpp"
#include "postgres_type_metadata.hpp"
#include <QUuid>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonDocument>
#include <QSet>

namespace quesail {
namespace {
QString literal(QString value, DatabaseKind kind) {
    if (isAnalyticalMySql(kind) || kind == DatabaseKind::ClickHouse) {
        value.replace('\\', "\\\\");
        value.replace('\'', "''");
    } else value.replace('\'', "''");
    return "'" + value + "'";
}
QString scopeName(const ConnectionProfile& profile, const CatalogNode& node) {
    return (usesPostgresCompatibleSql(profile.driver) || profile.driver == DatabaseKind::DuckDb) ?
        node.schema : (node.database.isEmpty() ? profile.database : node.database);
}
QString tableListSql(DatabaseKind kind, const QString& scope, bool includeComments = false,
                     bool includeSystem = false) {
    const auto match = literal(scope, kind);
    if (kind == DatabaseKind::Firebird)
        return QString("SELECT TRIM(TRAILING FROM RDB$RELATION_NAME), "
                       "CASE WHEN RDB$VIEW_BLR IS NULL THEN 'TABLE' ELSE 'VIEW' END") +
               (includeComments ? ", NULL, CAST(SUBSTRING(RDB$DESCRIPTION FROM 1 FOR 2000) AS VARCHAR(2000))" : "") +
               " FROM RDB$RELATIONS" + (includeSystem ? "" : " WHERE COALESCE(RDB$SYSTEM_FLAG,0)=0") +
               " ORDER BY 1";
    if (kind == DatabaseKind::ClickHouse)
        return QString("SELECT name, if(positionCaseInsensitive(CAST(engine AS String),'view') > 0, 'VIEW', 'TABLE'), "
                       "CAST(engine AS String)") +
               (includeComments ? ", comment" : "") +
               " FROM system.tables WHERE database = " + match + " ORDER BY name";
    if (includeComments && kind == DatabaseKind::DuckDb)
        return "SELECT table_name, 'TABLE', NULL, comment FROM duckdb_tables() "
               "WHERE database_name=current_database() AND NOT internal AND schema_name=" + match +
               " UNION ALL SELECT view_name, 'VIEW', NULL, comment FROM duckdb_views() "
               "WHERE database_name=current_database() AND NOT internal AND schema_name=" + match + " ORDER BY 1";
    if (includeComments && isDistributedPostgres(kind))
        return "SELECT t.table_name, t.table_type, NULL, obj_description(c.oid,'pg_class') "
               "FROM information_schema.tables t JOIN pg_catalog.pg_namespace s ON s.nspname=t.table_schema "
               "JOIN pg_catalog.pg_class c ON c.relnamespace=s.oid AND c.relname=t.table_name "
               "WHERE t.table_schema=" + match + " ORDER BY t.table_name";
    const QString catalogFilter = kind == DatabaseKind::DuckDb ? " AND table_catalog = current_database()" : "";
    return "SELECT table_name, table_type FROM information_schema.tables WHERE table_schema = " +
        match + catalogFilter + " ORDER BY table_name";
}
QString columnsSql(DatabaseKind kind, const QString& scope, const QString& object = {},
                   bool includeComments = false, bool includeSystem = false) {
    const auto name = literal(scope, kind);
    if (kind == DatabaseKind::Firebird)
        return "SELECT TRIM(TRAILING FROM r.RDB$RELATION_NAME), TRIM(TRAILING FROM r.RDB$FIELD_NAME), " +
               design::firebirdFieldTypeSql() + ", r.RDB$FIELD_POSITION+1, COALESCE(r.RDB$NULL_FLAG,f.RDB$NULL_FLAG,0)" +
               (includeComments ? ", CAST(SUBSTRING(r.RDB$DESCRIPTION FROM 1 FOR 2000) AS VARCHAR(2000))" : "") +
               " FROM RDB$RELATION_FIELDS r JOIN RDB$RELATIONS a ON a.RDB$RELATION_NAME=r.RDB$RELATION_NAME "
               "JOIN RDB$FIELDS f ON f.RDB$FIELD_NAME=r.RDB$FIELD_SOURCE LEFT JOIN RDB$TYPES t "
               "ON t.RDB$TYPE=f.RDB$FIELD_TYPE AND t.RDB$FIELD_NAME='RDB$FIELD_TYPE' WHERE 1=1" +
               QString(includeSystem ? "" : " AND COALESCE(a.RDB$SYSTEM_FLAG,0)=0") +
               (object.isEmpty() ? QString{} : " AND r.RDB$RELATION_NAME=" + literal(object, kind)) + " ORDER BY 1,4";
    if (kind == DatabaseKind::ClickHouse)
        return QString("SELECT table, name, type, position") + (includeComments ? ", comment" : "") +
            " FROM system.columns WHERE database = " + name +
            (object.isEmpty() ? QString{} : " AND table = " + literal(object, kind)) + " ORDER BY table, position";
    if (includeComments && kind == DatabaseKind::DuckDb)
        return "SELECT table_name, column_name, data_type, column_index, comment FROM duckdb_columns() "
               "WHERE database_name=current_database() AND schema_name=" + name +
               " AND table_name=" + literal(object, kind) + " ORDER BY column_index";
    if (includeComments && isDistributedPostgres(kind))
        return "SELECT t.table_name, t.column_name, t.data_type, t.ordinal_position, "
               "col_description(c.oid,t.ordinal_position) FROM information_schema.columns t "
               "JOIN pg_catalog.pg_namespace s ON s.nspname=t.table_schema "
               "JOIN pg_catalog.pg_class c ON c.relnamespace=s.oid AND c.relname=t.table_name "
               "WHERE t.table_schema=" + name + " AND t.table_name=" + literal(object, kind) +
               " ORDER BY t.ordinal_position";
    const QString catalogFilter = kind == DatabaseKind::DuckDb ? " AND table_catalog = current_database()" : "";
    return "SELECT table_name, column_name, data_type, ordinal_position FROM information_schema.columns "
        "WHERE table_schema = " + name + catalogFilter +
        (object.isEmpty() ? QString{} : " AND table_name = " + literal(object, kind)) +
        " ORDER BY table_name, ordinal_position";
}
QString indexSql(const ConnectionProfile& profile, const CatalogNode& node, bool definition) {
    const auto kind = profile.driver;
    const auto scope = literal(scopeName(profile, node), kind);
    const auto table = literal(node.object, kind);
    const auto index = literal(node.name, kind);
    if (kind == DatabaseKind::DuckDb)
        return "SELECT index_name, sql FROM duckdb_indexes() WHERE database_name=current_database() "
               "AND schema_name=" + scope + " AND table_name=" + table +
               (definition ? " AND index_name=" + index : " ORDER BY index_name");
    if (kind == DatabaseKind::ClickHouse)
        return "SELECT name, type_full AS type, expr AS expression, granularity FROM system.data_skipping_indices "
               "WHERE database=" + scope + " AND table=" + table +
               (definition ? " AND name=" + index : " ORDER BY name");
    if (isAnalyticalMySql(kind))
        return "SELECT INDEX_NAME, INDEX_TYPE, COLUMN_NAME, SEQ_IN_INDEX, INDEX_COMMENT "
               "FROM information_schema.statistics WHERE TABLE_SCHEMA=" + scope + " AND TABLE_NAME=" + table +
               (definition ? " AND INDEX_NAME=" + index : QString{}) + " ORDER BY INDEX_NAME, SEQ_IN_INDEX";
    return "SELECT indexname, indexdef AS definition FROM pg_catalog.pg_indexes WHERE schemaname=" +
           scope + " AND tablename=" + table + (definition ? " AND indexname=" + index : " ORDER BY indexname");
}
QString constraintSql(const ConnectionProfile& profile, const CatalogNode& node, bool definition) {
    const auto kind = profile.driver;
    const auto scope = literal(scopeName(profile, node), kind);
    const auto table = literal(node.object, kind);
    const auto name = literal(node.name, kind);
    if (kind == DatabaseKind::DuckDb)
        return "SELECT constraint_name, constraint_type, constraint_text AS definition FROM duckdb_constraints() "
               "WHERE database_name=current_database() AND schema_name=" + scope + " AND table_name=" + table +
               (definition ? " AND constraint_name=" + name : " ORDER BY constraint_name");
    const QString property = definition ? "pg_get_constraintdef(c.oid) AS definition" :
        "CASE c.contype WHEN 'p' THEN 'PRIMARY KEY' WHEN 'f' THEN 'FOREIGN KEY' "
        "WHEN 'u' THEN 'UNIQUE' WHEN 'c' THEN 'CHECK' WHEN 'x' THEN 'EXCLUDE' "
        "WHEN 'n' THEN 'NOT NULL' ELSE c.contype::text END AS constraint_type";
    return "SELECT c.conname AS constraint_name, " + property +
           " FROM pg_catalog.pg_constraint c JOIN pg_catalog.pg_class t ON t.oid=c.conrelid "
           "JOIN pg_catalog.pg_namespace n ON n.oid=t.relnamespace WHERE n.nspname=" + scope +
           " AND t.relname=" + table + (definition ? " AND c.conname=" + name : " ORDER BY c.conname");
}
QueryResult checked(Database& db, const QString& sql, int rows, const Cancellation& token) {
    auto result = db.execute(sql, {rows, 8 * 1024 * 1024, 8192}, token);
    if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
    return result;
}
QString firebirdRoutinesSql(bool procedure, bool includePackages) {
    const QString source = procedure ? "PROCEDURE" : "FUNCTION";
    return "SELECT TRIM(RDB$" + source + "_NAME), TRIM(RDB$PACKAGE_NAME), " +
           QString(procedure ? "RDB$PROCEDURE_TYPE" : "NULL") + " FROM RDB$" + source +
           "S WHERE RDB$SYSTEM_FLAG=0 AND COALESCE(RDB$PRIVATE_FLAG,0)=0" +
           (includePackages ? QString{} : " AND RDB$PACKAGE_NAME IS NULL") + " ORDER BY 2,1";
}
QString firebirdRoutineParametersSql(bool procedure, const QString &name = {}) {
    const auto object = procedure ? "PROCEDURE" : "FUNCTION";
    const auto arguments = procedure ? "PROCEDURE_PARAMETERS" : "FUNCTION_ARGUMENTS";
    const auto member = procedure ? "RDB$PARAMETER_NAME" : "RDB$ARGUMENT_NAME";
    const auto ordinal = procedure ? "RDB$PARAMETER_NUMBER" : "RDB$ARGUMENT_POSITION";
    const auto direction = procedure ? "r.RDB$PARAMETER_TYPE"
        : "CASE WHEN r.RDB$ARGUMENT_POSITION=p.RDB$RETURN_ARGUMENT THEN 1 ELSE 0 END";
    const auto id = QStringLiteral("RDB$%1_NAME").arg(object);
    return "SELECT TRIM(r." + id + "), TRIM(r.RDB$PACKAGE_NAME), TRIM(r." + member + "), " +
           design::firebirdFieldTypeSql() + ", r." + ordinal + ", " + direction +
           ", CASE WHEN r.RDB$DEFAULT_SOURCE IS NOT NULL THEN 1 ELSE 0 END "
           "FROM RDB$" + QString(arguments) + " r JOIN RDB$" + object + "S p ON r." + id + "=p." + id +
           " AND r.RDB$PACKAGE_NAME IS NOT DISTINCT FROM p.RDB$PACKAGE_NAME "
           "LEFT JOIN RDB$FIELDS f ON f.RDB$FIELD_NAME=r.RDB$FIELD_SOURCE LEFT JOIN RDB$TYPES t "
           "ON t.RDB$TYPE=f.RDB$FIELD_TYPE AND t.RDB$FIELD_NAME='RDB$FIELD_TYPE' "
           "WHERE p.RDB$SYSTEM_FLAG=0 AND COALESCE(p.RDB$PRIVATE_FLAG,0)=0" +
           (name.isEmpty() ? QString{} : " AND r.RDB$PACKAGE_NAME IS NULL AND r." + id + "=" +
            literal(name, DatabaseKind::Firebird)) + " ORDER BY 2,1,6,5";
}
void appendFirebirdRoutines(MetadataSnapshot &snapshot, Database &db, const Cancellation &cancel) {
    using RoutineKind = sql::compiler::RoutineKind;
    QVector<MetadataObject> definitions;
    for (const bool procedure : {true, false}) {
        if (cancel->load()) return;
        const auto routines = checked(db, firebirdRoutinesSql(procedure, true), 10000, cancel);
        const auto arguments = checked(db, firebirdRoutineParametersSql(procedure), 50000, cancel);
        if (routines.truncated || routines.cellTruncated || routines.cancelled ||
            arguments.truncated || arguments.cellTruncated || arguments.cancelled) {
            snapshot.objectWarning = "Firebird 例程签名读取不完整";
            return;
        }
        QHash<QPair<QString, QString>, qsizetype> indexes;
        for (const auto &row : routines.rows) {
            MetadataObject object;
            object.database = snapshot.database;
            object.packageName = row.value(1).toString();
            object.kind = procedure ? "procedure" : "function";
            if (!object.packageName.isEmpty()) object.kind.prepend("package_");
            object.name = row.value(0).toString();
            object.key = QStringLiteral("%1:%2:%3:%4").arg(object.kind,
                QString::number(object.packageName.size()), object.packageName, object.name);
            if (procedure) {
                const auto kind = row.value(2).toInt();
                object.routineKind = kind == 1 ? RoutineKind::TableFunction :
                                     kind == 2 ? RoutineKind::Procedure : RoutineKind::Unknown;
            } else {
                object.routineKind = RoutineKind::Scalar;
            }
            indexes.insert({object.packageName, object.name}, definitions.size());
            definitions.push_back(std::move(object));
        }
        for (const auto &row : arguments.rows) {
            if (cancel->load()) return;
            const auto found = indexes.constFind({row.value(1).toString(), row.value(0).toString()});
            if (found == indexes.cend()) continue;
            auto &routine = definitions[found.value()];
            const bool input = row.value(5).toInt() == 0;
            const bool hasDefault = row.value(6).toInt() != 0;
            MetadataColumn column{row.value(2).toString(), row.value(3).toString(),
                                  input ? QStringLiteral("IN") : QStringLiteral("OUT"), row.value(4).toInt(),
                                  input, hasDefault};
            if (input) {
                ++routine.maxArgs;
                if (!hasDefault) ++routine.minArgs;
                routine.columns.push_back(std::move(column));
            } else if (procedure) {
                routine.resultColumns.push_back(std::move(column));
            } else {
                routine.type = std::move(column.type);
            }
        }
    }
    snapshot.objects += std::move(definitions);
    snapshot.routinesComplete = true;
}
QString qualified(const ConnectionProfile& profile, const CatalogNode& node) {
    if (profile.driver == DatabaseKind::DuckDb)
        return tableQualifiedName(profile, node);
    const auto quote = [&](const QString& name) { return quoteIdentifier(name, profile.driver); };
    const auto scope = profile.driver == DatabaseKind::Firebird ? QString{} : scopeName(profile, node);
    return (scope.isEmpty() ? QString{} : quote(scope) + '.') + quote(node.object);
}
}
CatalogResult loadExtendedCatalog(Database& db, const ConnectionProfile& profile, const CatalogNode& parent,
                                  const Cancellation& cancel) {
    const auto kind = profile.driver;
    CatalogResult result;
    auto add = [&](const QString& type, const QString& name, const QString& detail = {},
                   bool expandable = true, const QString& comment = {}) {
        if (name.isEmpty()) return;
        auto node = parent;
        node.kind = type;
        node.name = name;
        node.detail = detail;
        node.comment = comment;
        node.expandable = expandable;
        if (type == "database") { node.database = name; node.schema.clear(); }
        else if (type == "schema") { node.schema = name; if (node.database.isEmpty()) node.database = profile.database; }
        else if (type == "table" || type == "view" || type == "materializedView" || type == "mongoCollection" ||
                 (kind == DatabaseKind::Firebird && (type == "function" || type == "procedure"))) node.object = name;
        result.nodes << std::move(node);
    };
    auto rows = [&](const QString& sql, const QString& fallback = {}) {
        auto query = db.execute(sql, {10000, 8 * 1024 * 1024, 8192}, cancel);
        // Compatibility servers can expose the object catalog without its comment fields.
        if (!query.error.isEmpty() && !query.cancelled && !cancel->load() &&
            !fallback.isEmpty() && sql != fallback)
            query = checked(db, fallback, 10000, cancel);
        else if (!query.error.isEmpty())
            throw std::runtime_error(query.error.toStdString());
        result.cancelled |= query.cancelled;
        result.truncated |= query.truncated || query.cellTruncated;
        return query.rows;
    };
    const auto& node = parent.kind;
    if (kind == DatabaseKind::Firebird) {
        const auto object = literal(parent.object, kind);
        if (node == "connection") add("database", profile.database);
        else if (node == "database") {
            add("tables", "表");
            add("views", "视图");
            add("sequences", "序列");
            add("functions", "函数");
            add("procedures", "存储过程");
        } else if (node == "functions" || node == "procedures") {
            const bool procedure = node == "procedures";
            for (const auto &row : rows(firebirdRoutinesSql(procedure, false)))
                add(procedure ? "procedure" : "function", row.value(0).toString());
        } else if (node == "function" || node == "procedure") {
            add("parameters", "参数", node);
        } else if (node == "parameters") {
            const auto parameters = [&](bool procedure) {
                for (const auto &row : rows(firebirdRoutineParametersSql(procedure, parent.object))) {
                    const bool output = row.value(5).toInt() != 0;
                    const auto label = row.value(2).toString();
                    add("parameter", output && !procedure && label.isEmpty() ? QStringLiteral("RETURN") : label,
                        (output ? QStringLiteral("OUT ") : QStringLiteral("IN ")) + row.value(3).toString(), false);
                }
            };
            parameters(parent.detail == "procedure");
        } else if (node == "tables" || node == "views") {
            for (const auto &row : rows(tableListSql(kind, {}, true), tableListSql(kind, {}))) {
                const bool view = row.value(1).toString() == "VIEW";
                if (view == (node == "views"))
                    add(view ? "view" : "table", row.value(0).toString(), {}, true, row.value(3).toString());
            }
        } else if (node == "table" || node == "view") {
            add("columns", "字段");
            if (node == "table") {
                add("constraints", "约束");
                add("primaryKeys", "主键");
                add("indexes", "索引");
                add("foreignKeys", "外键");
                add("checks", "检查");
                add("triggers", "触发器");
            }
        } else if (node == "primaryKeys") {
            auto tableNode=parent;
            tableNode.kind="table";
            const auto table=readTableDefinition(db,profile,tableNode,cancel,true);
            QStringList names;
            for (const auto index:primaryKeyColumns(table)) names<<table.columns.at(index).name;
            if (!table.primaryKeyName.isEmpty())
                add("primaryKey",table.primaryKeyName,formatIdentifierList(names,kind),false);
        } else if (node == "indexes" || node == "foreignKeys" || node == "checks") {
            const auto table = readTableDefinition(db, profile, parent, cancel);
            const auto category = node == "indexes" ? TableObjectKind::Index :
                node == "foreignKeys" ? TableObjectKind::ForeignKey : TableObjectKind::Check;
            for (const auto& entry : table.objects)
                if (entry.kind == category) add(tableObjectKindKey(category), entry.name, entry.expression, false);
        } else if (node == "columns") {
            for (const auto &row : rows(columnsSql(kind, {}, parent.object, true), columnsSql(kind, {}, parent.object)))
                add("column", row.value(1).toString(), row.value(2).toString(), false, row.value(5).toString());
        } else if (node == "constraints") {
            for (const auto &row : rows("SELECT TRIM(RDB$CONSTRAINT_NAME), TRIM(RDB$CONSTRAINT_TYPE) "
                    "FROM RDB$RELATION_CONSTRAINTS WHERE RDB$RELATION_NAME=" + object + " ORDER BY 1"))
                add("constraint", row.value(0).toString(), row.value(1).toString(), false);
        } else if (node == "sequences") {
            for (const auto &row : rows("SELECT TRIM(RDB$GENERATOR_NAME) FROM RDB$GENERATORS "
                    "WHERE COALESCE(RDB$SYSTEM_FLAG,0)=0 ORDER BY 1"))
                add("sequence", row.value(0).toString(), {}, false);
        }
        return result;
    }
    if (isMongoFamily(kind)) {
        QString command;
        if (node == "connection") command = "listDatabases";
        else if (node == "database") command = "listCollections";
        else if (node == "mongoCollection") command = "listIndexes";
        if (command.isEmpty()) return result;
        for (const auto& row : rows(mongoCatalogCommand(command, parent.object))) {
            const auto doc = QJsonDocument::fromJson(row.value(0).toString().toUtf8()).object();
            const auto name = doc.value("name").toString();
            if (node == "connection") add("database", name);
            else if (node == "database") add("mongoCollection", name, doc.value("type").toString(),
                                              doc.value("type").toString() != "view");
            else if (!name.isEmpty()) result.nodes<<mongoIndexNode(parent,doc);
        }
        return result;
    }
    const bool schemaLayer = usesNativePostgres(kind) || kind == DatabaseKind::DuckDb;
    if (node == "connection") {
        if (kind == DatabaseKind::DuckDb) {
            for (const auto& row : rows("SELECT schema_name,catalog_name FROM information_schema.schemata "
                                        "WHERE catalog_name=current_database() ORDER BY schema_name")) {
                const auto size = result.nodes.size();
                add("schema", row.value(0).toString());
                if (result.nodes.size() > size) result.nodes.last().database = row.value(1).toString();
            }
        } else {
            const auto sql = kind == DatabaseKind::ClickHouse ? QString("SELECT name FROM system.databases ORDER BY name") :
                kind==DatabaseKind::CockroachDb ? QString("SELECT database_name FROM [SHOW DATABASES] ORDER BY 1") :
                schemaLayer ? QString("SELECT datname FROM pg_catalog.pg_database ORDER BY datname") : QString("SHOW DATABASES");
            for (const auto& row : rows(sql)) add("database", row.value(0).toString());
        }
    } else if (node == "database" && schemaLayer) {
        for (const auto& row : rows("SELECT schema_name FROM information_schema.schemata ORDER BY schema_name"))
            add("schema", row.value(0).toString());
    } else if (node == "database" || node == "schema") {
        add("tables", "表");
        add("views", "视图");
        if(supportsCrossDatabaseTriggers(kind))add("triggers","触发器");
        if (kind == DatabaseKind::ClickHouse || isDistributedPostgres(kind) || hasOlapWorkbench(kind))
            add("materializedViews", "物化视图");
        if (usesOlapRoutines(kind))
            add("functions","函数");
        if (isDistributedPostgres(kind)) {
            add("functions","函数");
            add("procedures","存储过程");
        }
        if (kind==DatabaseKind::GBase8a && !parent.database.isEmpty() && !isSystemCatalogNode(kind,parent)) {
            try {
                if (gbaseMaterializedViewsEnabled(db,cancel))
                    add("materializedViews","物化视图");
            } catch (const std::exception&) {
                if (cancel->load()) result.cancelled=true;
            }
            // The documented compatibility catalog can be empty or inaccessible.
            // Offer the group when the selected VC actually exposes triggers.
            try {
                const auto cluster=gbaseSessionVirtualCluster(db,cancel);
                const auto visible=db.executeBound(
                    "SELECT TRIGGER_NAME FROM information_schema.TRIGGERS "
                    "WHERE TRIGGER_SCHEMA=? AND COALESCE(TRIGGER_VC,'')=? LIMIT 1",
                    {parent.database,cluster},{1,8192,2048},cancel);
                if (!visible.cancelled && visible.error.isEmpty() && !visible.rows.isEmpty())
                    add("triggers","触发器");
            } catch (const std::exception&) {
                if (cancel->load()) result.cancelled=true;
            }
        }
    } else if (node=="materializedViews" && kind==DatabaseKind::GBase8a) {
        return readGbaseMaterializedViews(db,parent,cancel);
    } else if (node=="triggers" && kind==DatabaseKind::GBase8a) {
        const auto cluster=gbaseSessionVirtualCluster(db,cancel);
        const auto triggers=db.executeBound(
            "SELECT TRIGGER_NAME,EVENT_OBJECT_TABLE,ACTION_TIMING,EVENT_MANIPULATION "
            "FROM information_schema.TRIGGERS WHERE TRIGGER_SCHEMA=? AND COALESCE(TRIGGER_VC,'')=? ORDER BY 1",
            {parent.database,cluster},{10000,8*1024*1024,8192},cancel);
        result.error=triggers.error;
        result.cancelled=triggers.cancelled;
        result.truncated=triggers.truncated || triggers.cellTruncated;
        for (const auto& row:triggers.rows) {
            const auto before=result.nodes.size();
            add("trigger",row.value(0).toString(),row.value(2).toString()+" "+row.value(3).toString(),false);
            if (result.nodes.size()==before) continue;
            auto& trigger=result.nodes.last();
            trigger.object=trigger.name;
            trigger.tableProperties["gbaseTriggerCluster"]=cluster;
            trigger.tableProperties["gbaseTriggerTable"]=row.value(1).toString();
        }
    } else if (node=="functions" && usesOlapRoutines(kind)) {
        return loadOlapRoutines(db,profile,parent,cancel);
    } else if (node=="materializedViews" && hasOlapWorkbench(kind)) {
        if (kind==DatabaseKind::StarRocks) {
            for (const auto& row:rows("SELECT TABLE_NAME FROM information_schema.materialized_views WHERE TABLE_SCHEMA="+
                                         olapString(parent.database)+" AND REFRESH_TYPE='ASYNC' ORDER BY TABLE_NAME"))
                add("materializedView",row.value(0).toString());
        } else {
            for (const auto& row:rows("SELECT Name FROM mv_infos('database'="+olapString(parent.database)+") ORDER BY Name"))
                add("materializedView",row.value(0).toString());
        }
    } else if (node == "materializedViews" && kind == DatabaseKind::ClickHouse) {
        const auto database = literal(scopeName(profile, parent), kind);
        const auto select = "SELECT name, toString(uuid), comment, ";
        const auto from = " FROM system.tables WHERE engine='MaterializedView' AND database=" +
            database + " ORDER BY name";
        const auto refreshable = "name IN (SELECT view FROM system.view_refreshes WHERE database=" + database + ")";
        for (const auto& row : rows(select + refreshable + from, QString(select) + "0" + from)) {
            if (row.value(0).toString().isEmpty()) continue;
            const auto uuid = row.value(1).toString();
            const bool scheduled = row.value(3).toBool();
            add("materializedView", row[0].toString(), scheduled ? "定时刷新" : "写入触发", true,
                row.value(2).toString());
            auto& view = result.nodes.last();
            view.key = uuid == "00000000-0000-0000-0000-000000000000" ? QString{} : uuid;
            view.tableProperties["scheduledRefresh"] = scheduled;
        }
    } else if (kind==DatabaseKind::YugabyteDb && node=="materializedViews") {
        const auto schema=literal(parent.schema,kind);
        const auto values=rows("SELECT v.matviewname,c.oid::text,obj_description(c.oid,'pg_class') "
            "FROM pg_catalog.pg_matviews v JOIN pg_catalog.pg_namespace n ON n.nspname=v.schemaname "
            "JOIN pg_catalog.pg_class c ON c.relnamespace=n.oid AND c.relname=v.matviewname "
            "WHERE v.schemaname="+schema+" ORDER BY v.matviewname");
        for (const auto& row:values) {
            const auto before=result.nodes.size();
            add("materializedView",row.value(0).toString(),{},true,row.value(2).toString());
            if (result.nodes.size()>before) result.nodes.last().key=row.value(1).toString();
        }
    } else if (kind==DatabaseKind::CockroachDb &&
               (node=="tables" || node=="views" || node=="materializedViews")) {
        const auto type = node=="tables" ? "table" : node=="views" ? "view" : "materialized view";
        const auto target = node=="materializedViews" ? "materializedView" : type;
        for (const auto& row : rows("SELECT t.table_name,c.oid::text,obj_description(c.oid,'pg_class') "
                "FROM [SHOW TABLES] t JOIN pg_catalog.pg_namespace s ON s.nspname=t.schema_name "
                "JOIN pg_catalog.pg_class c ON c.relnamespace=s.oid AND c.relname=t.table_name "
                "WHERE t.schema_name=" + literal(parent.schema,kind) + " AND t.type=" + literal(type,kind) +
                " ORDER BY t.table_name")) {
            const auto before=result.nodes.size();
            add(target,row.value(0).toString(),{},true,row.value(2).toString());
            if (result.nodes.size()>before) result.nodes.last().key=row.value(1).toString();
        }
    } else if ((node == "tables" || node == "views") && kind == DatabaseKind::ClickHouse) {
        const bool views = node == "views";
        const auto database = literal(scopeName(profile, parent), kind);
        const auto selected = " FROM system.tables WHERE database=" + database +
            " AND engine <> 'MaterializedView' AND positionCaseInsensitive(engine, 'view')" +
            QString(views ? ">0" : "=0") + " ORDER BY name";
        for (const auto& row : rows("SELECT name, CAST(engine AS String), comment, toString(uuid)" + selected,
                                    "SELECT name, CAST(engine AS String)" + selected)) {
            if (row.value(0).toString().isEmpty()) continue;
            add(views ? "view" : "table", row.value(0).toString(), row.value(1).toString(),
                true, row.value(2).toString());
            const auto uuid = row.value(3).toString();
            if (!QUuid(uuid).isNull()) result.nodes.last().key = uuid;
        }
    } else if (node == "tables" || node == "views") {
        const auto scope = scopeName(profile, parent);
        QSet<QString> materialized;
        if (node=="tables" && hasOlapWorkbench(kind)) {
            const auto query=kind==DatabaseKind::StarRocks ?
                "SELECT TABLE_NAME FROM information_schema.materialized_views WHERE TABLE_SCHEMA="+olapString(scope)+" AND REFRESH_TYPE='ASYNC'" :
                "SELECT Name FROM mv_infos('database'="+olapString(scope)+")";
            const auto objects=db.execute(query,{10000,8*1024*1024,8192},cancel);
            if (objects.cancelled || cancel->load()) {result.cancelled=true;return result;}
            for (const auto& row:objects.rows) materialized.insert(row.value(0).toString());
        }
        if (node=="views" && kind==DatabaseKind::GBase8a && !isSystemCatalogNode(kind,parent) &&
            gbaseMaterializedViewsEnabled(db,cancel)) {
            try {
                const auto views=readGbaseMaterializedViews(db,parent,cancel);
                for (const auto& view:views.nodes) materialized.insert(view.object);
                if (views.cancelled) {result.cancelled=true;return result;}
            } catch (const std::exception&) {
                if (cancel->load()) {result.cancelled=true;return result;}
            }
        }
        for (const auto& row : rows(tableListSql(kind, scope, true), tableListSql(kind, scope))) {
            const auto view = row.value(1).toString().contains("VIEW", Qt::CaseInsensitive);
            if (view == (node == "views") && !materialized.contains(row.value(0).toString()))
                add(view ? "view" : "table", row.value(0).toString(), row.value(2).toString(), true, row.value(3).toString());
        }
    } else if (node == "table" || node == "view" || node == "materializedView") {
        add("columns", "字段");
        if(supportsCrossDatabaseTriggers(kind))add("triggers","触发器");
        if (node == "table") {
            add("indexes", "索引");
            if (kind == DatabaseKind::DuckDb || usesPostgresCompatibleSql(kind))
                add("constraints", "约束");
            if (kind==DatabaseKind::ClickHouse) add("checks", "检查");
            if (isAnalyticalMySql(kind)) add("foreignKeys","外键");
            if (kind==DatabaseKind::DuckDb || isDistributedPostgres(kind)) {
                add("foreignKeys", "外键");
                add("checks", "检查");
            }
        }
    } else if (kind==DatabaseKind::ClickHouse && (node=="indexes" || node=="checks")) {
        auto relation=parent;
        relation.kind="table";
        const auto definition=readTableDefinition(db,profile,relation,cancel);
        const auto category=node=="indexes"?TableObjectKind::Index:TableObjectKind::Check;
        const auto key=definition.node.tableProperties.value("primaryKeyExpression").toString();
        if (category==TableObjectKind::Index && !key.isEmpty())
            add("primaryKey","PRIMARY KEY",key,false);
        for (const auto& item:definition.objects)
            if (item.kind==category) add(tableObjectKindKey(category),item.name,item.expression,false);
    } else if ((isDistributedPostgres(kind) || kind==DatabaseKind::DuckDb) &&
               (node == "indexes" || node == "foreignKeys" || node == "checks")) {
        const auto definition = readTableDefinition(db, profile, parent, cancel);
        const auto category = node=="indexes" ? TableObjectKind::Index :
            node=="foreignKeys" ? TableObjectKind::ForeignKey : TableObjectKind::Check;
        if (category==TableObjectKind::Index) {
            const bool visibleKey = std::any_of(definition.columns.cbegin(), definition.columns.cend(),
                [](const auto& column) { return column.primaryKey>0; });
            if (visibleKey) add("primaryKey",definition.primaryKeyName,"PRIMARY KEY",false);
        }
        for (const auto& object : definition.objects)
            if (object.kind==category) add(tableObjectKindKey(category),object.name,object.expression,false);
    } else if (kind==DatabaseKind::GBase8a && node=="indexes") {
        auto relation=parent;
        relation.kind="table";
        const auto table=readAnalyticalJdbcTable(db,profile,relation,cancel,true);
        if (!table.primaryKeyName.isEmpty()) add("primaryKey",table.primaryKeyName,"PRIMARY KEY",false);
        for (const auto& index:table.objects) add("index",index.name,index.method,false);
    } else if (hasOlapWorkbench(kind) && (node=="indexes" || node=="foreignKeys")) {
        auto table=parent;
        table.kind="table";
        const auto metadata=readOlapTable(db,profile,table,cancel,true);
        if (node=="indexes" && !primaryKeyColumns(metadata).isEmpty())
            add("primaryKey","PRIMARY KEY",metadata.node.tableProperties["olapKeyModel"].toString(),false);
        for (const auto& object:metadata.objects) {
            if (node=="indexes" && object.kind==TableObjectKind::Index) add("index",object.name,object.method,false);
            if (node=="foreignKeys" && object.kind==TableObjectKind::ForeignKey) add("foreignKey",object.name,object.expression,false);
        }
    } else if (node == "indexes") {
        QSet<QString> names;
        for (const auto& row : rows(indexSql(profile,parent,false))) {
            const auto name = row.value(0).toString();
            if (names.contains(name)) continue;
            names.insert(name);
            add("index", name, row.value(1).toString(), false);
        }
    } else if (node == "constraints") {
        for (const auto& row : rows(constraintSql(profile,parent,false)))
            add("constraint", row.value(0).toString(), row.value(1).toString(), false);
    } else if (node == "columns") {
        const auto scope = scopeName(profile, parent);
        for (const auto& row : rows(columnsSql(kind, scope, parent.object, true),
                                    columnsSql(kind, scope, parent.object)))
            add("column", row.value(1).toString(), row.value(2).toString(), false, row.value(4).toString());
    }
    return result;
}
QString extendedPreview(const ConnectionProfile& p, const CatalogNode& node) {
    if (isMongoFamily(p.driver)) return mongoCatalogCommand("find", node.object);
    return "SELECT * FROM " + qualified(p,node) + (p.driver == DatabaseKind::Firebird ? " ROWS 100" : " LIMIT 100");
}
QString extendedDefinition(const ConnectionProfile& p, const CatalogNode& node) {
    if (isMongoFamily(p.driver))
        return mongoCatalogCommand(node.kind == "index" ? "listIndexes" : "collectionInfo", node.object);
    if (p.driver == DatabaseKind::Firebird) {
        const auto object = literal(node.object, p.driver);
        const auto name = literal(node.name, p.driver);
        if (node.kind=="database")
            return "SELECT m.MON$DATABASE_NAME AS \"文件\", TRIM(d.RDB$CHARACTER_SET_NAME) AS \"字符集\", "
                   "m.MON$ODS_MAJOR AS \"ODS 主版本\",m.MON$ODS_MINOR AS \"ODS 次版本\", "
                   "m.MON$PAGE_SIZE AS \"页大小\",m.MON$SQL_DIALECT AS \"SQL 方言\", "
                   "m.MON$READ_ONLY AS \"只读\",m.MON$FORCED_WRITES AS \"同步写入\", "
                   "m.MON$CREATION_DATE AS \"创建时间\" FROM MON$DATABASE m CROSS JOIN RDB$DATABASE d";
        if (node.kind=="primaryKey")
            return "SELECT TRIM(i.RDB$FIELD_NAME) AS \"字段\", i.RDB$FIELD_POSITION+1 AS \"顺序\", "
                   "TRIM(c.RDB$INDEX_NAME) AS \"索引\" FROM RDB$RELATION_CONSTRAINTS c "
                   "JOIN RDB$INDEX_SEGMENTS i ON i.RDB$INDEX_NAME=c.RDB$INDEX_NAME "
                   "WHERE c.RDB$CONSTRAINT_TYPE='PRIMARY KEY' AND c.RDB$RELATION_NAME="+object+
                   " AND c.RDB$CONSTRAINT_NAME="+name+" ORDER BY i.RDB$FIELD_POSITION";
        if (node.kind == "view")
            return "SELECT RDB$VIEW_SOURCE AS definition, RDB$RELATION_ID FROM RDB$RELATIONS "
                   "WHERE RDB$RELATION_TYPE=1 AND COALESCE(RDB$SYSTEM_FLAG,0)=0 AND RDB$RELATION_NAME=" + object;
        if (node.kind == "function" || node.kind == "procedure") {
            const auto component = node.kind.toUpper();
            return "SELECT RDB$" + component + "_SOURCE AS definition FROM RDB$" + component +
                   "S WHERE RDB$PACKAGE_NAME IS NULL AND RDB$" + component + "_NAME=" + name;
        }
        if (node.kind == "sequence")
            return "SELECT TRIM(RDB$GENERATOR_NAME) AS name, RDB$INITIAL_VALUE AS initial_value, "
                   "RDB$GENERATOR_INCREMENT AS increment_by FROM RDB$GENERATORS WHERE RDB$GENERATOR_NAME=" + name;
        if (node.kind == "index")
            return "SELECT RDB$INDEX_NAME,RDB$EXPRESSION_SOURCE,RDB$UNIQUE_FLAG,RDB$INDEX_TYPE "
                   "FROM RDB$INDICES WHERE RDB$RELATION_NAME=" + object + " AND RDB$INDEX_NAME=" + name;
        if (node.kind == "constraint")
            return "SELECT TRIM(RDB$CONSTRAINT_TYPE) AS constraint_type, TRIM(RDB$INDEX_NAME) AS index_name "
                   "FROM RDB$RELATION_CONSTRAINTS WHERE RDB$RELATION_NAME=" + object + " AND RDB$CONSTRAINT_NAME=" + name;
        return "SELECT TRIM(RDB$FIELD_NAME) AS column_name, RDB$DESCRIPTION AS description FROM RDB$RELATION_FIELDS "
               "WHERE RDB$RELATION_NAME=" + object + " ORDER BY RDB$FIELD_POSITION";
    }
    if (node.kind == "index") return indexSql(p,node,true);
    if (node.kind == "constraint") return constraintSql(p,node,true);
    const auto scope = literal(scopeName(p,node),p.driver);
    const auto name = literal(node.object,p.driver);
    if (node.kind == "schema")
        return "SELECT catalog_name, schema_name, schema_owner FROM information_schema.schemata WHERE schema_name=" + scope;
    if (node.kind == "database") {
        if (p.driver == DatabaseKind::ClickHouse)
            return "SELECT name, engine, comment FROM system.databases WHERE name=" + literal(node.database,p.driver);
        if (isAnalyticalMySql(p.driver))
            return "SELECT schema_name, default_character_set_name, default_collation_name FROM information_schema.schemata WHERE schema_name=" + scope;
        return "SELECT datname, pg_get_userbyid(datdba) AS owner FROM pg_catalog.pg_database WHERE datname=" +
               literal(node.database,p.driver);
    }
    if (p.driver == DatabaseKind::DuckDb)
        return "SELECT sql FROM " + QString(node.kind == "view" ? "duckdb_views()" : "duckdb_tables()") +
            " WHERE database_name=current_database() AND schema_name=" + scope +
            (node.kind == "view" ? " AND view_name=" : " AND table_name=") + name;
    if ((p.driver == DatabaseKind::YugabyteDb || p.driver == DatabaseKind::OpenGauss) && node.kind == "view")
        return "SELECT pg_get_viewdef(" + literal(qualified(p,node),p.driver) + "::regclass, true) AS definition";
    if (p.driver == DatabaseKind::OpenGauss && (node.kind == "function" || node.kind == "procedure"))
        return "SELECT routine_name, routine_type, routine_definition AS definition "
               "FROM information_schema.routines WHERE routine_schema=" + scope + " AND routine_name=" + name;
    if (hasOlapWorkbench(p.driver) && node.kind=="materializedView") return "SHOW CREATE MATERIALIZED VIEW "+olapName(p,node);
    if (p.driver == DatabaseKind::ClickHouse && node.kind == "materializedView")
        return "SHOW CREATE TABLE " + viewQualifiedName(p, node);
    if (p.driver == DatabaseKind::ClickHouse || p.driver == DatabaseKind::CockroachDb || isAnalyticalMySql(p.driver))
        return "SHOW CREATE " + QString(node.kind == "view" && p.driver != DatabaseKind::ClickHouse ? "VIEW " : "TABLE ") + qualified(p,node);
    return columnsSql(p.driver, scopeName(p,node), node.object);
}
MetadataSnapshot collectExtendedMetadata(Database& db, const ConnectionProfile& p, const QString& schema,
                                         const Cancellation& cancel, bool searchOnly) {
    QElapsedTimer elapsed;
    elapsed.start();
    MetadataSnapshot out;
    out.profileId = p.id;
    out.identity = metadataIdentity(p);
    out.key = metadataKey(p,p.database,schema);
    out.driver = p.driver;
    out.database = p.database;
    out.schema = schema;
    out.serverVersion = db.serverVersion();
    const auto kind = p.driver;
    const bool schemaLayer = usesNativePostgres(kind) || kind == DatabaseKind::DuckDb;
    auto scope = schemaLayer ? schema : p.database;
    if (scope.isEmpty()) {
        const auto query = checked(db, kind == DatabaseKind::ClickHouse ? "SELECT currentDatabase()" :
                                    schemaLayer ? "SELECT current_schema()" : "SELECT DATABASE()", 1, cancel);
        scope = query.rows.value(0).value(0).toString();
    }
    if (scope.isEmpty() || cancel->load()) return out;
    const bool firebird = kind == DatabaseKind::Firebird;
    out.searchPath = QStringList{firebird ? QString{} : scope};
    out.caseSensitive = kind != DatabaseKind::DuckDb;
    const auto tables = checked(db,tableListSql(kind,scope,false,firebird && !searchOnly),15000,cancel);
    const auto columns = checked(db, kind == DatabaseKind::YugabyteDb ?
        QStringLiteral("SELECT c.relname,a.attname,") + metadata_detail::postgresAttributeTypeSql + ",a.attnum "
        "FROM pg_catalog.pg_attribute a JOIN pg_catalog.pg_class c ON c.oid=a.attrelid "
        "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace " + metadata_detail::postgresAttributeTypeJoins +
        "WHERE a.attnum>0 AND NOT a.attisdropped AND c.relkind IN('r','p','v','m','f') "
        "AND pg_catalog.has_column_privilege(c.oid,a.attnum,'SELECT,INSERT,UPDATE,REFERENCES') "
        "AND n.nspname=" + literal(scope,kind) + " ORDER BY c.relname,a.attnum" :
        columnsSql(kind,scope,{},false,firebird && !searchOnly), 50000, cancel);
    QHash<QString,int> indexes;
    for (const auto& row : tables.rows) {
        MetadataObject object;
        object.database = p.database;
        if (schemaLayer) object.schema = scope;
        else object.database = scope;
        object.kind = kind == DatabaseKind::ClickHouse && row.value(2).toString() == "MaterializedView" ?
            "materializedView" : row.value(1).toString().contains("VIEW",Qt::CaseInsensitive) ? "view" : "table";
        object.name = row.value(0).toString();
        object.key = scope + ':' + object.kind + ':' + object.name;
        indexes.insert(object.name,out.objects.size());
        out.objects << std::move(object);
    }
    for (const auto& row : columns.rows) {
        const auto it = indexes.constFind(row.value(0).toString());
        if (it != indexes.cend()) {
            MetadataColumn column{row.value(1).toString(),row.value(2).toString(),{},row.value(3).toInt()};
            if (firebird) column.nonNullKnown = row.value(4).toInt() == 1;
            out.objects[*it].columns << std::move(column);
        }
    }
    out.tablesComplete = !tables.truncated && !tables.cellTruncated && !tables.cancelled;
    out.columnsComplete = !columns.truncated && !columns.cellTruncated && !columns.cancelled;
    if (firebird && !searchOnly && out.columnsComplete && !cancel->load() && elapsed.elapsed() < 12000) {
        try {
            const auto keys = checked(db,
                "SELECT TRIM(c.RDB$RELATION_NAME), TRIM(s.RDB$FIELD_NAME) "
                "FROM RDB$RELATION_CONSTRAINTS c JOIN RDB$INDEX_SEGMENTS s "
                "ON s.RDB$INDEX_NAME=c.RDB$INDEX_NAME WHERE c.RDB$CONSTRAINT_TYPE='PRIMARY KEY' "
                "ORDER BY c.RDB$RELATION_NAME, s.RDB$FIELD_POSITION", 50000, cancel);
            if (!keys.truncated && !keys.cellTruncated && !keys.cancelled)
                for (const auto &row : keys.rows) {
                    const auto index = indexes.constFind(row.value(0).toString());
                    if (index != indexes.cend()) out.objects[*index].primaryKey << row.value(1).toString();
                }
        } catch (const std::exception &) {
            if (cancel->load()) throw;
            out.objectWarning = "主键目录未完成";
        }
    }
    if (firebird && !cancel->load() && elapsed.elapsed() < 12000) {
        try {
            appendFirebirdRoutines(out, db, cancel);
        } catch (const std::exception &) {
            if (cancel->load()) throw;
            out.objectWarning = "Firebird 例程目录未完成";
        }
    }
    if (kind == DatabaseKind::YugabyteDb && !searchOnly && !cancel->load()) {
        if (elapsed.elapsed() < 12000) {
            try {
                metadata_detail::appendPostgresTypeMetadata(out, scope, [&](const QString &sql, int rows) {
                    return checked(db, sql, rows, cancel);
                });
            } catch (const std::exception &) {
                out.objectWarning = "复合类型和枚举目录未完成";
            }
        }
    }
    if (!searchOnly && (kind == DatabaseKind::YugabyteDb || firebird)) {
        prepareMetadataTypeFacts(out,cancel);
        if (cancel->load()) throw std::runtime_error("metadata refresh cancelled");
        out.refreshedMs = QDateTime::currentMSecsSinceEpoch();
        out.verified = true;
        if (p.http.enabled || !p.advanced.initialSql.trimmed().isEmpty())
            out.tablesComplete = out.columnsComplete = false;
    }
    return out;
}
}
