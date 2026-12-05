#include "navidog/postgres_materialized_view.hpp"
#include "navidog/database_tools.hpp"
#include "navidog/sql.hpp"
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

namespace navidog {
namespace {
constexpr auto engine = DatabaseKind::PostgreSQL;
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QString ident(const QString& value) {
    if (value.isEmpty() || value.toUtf8().size() > 63 || value.contains(QChar(0)))
        fail("PostgreSQL 对象名称无效。");
    return quoteIdentifier(value,engine);
}
QString objectName(const CatalogNode& node) { return ident(node.schema) + '.' + ident(node.object); }

QString literal(QString value) {
    if (value.contains(QChar(0))) fail("PostgreSQL 元数据包含非法字符。");
    value.replace("\\","\\\\").replace("'","''");
    return "E'" + value + "'";
}

bool truth(const QVariant& value) { return QStringList{"1","true","t"}.contains(value.toString()); }

QueryResult read(Database& db, const QString& sql, const Cancellation& cancel,
                 const QVector<QVariant>& args = {}, int maxRows = 2) {
    if (cancel->load()) fail("操作已停止。");
    const QueryLimits limits{maxRows,8*1024*1024,1048576};
    const auto result = args.isEmpty() ? db.executeDefinition(sql,limits,cancel) : db.executeBound(sql,args,limits,cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("物化视图目录超过完整读取上限。");
    return result;
}

QString optionName(const QString& name) {
    const auto pieces = name.split('.');
    QStringList quoted;
    for (const auto& part : pieces) quoted << ident(part);
    return quoted.join('.');
}

QString privilege(const QJsonObject& entry) {
    static const QSet<QString> valid{"SELECT","INSERT","UPDATE","DELETE","TRUNCATE","REFERENCES","TRIGGER","MAINTAIN"};
    const auto name = entry.value("privilege").toString();
    if (!valid.contains(name)) fail("无法确认物化视图授权类型。");
    return name;
}
QString grantee(const QJsonObject& entry) {
    return entry.value("public").toBool() ? QString("PUBLIC") : ident(entry.value("role").toString());
}
QString grant(const QString& name, const QJsonObject& entry) {
    return "GRANT " + privilege(entry) + " ON TABLE " + name + " TO " + grantee(entry) +
        (entry.value("grantable").toBool() ? " WITH GRANT OPTION" : "");
}

QSet<QString> grants(const SourceDefinition& definition) {
    QSet<QString> keys;
    for (const auto& value : definition.creationContext.value("pgMatAcl").toArray())
        keys.insert(grant(objectName(definition.node),value.toObject()));
    return keys;
}

QStringList indexes(const SourceDefinition& definition) {
    QStringList statements;
    const auto entries = definition.creationContext.value("pgMatIndexes").toArray();
    for (const auto& entry : entries) {
        const auto index = entry.toObject();
        statements << index.value("definition").toString();
        statements << "ALTER INDEX " + ident(definition.node.schema) + '.' + ident(index.value("name").toString()) +
            " SET TABLESPACE " + ident(index.value("space").toString());
    }
    return statements;
}

QStringList attributes(const SourceDefinition& definition) {
    const auto name = objectName(definition.node);
    const auto context = definition.creationContext;
    QStringList clauses;
    if (context.contains("pgMatComment"))
        clauses << "COMMENT ON MATERIALIZED VIEW " + name + " IS " + literal(context.value("pgMatComment").toString());
    const auto columns = context.value("pgMatColumns").toArray();
    for (const auto& item : columns) {
        const auto column = item.toObject();
        const auto col = ident(column.value("name").toString());
        if (column.contains("comment"))
            clauses << "COMMENT ON COLUMN " + name + '.' + col + " IS " + literal(column.value("comment").toString());
    }
    const auto cluster = context.value("pgMatClusterIndex").toString();
    if (!cluster.isEmpty()) clauses << "ALTER MATERIALIZED VIEW " + name + " CLUSTER ON " + ident(cluster);
    return clauses;
}
}

SourceDefinition readPostgresMaterializedView(Database& db, const ConnectionProfile& profile,
                                              const CatalogNode& node, const Cancellation& cancel) {
    if (!usesUpstreamPostgres(profile.driver) || node.kind != "materializedView") fail("请选择 PostgreSQL 物化视图。");
    const auto identity = read(db, "SELECT pg_catalog.current_database(),n.nspname,c.relname,c.oid::text,"
        "pg_catalog.pg_get_viewdef(c.oid,false),pg_catalog.pg_get_userbyid(c.relowner),c.relispopulated,"
        "COALESCE(am.amname,''),COALESCE(s.spcname,''),pg_catalog.obj_description(c.oid,'pg_class'),"
        "EXISTS(SELECT 1 FROM pg_catalog.pg_depend d WHERE d.classid='pg_catalog.pg_class'::regclass "
        "AND d.objid=c.oid AND d.deptype IN ('e','x')) OR EXISTS(SELECT 1 FROM pg_catalog.pg_seclabel l "
        "WHERE l.classoid='pg_catalog.pg_class'::regclass AND l.objoid=c.oid) OR EXISTS("
        "SELECT 1 FROM pg_catalog.pg_statistic_ext e WHERE e.stxrelid=c.oid),c.relowner::text "
        "FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
        "JOIN pg_catalog.pg_database d ON d.datname=pg_catalog.current_database() "
        "LEFT JOIN pg_catalog.pg_am am ON am.oid=c.relam "
        "LEFT JOIN pg_catalog.pg_tablespace s ON s.oid=COALESCE(NULLIF(c.reltablespace,0),d.dattablespace) "
        "WHERE c.relkind='m' AND n.nspname=$1 AND c.relname=$2",cancel,{node.schema,node.object});
    const auto row = identity.rows.value(0);
    const auto expectedDatabase = node.database.isEmpty() ? profile.database : node.database;
    const auto id = row.value(3).toString();
    if (identity.rows.size() != 1 || id.toUInt() == 0 ||
        (!expectedDatabase.isEmpty() && row.value(0).toString() != expectedDatabase) ||
        row.value(1).toString() != node.schema || row.value(2).toString() != node.object ||
        (!node.key.isEmpty() && node.key != id))
        fail("物化视图身份已变化，请刷新目录后重新打开。");
    auto query = row.value(4).toString().trimmed();
    if (query.endsWith(';')) query.chop(1);
    if (query.trimmed().isEmpty()) fail("未能读取物化视图查询。");
    const auto owner = row.value(5).toString();
    const bool populated = truth(row.value(6));
    const auto method = row.value(7).toString();
    const auto tablespace = row.value(8).toString();
    bool protectedView = truth(row.value(10)) || isSystemCatalogNode(engine,node);
    const auto ownerId = row.value(11).toString();
    if (ownerId.toUInt() == 0 || owner.isEmpty() || tablespace.isEmpty())
        fail("未能读取物化视图所有者或表空间。");

    SourceDefinition result;
    result.exists = true;
    result.node = node;
    result.node.database = row.value(0).toString();
    result.node.key = id;
    auto& context = result.creationContext;
    context = {{"pgMatOid",id},{"pgMatOwner",owner},{"pgMatOwnerId",ownerId},
               {"pgMatPopulated",populated},{"pgMatTablespace",tablespace}};
    if (!row.value(9).isNull()) context["pgMatComment"] = row.value(9).toString();
    const auto columns = read(db,"SELECT a.attname,pg_catalog.col_description(a.attrelid,a.attnum),"
        "a.attstattarget>=0 OR a.attoptions IS NOT NULL OR a.attacl IS NOT NULL OR a.attstorage<>t.typstorage "
        "OR COALESCE(pg_catalog.to_jsonb(a)->>'attcompression','') NOT IN ('','\\000') "
        "FROM pg_catalog.pg_attribute a JOIN pg_catalog.pg_type t ON t.oid=a.atttypid "
        "WHERE a.attrelid=$1::oid AND a.attnum>0 AND NOT a.attisdropped ORDER BY a.attnum",cancel,{id},4096);
    QStringList names;
    QJsonArray columnSettings;
    for (const auto& column : columns.rows) {
        const auto name = column.value(0).toString();
        names << ident(name);
        QJsonObject settings{{"name",name}};
        if (!column.value(1).isNull()) settings["comment"] = column.value(1).toString();
        columnSettings << settings;
        protectedView |= truth(column.value(2));
    }
    if (names.isEmpty()) fail("物化视图没有完整的列定义。");
    context["pgMatColumns"] = columnSettings;

    QStringList options;
    const auto storage = read(db, "SELECT opt.option_name,opt.option_value FROM pg_catalog.pg_class c "
        "CROSS JOIN LATERAL pg_catalog.pg_options_to_table(c.reloptions) opt WHERE c.oid=$1::oid "
        "UNION ALL SELECT 'toast.'||opt.option_name,opt.option_value FROM pg_catalog.pg_class c "
        "JOIN pg_catalog.pg_class toast ON toast.oid=c.reltoastrelid "
        "CROSS JOIN LATERAL pg_catalog.pg_options_to_table(toast.reloptions) opt WHERE c.oid=$1::oid "
        "ORDER BY 1",cancel,{id},128);
    for (const auto& opt : storage.rows)
        options << optionName(opt.value(0).toString()) + " = " + literal(opt.value(1).toString());
    result.sql = "CREATE MATERIALIZED VIEW " + objectName(node) + " (" + names.join(", ") + ")" +
        (method.isEmpty() ? QString{} : " USING " + ident(method)) +
        (options.isEmpty() ? QString{} : " WITH (" + options.join(", ") + ")") +
        " TABLESPACE " + ident(tablespace) + " AS\n" + query + (populated ? "\nWITH DATA;" : "\nWITH NO DATA;");

    const auto indexRows = read(db,"SELECT i.relname,pg_catalog.pg_get_indexdef(i.oid),x.indisvalid,"
        "x.indisready,x.indisclustered,pg_catalog.obj_description(i.oid,'pg_class'),"
        "EXISTS(SELECT 1 FROM pg_catalog.pg_depend d WHERE d.classid='pg_catalog.pg_class'::regclass "
        "AND d.objid=i.oid AND d.deptype IN ('e','x')),sp.spcname "
        "FROM pg_catalog.pg_index x JOIN pg_catalog.pg_class i ON i.oid=x.indexrelid "
        "JOIN pg_catalog.pg_database db ON db.datname=pg_catalog.current_database() "
        "JOIN pg_catalog.pg_tablespace sp ON sp.oid=COALESCE(NULLIF(i.reltablespace,0),db.dattablespace) "
        "WHERE x.indrelid=$1::oid ORDER BY i.relname",cancel,{id},4096);
    QJsonArray indexEntries;
    for (const auto& index : indexRows.rows) {
        const auto name = index.value(0).toString();
        const auto definition = index.value(1).toString();
        const auto space = index.value(7).toString();
        if (definition.isEmpty() || name.isEmpty() || space.isEmpty()) fail("未能读取完整索引定义。");
        QJsonObject settings{{"name",name},{"definition",definition},{"space",space}};
        if (!index.value(5).isNull()) settings["comment"] = index.value(5).toString();
        indexEntries << settings;
        if (truth(index.value(4))) context["pgMatClusterIndex"] = name;
        protectedView |= !truth(index.value(2)) || !truth(index.value(3)) || truth(index.value(6));
    }
    context["pgMatIndexes"] = indexEntries;

    const auto acl = read(db,"SELECT a.grantee::text,CASE WHEN a.grantee=0 THEN '' ELSE pg_catalog.pg_get_userbyid(a.grantee) END,"
        "a.privilege_type,a.is_grantable,a.grantor::text FROM pg_catalog.pg_class c "
        "CROSS JOIN LATERAL pg_catalog.aclexplode(COALESCE(c.relacl,pg_catalog.acldefault('r',c.relowner))) a "
        "WHERE c.oid=$1::oid ORDER BY a.grantee,a.privilege_type,a.grantor",cancel,{id},4096);
    QJsonArray permissions;
    for (const auto& entry : acl.rows) {
        permissions << QJsonObject{{"role",entry.value(1).toString()},{"public",entry.value(0).toString()=="0"},
            {"privilege",entry.value(2).toString()},{"grantable",truth(entry.value(3))}};
        protectedView |= entry.value(4).toString() != ownerId;
    }
    context["pgMatAcl"] = permissions;
    if (protectedView) {
        context["readOnlyDefinition"] = true;
        context["readOnlyReason"] = "此物化视图含有扩展依赖、特殊列设置、索引状态或委派授权，只开放定义查看。";
    }
    return result;
}

QString postgresMaterializedViewScript(const SourceDefinition& definition) {
    auto statements = QStringList{definition.sql};
    const auto name = objectName(definition.node);
    statements << "ALTER MATERIALIZED VIEW " + name + " OWNER TO " + ident(definition.creationContext.value("pgMatOwner").toString());
    statements << indexes(definition) << attributes(definition);
    for (const auto& entry : definition.creationContext.value("pgMatIndexes").toArray()) {
        const auto index = entry.toObject();
        if (index.contains("comment"))
            statements << "COMMENT ON INDEX " + ident(definition.node.schema) + '.' + ident(index.value("name").toString()) +
                " IS " + literal(index.value("comment").toString());
    }
    for (const auto& entry : definition.creationContext.value("pgMatAcl").toArray())
        statements << grant(name,entry.toObject());
    for (auto& statement : statements) if (!statement.endsWith(';')) statement += ';';
    return statements.join("\n\n");
}

SourceDesignResult replacePostgresMaterializedView(Database& db, const ConnectionProfile& profile,
                                                   const SourceDefinition& before, const CatalogNode& node,
                                                   const QString& statement, const Cancellation& cancel) {
    SourceDesignResult result;
    result.definition = before;
    bool transaction = false, committing = false;
    try {
        if (!usesUpstreamPostgres(profile.driver) || profile.readOnly || profile.http.enabled || !before.exists ||
            node.kind != "materializedView" || node.schema != before.node.schema ||
            node.object != before.node.object || node.database != before.node.database)
            fail("物化视图编辑的目标已变化。");
        if (before.creationContext.value("readOnlyDefinition").toBool())
            fail(before.creationContext.value("readOnlyReason").toString());
        const auto oldId = before.creationContext.value("pgMatOid").toString();
        if (oldId.toUInt() == 0) fail("请重新读取物化视图定义后保存。");
        const auto name = objectName(node);
        const auto owner = before.creationContext.value("pgMatOwner").toString();
        const auto apply = [&](const QString& sql) { read(db,sql,cancel); };
        transaction = true;
        apply("BEGIN");
        apply("SET LOCAL lock_timeout = '5s'");
        // A no-op owner assignment acquires the same relation lock used for DDL.
        apply("ALTER MATERIALIZED VIEW " + name + " OWNER TO " + ident(owner));
        const auto fresh = readPostgresMaterializedView(db,profile,before.node,cancel);
        if (fresh.sql != before.sql || fresh.creationContext != before.creationContext)
            fail("物化视图定义、索引或权限已变化，请重新读取。");
        apply("SET LOCAL ROLE " + ident(owner));
        apply("DROP MATERIALIZED VIEW " + name + " RESTRICT");
        apply(statement);
        auto newNode = node;
        newNode.key.clear();
        const auto created = readPostgresMaterializedView(db,profile,newNode,cancel);
        const auto wanted = before.creationContext.value("pgMatAcl").toArray();
        const auto initial = created.creationContext.value("pgMatAcl").toArray();
        const auto desired = grants(before);
        for (const auto& entry : initial) {
            const auto permission = entry.toObject();
            if (!desired.contains(grant(name,permission)))
                apply("REVOKE " + privilege(permission) + " ON TABLE " + name + " FROM " + grantee(permission));
        }
        for (const auto& entry : wanted) apply(grant(name,entry.toObject()));
        for (const auto& ddl : indexes(before)) apply(ddl);
        for (const auto& ddl : attributes(before)) apply(ddl);
        for (const auto& entry : before.creationContext.value("pgMatIndexes").toArray()) {
            const auto index = entry.toObject();
            if (index.contains("comment"))
                apply("COMMENT ON INDEX " + ident(node.schema) + '.' + ident(index.value("name").toString()) +
                    " IS " + literal(index.value("comment").toString()));
        }
        const auto rebuilt = readPostgresMaterializedView(db,profile,newNode,cancel);
        if (rebuilt.creationContext.value("pgMatOwner").toString() != owner ||
            rebuilt.creationContext.value("pgMatIndexes") != before.creationContext.value("pgMatIndexes") ||
            grants(rebuilt) != desired)
            fail("无法确认索引、所有者或授权完整保留，本次变更已撤销。");
        committing = true;
        apply("COMMIT");
        transaction = false;
        result.definition = rebuilt;
        result.applied = true;
    } catch (const std::exception& error) {
        result.error = QString::fromUtf8(error.what());
        result.cancelled = cancel->load();
        if (transaction) {
            try {
                read(db,"ROLLBACK",cancellation());
                result.rolledBack = !committing;
            } catch (const std::exception&) {}
            result.partial = !result.rolledBack;
        }
    }
    return result;
}
}
