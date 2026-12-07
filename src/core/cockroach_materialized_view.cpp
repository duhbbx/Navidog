#include "quesail/cockroach_materialized_view.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/sql.hpp"
#include "quesail/view_design.hpp"
#include <QJsonArray>
#include <QSet>
#include <QUuid>
#include <algorithm>

namespace quesail {
namespace {
constexpr auto engine=DatabaseKind::CockroachDb;
[[noreturn]] void fail(const QString& error) { throw std::runtime_error(error.toStdString()); }

QString ident(const QString& name) {
    if (name.isEmpty() || name.contains(QChar(0))) fail("对象名称无效。");
    return quoteIdentifier(name,engine);
}
QString name(const CatalogNode& node) { return ident(node.schema)+'.'+ident(node.object); }
QString literal(QString value) {
    value.replace("\\","\\\\");
    value.replace("'","''");
    return "E'"+value+"'";
}
QueryResult read(Database& db,const QString& sql,const Cancellation& cancel,
                 const QVector<QVariant>& values={},int maxRows=256) {
    if (cancel->load()) fail("操作已停止。");
    const QueryLimits limits{maxRows,12*1024*1024,4*1024*1024};
    const auto result=values.isEmpty() ? db.execute(sql,limits,cancel) : db.executeBound(sql,values,limits,cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("物化视图目录超过完整读取上限。");
    return result;
}
QString oid(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    const auto result=read(db,"SELECT c.oid::text FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n "
        "ON n.oid=c.relnamespace WHERE c.relkind='m' AND n.nspname=$1 AND c.relname=$2",
        cancel,{node.schema,node.object},2);
    if (result.rows.isEmpty()) return {};
    const auto id=result.rows.front().value(0).toString();
    if (result.rows.size()!=1 || !id.toUInt()) fail("无法确认 CockroachDB 物化视图身份。");
    return id;
}
QStringList statements(const QString& script) {
    const auto bytes=script.toUtf8();
    const std::string_view text(bytes.constData(),bytes.size());
    QStringList result;
    for (const auto& part:sql::splitStatements(text,sql::Dialect::PostgreSQL))
        result << QString::fromUtf8(bytes.mid(part.begin,part.end-part.begin)).trimmed();
    return result;
}
QString indexOn(const QString& definition,const CatalogNode& target) {
    const auto bytes=definition.toUtf8();
    const auto result=sql::lex(std::string_view(bytes.constData(),bytes.size()),sql::Dialect::PostgreSQL);
    if (!result.diagnostics.empty()) fail("无法迁移物化视图索引定义。");
    const auto& tokens=result.tokens;
    const auto text=[&](size_t i){return bytes.mid(tokens.at(i).begin,tokens.at(i).end-tokens.at(i).begin);};
    for (size_t i=1;i+1<tokens.size();++i) {
        if (text(i).toUpper()!="ON") continue;
        auto last=i+1;
        while (last+2<tokens.size() && text(last+1)==".") last+=2;
        const auto start=tokens.at(i+1).begin;
        return QString::fromUtf8(bytes.left(start))+name(target)+QString::fromUtf8(bytes.mid(tokens.at(last).end));
    }
    fail("未找到物化视图的索引目标。");
}
QSet<QString> grants(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    const auto result=read(db,"SELECT grantee,privilege_type,is_grantable FROM [SHOW GRANTS ON TABLE "+
        name(node)+"] ORDER BY 1,2,3",cancel);
    QSet<QString> out;
    const QSet<QString> known{"ALL","SELECT","INSERT","UPDATE","DELETE","DROP","GRANT","ZONECONFIG","REFERENCES","TRIGGER","TRUNCATE"};
    for (const auto& row:result.rows) {
        const auto role=row.value(0).toString(), privilege=row.value(1).toString();
        if (!known.contains(privilege)) fail("物化视图包含无法自动迁移的权限。");
        out.insert(privilege+" TO "+(role=="public"?QString("PUBLIC"):ident(role))+
            (row.value(2).toBool()?" WITH GRANT OPTION":""));
    }
    return out;
}
QString rename(const CatalogNode& from,const CatalogNode& to) {
    return "ALTER MATERIALIZED VIEW "+name(from)+" RENAME TO "+ident(to.object);
}
}

SourceDefinition readCockroachMaterializedView(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                                                const Cancellation& cancel) {
    const auto result=read(db,"SELECT current_database(),c.oid::text,pg_get_userbyid(c.relowner),"
        "obj_description(c.oid,'pg_class') FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n "
        "ON n.oid=c.relnamespace WHERE n.nspname=$1 AND c.relname=$2 AND c.relkind='m'",
        cancel,{node.schema,node.object},2);
    const auto row=result.rows.value(0);
    const auto database=node.database.isEmpty()?profile.database:node.database;
    const auto id=row.value(1).toString();
    if (result.rows.size()!=1 || row.value(0).toString()!=database || !id.toUInt() ||
        (!node.key.isEmpty() && id!=node.key)) fail("物化视图身份已变化，请刷新目录。");
    const auto ddl=read(db,"SELECT create_statement FROM [SHOW CREATE "+name(node)+"]",cancel,{},2);
    const auto definitions=statements(ddl.rows.value(0).value(0).toString());
    if (ddl.rows.size()!=1 || definitions.isEmpty() ||
        !definitions.front().startsWith("CREATE MATERIALIZED VIEW ",Qt::CaseInsensitive))
        fail("未读取到完整的物化视图定义。");
    SourceDefinition source;
    source.node=node;
    source.node.database=database;
    source.node.key=id;
    source.exists=true;
    source.sql=rewriteSourceTarget(definitions.front(),profile,source.node);
    if (!source.sql.endsWith(';')) source.sql+=';';
    auto& context=source.creationContext;
    context={{"owner",row.value(2).toString()},{"cockroachMaterialized",true}};
    if (!row.value(3).isNull()) context["comment"]=row.value(3).toString();
    const auto indexes=read(db,"SELECT pg_get_indexdef(i.indexrelid) FROM pg_catalog.pg_index i "
        "JOIN pg_catalog.pg_class c ON c.oid=i.indrelid WHERE i.indrelid=$1::oid AND NOT i.indisprimary "
        "AND i.indisvalid ORDER BY i.indexrelid",cancel,{id});
    QJsonArray indexDefinitions;
    for (const auto& row:indexes.rows) indexDefinitions << row.value(0).toString();
    context["indexes"]=indexDefinitions;
    const auto description=read(db,"SELECT a.attname,col_description(a.attrelid,a.attnum) FROM pg_catalog.pg_attribute a "
        "WHERE a.attrelid=$1::oid AND a.attnum>0 AND NOT a.attisdropped ORDER BY a.attnum",cancel,{id},2048);
    QJsonArray columns;
    for (const auto& row:description.rows)
        columns << QJsonObject{{"name",row.value(0).toString()},{"comment",row.value(1).isNull() ?
            QJsonValue(QJsonValue::Null) : QJsonValue(row.value(1).toString())}};
    context["columns"]=columns;
    return source;
}

SourceDesignResult replaceCockroachMaterializedView(Database& db,const ConnectionProfile& profile,
                                                    const SourceDefinition& before,const QString& statement,
                                                    const Cancellation& cancel) {
    SourceDesignResult result;
    result.definition=before;
    const auto original=before.node;
    const auto suffix=QUuid::createUuid().toString(QUuid::Id128).left(16);
    auto staged=original, backup=original;
    staged.key.clear();
    backup.key.clear();
    staged.name=staged.object="quesail_mv_new_"+suffix;
    backup.name=backup.object="quesail_mv_old_"+suffix;
    QString stagedId;
    try {
        if (profile.readOnly || profile.http.enabled || isSystemCatalogNode(engine,original))
            fail("请选择可写的 CockroachDB 用户物化视图。");
        const auto current=readCockroachMaterializedView(db,profile,original,cancel);
        if (current.sql!=before.sql || current.creationContext!=before.creationContext)
            fail("定义已变化，请重新读取。");
        const auto owner=current.creationContext.value("owner").toString();
        if (owner.isEmpty()) fail("未能读取物化视图所有者。");
        const auto acl=grants(db,original,cancel);
        if (!read(db,"SELECT 1 FROM crdb_internal.forward_dependencies WHERE descriptor_id=$1::INT8 LIMIT 1",
                  cancel,{original.key},1).rows.isEmpty())
            fail("有对象依赖此物化视图。请先处理依赖，再修改查询。");
        read(db,rewriteSourceTarget(statement,profile,staged),cancel);
        stagedId=oid(db,staged,cancel);
        if (stagedId.isEmpty()) fail("未能确认新物化视图。");
        for (const auto& entry:current.creationContext.value("indexes").toArray())
            read(db,indexOn(entry.toString(),staged),cancel);
        const auto comment=current.creationContext.value("comment");
        if (comment.isString()) read(db,"COMMENT ON TABLE "+name(staged)+" IS "+literal(comment.toString()),cancel);
        for (const auto& entry:current.creationContext.value("columns").toArray()) {
            const auto column=entry.toObject();
            if (column.value("comment").isString())
                read(db,"COMMENT ON COLUMN "+name(staged)+'.'+ident(column.value("name").toString())+
                     " IS "+literal(column.value("comment").toString()),cancel);
        }
        const auto defaults=grants(db,staged,cancel);
        if (!(defaults-acl).isEmpty()) fail("当前默认授予的权限与原视图不同，请先使用原生权限管理。");
        for (auto grant:acl-defaults) {
            grant.insert(grant.indexOf(" TO ")," ON TABLE "+name(staged));
            read(db,"GRANT "+grant,cancel);
        }
        const auto fresh=readCockroachMaterializedView(db,profile,original,cancel);
        if (fresh.sql!=current.sql || fresh.creationContext!=current.creationContext ||
            grants(db,original,cancel)!=acl) fail("物化视图在准备期间变化，已停止替换。");
        if (oid(db,staged,cancel)!=stagedId || !oid(db,backup,cancel).isEmpty())
            fail("临时物化视图已变化，已停止替换。");
        read(db,rename(original,backup),cancel);
        read(db,rename(staged,original),cancel);
        auto replacement=original;
        replacement.key=stagedId;
        result.definition=readCockroachMaterializedView(db,profile,replacement,cancel);
        if (result.definition.creationContext.value("owner").toString()!=owner)
            read(db,"ALTER MATERIALIZED VIEW "+name(original)+" OWNER TO "+ident(owner),cancel);
        result.applied=true;
        try {
            if (oid(db,backup,cancel)!=original.key) fail("旧视图标识变化。");
            read(db,"DROP MATERIALIZED VIEW "+name(backup)+" RESTRICT",cancel);
        } catch (const std::exception&) {
            result.warning="视图已替换。原视图保留在 "+name(backup)+"，可通过目录核对后处理。";
        }
        try { result.definition=readCockroachMaterializedView(db,profile,replacement,cancel); }
        catch (const std::exception& error) { result.refreshError=QString::fromUtf8(error.what()); }
    } catch (const std::exception& error) {
        result.cancelled=cancel->load();
        result.error=QString::fromUtf8(error.what());
        const auto recovery=cancellation();
        try {
            const auto live=oid(db,original,recovery);
            const auto retired=oid(db,backup,recovery);
            if (retired==original.key && live==stagedId && !stagedId.isEmpty())
                read(db,rename(original,staged),recovery);
            if (retired==original.key && oid(db,original,recovery).isEmpty()) {
                read(db,rename(backup,original),recovery);
                result.restored=true;
            }
            const auto pending=oid(db,staged,recovery);
            if (oid(db,original,recovery)==original.key && !stagedId.isEmpty() && pending==stagedId)
                read(db,"DROP MATERIALIZED VIEW "+name(staged)+" RESTRICT",recovery);
            if (oid(db,original,recovery)!=original.key || (!pending.isEmpty() && stagedId.isEmpty()))
                fail("有待核对的物化视图。");
        } catch (const std::exception&) {
            result.partial=true;
            result.warning="请核对原视图及恢复对象 "+name(backup)+"、"+name(staged)+"。";
        }
    }
    return result;
}
}
