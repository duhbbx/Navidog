#include "quesail/postgres_materialized_view.hpp"
#include "postgres_catalog_names.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/sql.hpp"
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>
#include <algorithm>

namespace quesail {
namespace {
constexpr auto engine = DatabaseKind::PostgreSQL;
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QString ident(const QString& value, DatabaseKind driver = engine) {
    if (value.isEmpty() || value.toUtf8().size() > 63 || value.contains(QChar(0)))
        fail("PostgreSQL 对象名称无效。");
    return quoteIdentifier(value, driver == DatabaseKind::HighGo ? DatabaseKind::IvorySql : engine);
}
QString objectName(const CatalogNode& node, DatabaseKind driver = engine) {
    return ident(node.schema,driver) + '.' + ident(node.object,driver);
}
DatabaseKind identifierDriver(const SourceDefinition& definition) {
    return definition.creationContext.value("pgMatHighGoIdentifiers").toBool() ? DatabaseKind::HighGo : engine;
}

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

QString optionName(const QString& name, DatabaseKind driver) {
    const auto pieces = name.split('.');
    QStringList quoted;
    for (const auto& part : pieces) quoted << ident(part,driver);
    return quoted.join('.');
}

QString privilege(const QJsonObject& entry) {
    static const QSet<QString> valid{"SELECT","INSERT","UPDATE","DELETE","TRUNCATE","REFERENCES","TRIGGER","MAINTAIN"};
    const auto name = entry.value("privilege").toString();
    if (!valid.contains(name)) fail("无法确认物化视图授权类型。");
    return name;
}
QString grantee(const QJsonObject& entry, DatabaseKind driver = engine) {
    return entry.value("public").toBool() ? QString("PUBLIC") : ident(entry.value("role").toString(),driver);
}
QString grant(const QString& name, const QJsonObject& entry, DatabaseKind driver = engine) {
    return "GRANT " + privilege(entry) + " ON TABLE " + name + " TO " + grantee(entry,driver) +
        (entry.value("grantable").toBool() ? " WITH GRANT OPTION" : "");
}

QSet<QString> grants(const SourceDefinition& definition) {
    QSet<QString> keys;
    for (const auto& value : definition.creationContext.value("pgMatAcl").toArray())
        keys.insert(grant(objectName(definition.node,identifierDriver(definition)),
                          value.toObject(),identifierDriver(definition)));
    return keys;
}

QStringList indexes(const SourceDefinition& definition) {
    QStringList statements;
    const auto driver = identifierDriver(definition);
    const auto entries = definition.creationContext.value("pgMatIndexes").toArray();
    for (const auto& entry : entries) {
        const auto index = entry.toObject();
        statements << index.value("definition").toString();
        statements << "ALTER INDEX " + ident(definition.node.schema,driver) + '.' + ident(index.value("name").toString(),driver) +
            " SET TABLESPACE " + ident(index.value("space").toString(),driver);
    }
    return statements;
}

QStringList attributes(const SourceDefinition& definition) {
    const auto driver = identifierDriver(definition);
    const auto name = objectName(definition.node,driver);
    const auto context = definition.creationContext;
    QStringList clauses;
    if (context.contains("pgMatComment"))
        clauses << "COMMENT ON MATERIALIZED VIEW " + name + " IS " + literal(context.value("pgMatComment").toString());
    const auto columns = context.value("pgMatColumns").toArray();
    for (const auto& item : columns) {
        const auto column = item.toObject();
        const auto col = ident(column.value("name").toString(),driver);
        if (column.contains("comment"))
            clauses << "COMMENT ON COLUMN " + name + '.' + col + " IS " + literal(column.value("comment").toString());
    }
    const auto cluster = context.value("pgMatClusterIndex").toString();
    if (!cluster.isEmpty()) clauses << "ALTER MATERIALIZED VIEW " + name + " CLUSTER ON " + ident(cluster,driver);
    return clauses;
}

QString ysqlCloneIndex(QString definition,const CatalogNode& target,const QString& indexName) {
    auto bytes=definition.toUtf8();
    const auto parsed=sql::lex(std::string_view(bytes.constData(),bytes.size()),sql::Dialect::PostgreSQL);
    if (!parsed.diagnostics.empty()) fail("无法解析索引定义。");
    const auto& tokens=parsed.tokens;
    const auto token=[&](std::size_t i){return bytes.mid(tokens.at(i).begin,tokens.at(i).end-tokens.at(i).begin);};
    std::size_t index=1;
    if (tokens.size()>1 && token(index).toUpper()=="UNIQUE") ++index;
    if (tokens.size()<index+5 || token(0).toUpper()!="CREATE" || token(index).toUpper()!="INDEX")
        fail("无法确认物化视图的索引定义。");
    auto indexStart=++index;
    if (token(indexStart).toUpper()=="NONCONCURRENTLY" || token(indexStart).toUpper()=="CONCURRENTLY")
        ++indexStart;
    auto on=indexStart+1;
    if (on+2<tokens.size() && token(on)==".") on+=2;
    if (on+2>=tokens.size() || token(on).toUpper()!="ON") fail("索引定义未指定表。");
    auto relation=on+1;
    if (token(relation).toUpper()=="ONLY") ++relation;
    if (relation>=tokens.size()) fail("未找到索引所属视图。");
    auto end=relation;
    while (end+2<tokens.size() && token(end+1)==".") end+=2;
    bytes.replace(tokens[relation].begin,tokens[end].end-tokens[relation].begin,objectName(target).toUtf8());
    bytes.replace(tokens[indexStart].begin,tokens[on-1].end-tokens[indexStart].begin,ident(indexName).toUtf8());
    return QString::fromUtf8(bytes);
}

QString materializedId(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    const auto data=read(db,"SELECT c.oid::text FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n "
        "ON n.oid=c.relnamespace WHERE c.relkind='m' AND n.nspname=$1 AND c.relname=$2",
        cancel,{node.schema,node.object});
    if (data.rows.isEmpty()) return {};
    const auto id=data.rows.front().value(0).toString();
    if (data.rows.size()!=1 || !id.toUInt()) fail("无法唯一确认物化视图。");
    return id;
}

SourceDesignResult replaceYsqlMaterializedView(Database& db,const ConnectionProfile& profile,
                                              const SourceDefinition& before,const QString& statement,
                                              const Cancellation& cancel) {
    SourceDesignResult result;
    result.definition=before;
    const auto old=before.node;
    const auto owner=before.creationContext.value("pgMatOwner").toString();
    const auto suffix=QUuid::createUuid().toString(QUuid::Id128).left(14);
    auto staged=old,backup=old;
    staged.object=staged.name="quesail_yb_new_"+suffix;
    backup.object=backup.name="quesail_yb_old_"+suffix;
    staged.key.clear();
    backup.key.clear();
    const auto rename=[&](const CatalogNode& from,const CatalogNode& to,const Cancellation& token) {
        read(db,"ALTER MATERIALIZED VIEW "+objectName(from)+" RENAME TO "+ident(to.object),token);
    };
    QString newId;
    QVector<QPair<QString,QString>> indexNames;
    try {
        if (before.creationContext.value("readOnlyDefinition").toBool() || isSystemCatalogNode(profile.driver,old))
            fail("当前物化视图的列、角色或放置设置需要专用 SQL 管理。");
        const auto checkFresh=[&] {
            const auto fresh=readPostgresMaterializedView(db,profile,old,cancel);
            if (fresh.sql!=before.sql || fresh.creationContext!=before.creationContext)
                fail("YSQL 物化视图定义或权限已变化，请重新读取。");
            const auto dependencies=read(db,"SELECT 1 FROM pg_catalog.pg_depend d "
                "LEFT JOIN pg_catalog.pg_rewrite r ON d.classid='pg_catalog.pg_rewrite'::regclass AND r.oid=d.objid "
                "WHERE d.refclassid='pg_catalog.pg_class'::regclass AND d.refobjid=$1::oid "
                "AND d.deptype='n' AND (r.ev_class IS NULL OR r.ev_class<>$1::oid) LIMIT 1",cancel,{old.key},1);
            if (!dependencies.rows.isEmpty()) fail("有对象依赖这张物化视图，无法直接替换。");
        };
        checkFresh();
        const auto path=read(db,"SELECT COALESCE(pg_catalog.string_agg(pg_catalog.quote_ident(s),',' ORDER BY ord),'') "
            "FROM pg_catalog.unnest(pg_catalog.current_schemas(false)) WITH ORDINALITY AS p(s,ord)",cancel)
            .rows.value(0).value(0).toString();
        read(db,"SET ROLE "+ident(owner),cancel);
        read(db,"SELECT pg_catalog.set_config('search_path',$1,false)",cancel,{path});
        read(db,rewriteSourceTarget(statement,profile,staged),cancel);
        newId=materializedId(db,staged,cancel);
        if (newId.isEmpty()) fail("未能确认新物化视图。");
        const auto created=readPostgresMaterializedView(db,profile,staged,cancel);
        const auto desired=before.creationContext.value("pgMatAcl").toArray();
        auto stagedBefore=before;
        stagedBefore.node=staged;
        const auto stageGrants=grants(stagedBefore);
        const auto qualified=objectName(staged);
        for (const auto& entry:created.creationContext.value("pgMatAcl").toArray()) {
            const auto permission=entry.toObject();
            if (!stageGrants.contains(grant(qualified,permission)))
                read(db,"REVOKE "+privilege(permission)+" ON TABLE "+qualified+" FROM "+grantee(permission),cancel);
        }
        for (const auto& entry:desired) read(db,grant(qualified,entry.toObject()),cancel);
        for (const auto& ddl:attributes(stagedBefore)) read(db,ddl,cancel);
        for (const auto& item:before.creationContext.value("pgMatIndexes").toArray()) {
            const auto index=item.toObject();
            const auto temporary="quesail_yb_ix_"+suffix+'_'+QString::number(indexNames.size()+1);
            read(db,ysqlCloneIndex(index.value("definition").toString(),staged,temporary),cancel);
            const auto indexPath=ident(staged.schema)+'.'+ident(temporary);
            auto info=read(db,"SELECT s.spcname FROM pg_class c JOIN pg_namespace n ON n.oid=c.relnamespace "
                "JOIN pg_database d ON d.datname=current_database() "
                "JOIN pg_tablespace s ON s.oid=COALESCE(NULLIF(c.reltablespace,0),d.dattablespace) "
                "WHERE n.nspname=$1 AND c.relname=$2",cancel,{old.schema,temporary},1);
            if (info.rows.size()!=1) fail("未能读取新索引的表空间。");
            if (info.rows.front().value(0).toString()!=index.value("space").toString())
                read(db,"ALTER INDEX "+indexPath+" SET TABLESPACE "+ident(index.value("space").toString()),cancel);
            if (index.contains("comment"))
                read(db,"COMMENT ON INDEX "+indexPath+" IS "+literal(index.value("comment").toString()),cancel);
            indexNames << qMakePair(temporary,index.value("name").toString());
        }
        const auto verified=readPostgresMaterializedView(db,profile,staged,cancel);
        if (verified.node.key!=newId || grants(verified)!=stageGrants || verified.creationContext.value("pgMatOwner").toString()!=owner)
            fail("新物化视图的所有者或授权无法确认。");
        checkFresh();
        if (!materializedId(db,backup,cancel).isEmpty()) fail("恢复对象名称已存在。");
        rename(old,backup,cancel);
        rename(staged,old,cancel);
        auto current=old;
        current.key=newId;
        result.definition=readPostgresMaterializedView(db,profile,current,cancel);
        result.applied=true;
        try {
            if (materializedId(db,backup,cancel)!=old.key) fail("旧视图身份变化。");
            read(db,"DROP MATERIALIZED VIEW "+objectName(backup)+" RESTRICT",cancel);
            for (const auto& [temporary,index]:indexNames)
                read(db,"ALTER INDEX "+ident(old.schema)+'.'+ident(temporary)+" RENAME TO "+ident(index),cancel);
            result.definition=readPostgresMaterializedView(db,profile,current,cancel);
        } catch (const std::exception& error) {
            result.warning="物化视图已切换，请核对旧视图或临时索引。\n"+QString::fromUtf8(error.what());
        }
    } catch (const std::exception& error) {
        result.cancelled=cancel->load();
        result.error=QString::fromUtf8(error.what());
        const auto recovery=cancellation();
        try {
            const auto visible=materializedId(db,old,recovery);
            if (materializedId(db,backup,recovery)==old.key) {
                if (!newId.isEmpty() && visible==newId) rename(old,staged,recovery);
                if (materializedId(db,old,recovery).isEmpty()) {
                    rename(backup,old,recovery);
                    result.restored=true;
                }
            }
            const auto pending=materializedId(db,staged,recovery);
            if (materializedId(db,old,recovery)!=old.key || (newId.isEmpty() && !pending.isEmpty()))
                fail("有待核对的物化视图。");
            if (!newId.isEmpty() && pending==newId)
                read(db,"DROP MATERIALIZED VIEW "+objectName(staged)+" RESTRICT",recovery);
        } catch (const std::exception&) {
            result.partial=true;
            result.warning="请核对恢复对象 "+objectName(backup)+" 和 "+objectName(staged)+"。";
        }
    }
    return result;
}
}

SourceDefinition readPostgresMaterializedView(Database& db, const ConnectionProfile& profile,
                                              const CatalogNode& node, const Cancellation& cancel) {
    const bool yugabyte=profile.driver==DatabaseKind::YugabyteDb;
    const bool generic=isGenericJdbc(profile.driver) && genericJdbcViewDialect(node)==DatabaseKind::PostgreSQL;
    const bool jdbc=usesRenamedPostgresCatalog(profile.driver) || generic;
    const bool cloudberry=profile.driver==DatabaseKind::Cloudberry;
    const bool highGo=profile.driver==DatabaseKind::HighGo;
    if ((!usesPostgresCatalogDdl(profile.driver) && !yugabyte && !jdbc) || node.kind != "materializedView")
        fail("请选择 PostgreSQL 兼容的物化视图。");
    const PostgresCatalogNames catalog(profile.driver);
    const auto inspect = [&](QString sql,const Cancellation& token,const QVector<QVariant>& args={},int limit=2) {
        if (!jdbc) return read(db,sql,token,args,limit);
        static const QRegularExpression markers(R"(\$([1-9][0-9]*))");
        auto matched=markers.globalMatch(sql);
        QVector<QVariant> bindings;
        while (matched.hasNext()) {
            const int index=matched.next().captured(1).toInt()-1;
            if (index<0 || index>=args.size()) fail("无法绑定物化视图目录参数。");
            bindings<<args[index];
        }
        sql.replace(markers,"?");
        return read(db,catalog.qualifyCatalogSql(sql),token,bindings,limit);
    };
    const bool statistics = !highGo || truth(inspect(
        "SELECT pg_catalog.to_regclass('pg_catalog.pg_statistic_ext') IS NOT NULL",cancel).rows.value(0).value(0));
    const auto identity = inspect( "SELECT pg_catalog.current_database(),n.nspname,c.relname,c.oid::text,"
        "pg_catalog.pg_get_viewdef(c.oid,false),pg_catalog.pg_get_userbyid(c.relowner),c.relispopulated,"
        "COALESCE(am.amname,''),COALESCE(s.spcname,''),pg_catalog.obj_description(c.oid,'pg_class'),"
        "EXISTS(SELECT 1 FROM pg_catalog.pg_depend d WHERE d.classid='pg_catalog.pg_class'::regclass "
        "AND d.objid=c.oid AND d.deptype IN ('e','x')) OR EXISTS(SELECT 1 FROM pg_catalog.pg_seclabel l "
        "WHERE l.classoid='pg_catalog.pg_class'::regclass AND l.objoid=c.oid)" +
        QString(statistics ? " OR EXISTS(SELECT 1 FROM pg_catalog.pg_statistic_ext e WHERE e.stxrelid=c.oid)" : "") +
        ",c.relowner::text " + QString(cloudberry ? ",pg_catalog.pg_get_table_distributedby(c.oid),"
            "COALESCE((pg_catalog.to_jsonb(c)->>'relisivm')::bool,false),"
            "COALESCE((pg_catalog.to_jsonb(c)->>'relisdynamic')::bool,false),c.relpersistence::text " : "") +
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
    bool protectedView = truth(row.value(10)) || isSystemCatalogNode(profile.driver,node);
    const auto ownerId = row.value(11).toString();
    if (ownerId.toUInt() == 0 || owner.isEmpty() || tablespace.isEmpty())
        fail("未能读取物化视图所有者或表空间。");
    if (cloudberry && truth(row.value(14)))
        fail("动态表通过 Cloudberry 的 DYNAMIC TABLE 语句维护。");

    SourceDefinition result;
    result.exists = true;
    result.node = node;
    result.node.database = row.value(0).toString();
    result.node.key = id;
    auto& context = result.creationContext;
    context = {{"pgMatOid",id},{"pgMatOwner",owner},{"pgMatOwnerId",ownerId},
               {"pgMatPopulated",populated},{"pgMatTablespace",tablespace}};
    if (highGo) context["pgMatHighGoIdentifiers"] = true;
    if (!row.value(9).isNull()) context["pgMatComment"] = row.value(9).toString();
    const auto columns = inspect("SELECT a.attname,pg_catalog.col_description(a.attrelid,a.attnum),"
        "a.attstattarget>=0 OR a.attoptions IS NOT NULL OR a.attacl IS NOT NULL OR a.attstorage<>t.typstorage "
        "OR COALESCE(pg_catalog.to_jsonb(a)->>'attcompression','') NOT IN ('','\\000') "
        "FROM pg_catalog.pg_attribute a JOIN pg_catalog.pg_type t ON t.oid=a.atttypid "
        "WHERE a.attrelid=$1::oid AND a.attnum>0 AND NOT a.attisdropped ORDER BY a.attnum",cancel,{id},4096);
    QStringList names;
    QJsonArray columnSettings;
    for (const auto& column : columns.rows) {
        const auto name = column.value(0).toString();
        names << ident(name,profile.driver);
        QJsonObject settings{{"name",name}};
        if (!column.value(1).isNull()) settings["comment"] = column.value(1).toString();
        columnSettings << settings;
        protectedView |= truth(column.value(2));
    }
    if (names.isEmpty()) fail("物化视图没有完整的列定义。");
    context["pgMatColumns"] = columnSettings;

    QStringList options;
    const auto storage = inspect( "SELECT opt.option_name,opt.option_value FROM pg_catalog.pg_class c "
        "CROSS JOIN LATERAL pg_catalog.pg_options_to_table(c.reloptions) opt WHERE c.oid=$1::oid "
        "UNION ALL SELECT 'toast.'||opt.option_name,opt.option_value FROM pg_catalog.pg_class c "
        "JOIN pg_catalog.pg_class toast ON toast.oid=c.reltoastrelid "
        "CROSS JOIN LATERAL pg_catalog.pg_options_to_table(toast.reloptions) opt WHERE c.oid=$1::oid "
        "ORDER BY 1",cancel,{id},128);
    for (const auto& opt : storage.rows)
        options << optionName(opt.value(0).toString(),profile.driver) + " = " + literal(opt.value(1).toString());
    QString refreshClause, advancedReason;
    if (profile.driver==DatabaseKind::PolarDbPostgres) {
        const auto ivm=inspect("SELECT EXISTS(SELECT 1 FROM pg_catalog.pg_extension WHERE extname='polar_ivm'),"
            "pg_catalog.to_regclass('polar_matview_monitor.dimv_stat_refresh') IS NOT NULL",cancel).rows.value(0);
        if (truth(ivm.value(0))) {
            if (truth(ivm.value(1))) {
                try {
                    const auto stats=inspect("SELECT valid FROM polar_matview_monitor.dimv_stat_refresh "
                        "WHERE dimv_oid=$1::oid",cancel,{id});
                    if (!stats.rows.isEmpty()) {
                        context["polarRefreshMode"]="incremental";
                        context["polarIncrementalValid"]=truth(stats.rows.front().value(0));
                        refreshClause=" REFRESH FAST ON DEMAND";
                    }
                } catch (const std::exception&) {
                    if (cancel->load()) throw;
                }
            }
            // The monitoring view lists initialized DIMVs. An absent row does not
            // establish that this relation is safe to replace with ordinary PG DDL.
            protectedView=true;
            advancedReason="此库启用了 polar_ivm。定义可查看，替换请通过 PolarDB 原生工具保留刷新方式、日志和调度。";
        }
    }
    auto spaceClause=" TABLESPACE "+ident(tablespace,profile.driver);
    if (yugabyte) {
        const auto layout=inspect("SELECT is_colocated,pg_catalog.yb_is_database_colocated(false) "
            "FROM pg_catalog.yb_table_properties($1::oid)",cancel,{id});
        if (layout.rows.size()!=1) fail("未能确认 YSQL 物化视图的放置方式。");
        const bool colocated=truth(layout.rows.front().value(0));
        const bool databaseColocated=truth(layout.rows.front().value(1));
        // A colocated relation may share a tablegroup and require a distinct colocation ID.
        protectedView|=colocated;
        if (databaseColocated && std::none_of(storage.rows.cbegin(),storage.rows.cend(),[](const auto& opt) {
                return opt.value(0).toString().compare("colocation",Qt::CaseInsensitive)==0;
            })) options << (colocated ? "COLOCATION = true" : "COLOCATION = false");
        if (colocated && tablespace=="pg_default") spaceClause.clear();
    }
    QString materializedPrefix="CREATE MATERIALIZED VIEW ";
    QString distribution;
    if (cloudberry) {
        const auto placement=row.value(12).toString();
        const bool incremental=truth(row.value(13));
        const bool unlogged=row.value(15).toString()=="u";
        context["cloudberryDistribution"]=placement;
        context["cloudberryIncremental"]=incremental;
        context["cloudberryUnlogged"]=unlogged;
        materializedPrefix=QString("CREATE ")+(unlogged ? "UNLOGGED " : "")+
            (incremental ? "INCREMENTAL " : "")+"MATERIALIZED VIEW ";
        if (!placement.isEmpty()) distribution="\n"+placement;
    }
    result.sql = materializedPrefix + objectName(node,profile.driver) + " (" + names.join(", ") + ")" +
        (method.isEmpty() || yugabyte ? QString{} : " USING " + ident(method,profile.driver)) +
        (options.isEmpty() ? QString{} : " WITH (" + options.join(", ") + ")") +
        spaceClause+refreshClause+" AS\n"+query+(populated ? "\nWITH DATA" : "\nWITH NO DATA")+distribution+';';

    const auto indexRows = inspect("SELECT i.relname,pg_catalog.pg_get_indexdef(i.oid),x.indisvalid,"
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
    if (yugabyte) protectedView|=context.contains("pgMatClusterIndex");

    const auto acl = inspect("SELECT a.grantee::text,CASE WHEN a.grantee=0 THEN '' ELSE pg_catalog.pg_get_userbyid(a.grantee) END,"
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
        context["readOnlyReason"] = advancedReason.isEmpty() ?
            QString("此物化视图含有扩展依赖、特殊列设置、索引状态或委派授权，只开放定义查看。") : advancedReason;
    }
    return result;
}

QString postgresMaterializedViewScript(const SourceDefinition& definition) {
    auto statements = QStringList{definition.sql};
    const auto driver = identifierDriver(definition);
    const auto name = objectName(definition.node,driver);
    statements << "ALTER MATERIALIZED VIEW " + name + " OWNER TO " + ident(definition.creationContext.value("pgMatOwner").toString(),driver);
    statements << indexes(definition) << attributes(definition);
    for (const auto& entry : definition.creationContext.value("pgMatIndexes").toArray()) {
        const auto index = entry.toObject();
        if (index.contains("comment"))
            statements << "COMMENT ON INDEX " + ident(definition.node.schema,driver) + '.' + ident(index.value("name").toString(),driver) +
                " IS " + literal(index.value("comment").toString());
    }
    for (const auto& entry : definition.creationContext.value("pgMatAcl").toArray())
        statements << grant(name,entry.toObject(),driver);
    for (auto& statement : statements) if (!statement.endsWith(';')) statement += ';';
    return statements.join("\n\n");
}

SourceDesignResult replacePostgresMaterializedView(Database& db, const ConnectionProfile& profile,
                                                   const SourceDefinition& before, const CatalogNode& node,
                                                   const QString& statement, const Cancellation& cancel) {
    if (profile.driver==DatabaseKind::YugabyteDb)
        return replaceYsqlMaterializedView(db,profile,before,statement,cancel);
    SourceDesignResult result;
    result.definition = before;
    bool transaction = false, committing = false;
    try {
        const bool generic=isGenericJdbc(profile.driver) && genericJdbcViewDialect(node)==DatabaseKind::PostgreSQL;
        if ((!usesPostgresCatalogDdl(profile.driver) && !usesRenamedPostgresCatalog(profile.driver) && !generic) ||
            profile.readOnly || profile.http.enabled || !before.exists ||
            node.kind != "materializedView" || node.schema != before.node.schema ||
            node.object != before.node.object || node.database != before.node.database)
            fail("物化视图编辑的目标已变化。");
        if (before.creationContext.value("readOnlyDefinition").toBool())
            fail(before.creationContext.value("readOnlyReason").toString());
        const auto oldId = before.creationContext.value("pgMatOid").toString();
        if (oldId.toUInt() == 0) fail("请重新读取物化视图定义后保存。");
        const auto driver = profile.driver;
        const auto name = objectName(node,driver);
        const auto owner = before.creationContext.value("pgMatOwner").toString();
        const auto apply = [&](const QString& sql) { read(db,sql,cancel); };
        transaction = true;
        apply("BEGIN");
        apply("SET LOCAL lock_timeout = '5s'");
        if (generic) apply("SET LOCAL search_path = pg_catalog");
        if (profile.driver==DatabaseKind::IvorySql)
            apply("SET LOCAL ivorysql.identifier_case_switch = normal");
        // A no-op owner assignment acquires the same relation lock used for DDL.
        apply("ALTER MATERIALIZED VIEW " + name + " OWNER TO " + ident(owner,driver));
        const auto fresh = readPostgresMaterializedView(db,profile,before.node,cancel);
        if (fresh.sql != before.sql || fresh.creationContext != before.creationContext)
            fail("物化视图定义、索引或权限已变化，请重新读取。");
        apply("SET LOCAL ROLE " + ident(owner,driver));
        apply("DROP MATERIALIZED VIEW " + name + " RESTRICT");
        if (generic) apply("SET LOCAL search_path = " + ident(node.schema) + ", pg_catalog");
        apply(statement);
        if (generic) apply("SET LOCAL search_path = pg_catalog");
        auto newNode = node;
        newNode.key.clear();
        const auto created = readPostgresMaterializedView(db,profile,newNode,cancel);
        const auto wanted = before.creationContext.value("pgMatAcl").toArray();
        const auto initial = created.creationContext.value("pgMatAcl").toArray();
        const auto desired = grants(before);
        for (const auto& entry : initial) {
            const auto permission = entry.toObject();
            if (!desired.contains(grant(name,permission,driver)))
                apply("REVOKE " + privilege(permission) + " ON TABLE " + name + " FROM " + grantee(permission,driver));
        }
        for (const auto& entry : wanted) apply(grant(name,entry.toObject(),driver));
        for (const auto& ddl : indexes(before)) apply(ddl);
        for (const auto& ddl : attributes(before)) apply(ddl);
        for (const auto& entry : before.creationContext.value("pgMatIndexes").toArray()) {
            const auto index = entry.toObject();
            if (index.contains("comment"))
                apply("COMMENT ON INDEX " + ident(node.schema,driver) + '.' + ident(index.value("name").toString(),driver) +
                    " IS " + literal(index.value("comment").toString()));
        }
        const auto rebuilt = readPostgresMaterializedView(db,profile,newNode,cancel);
        if (profile.driver==DatabaseKind::Cloudberry &&
            (rebuilt.creationContext["cloudberryDistribution"]!=before.creationContext["cloudberryDistribution"] ||
             rebuilt.creationContext["cloudberryIncremental"]!=before.creationContext["cloudberryIncremental"] ||
             rebuilt.creationContext["cloudberryUnlogged"]!=before.creationContext["cloudberryUnlogged"]))
            fail("请保留 Cloudberry 物化视图的刷新模式、分布策略和日志选项。");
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
