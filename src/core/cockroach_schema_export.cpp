#include "navidog/cockroach_schema_export.hpp"
#include "navidog/database_tools.hpp"
#include "navidog/result_export.hpp"
#include "navidog/sql.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QScopeGuard>
#include <QSet>
#include <QTemporaryFile>
#include <QFileInfo>
#include <QVersionNumber>
#include <algorithm>

namespace navidog {
namespace {
constexpr auto engine=DatabaseKind::CockroachDb;
constexpr qint64 byteCap=256*1024*1024;
[[noreturn]] void fail(const QString& error) { throw std::runtime_error(error.toStdString()); }

QString identifier(const QString& value) {
    if (value.isEmpty() || value.contains(QChar(0))) fail("CockroachDB 对象名称不完整。");
    return quoteIdentifier(value,engine);
}
QString qualifiedName(const QString& schema,const QString& object) {
    return identifier(schema) + '.' + identifier(object);
}
QueryResult fetch(Database& db,const TaskContext& task,const QString& sql,
                  const QVector<QVariant>& args={},int maxRows=4096) {
    if (task.cancel->load()) fail("转储已停止。");
    const QueryLimits limits{maxRows,32*1024*1024,4*1024*1024};
    const auto data=args.isEmpty() ? db.execute(sql,limits,task.cancel)
                                  : db.executeBound(sql,args,limits,task.cancel);
    if (data.cancelled || task.cancel->load()) fail("转储已停止。");
    if (!data.error.isEmpty()) fail(data.error);
    if (data.truncated || data.cellTruncated) fail("目录或分页结果超过完整读取上限。");
    return data;
}

QStringList sqlArray(const QVariant& value) {
    QJsonParseError error;
    const auto json=QJsonDocument::fromJson(value.toString().toUtf8(),&error);
    if (error.error!=QJsonParseError::NoError || !json.isArray()) fail("无法读取完整约束脚本。");
    QStringList statements;
    for (const auto& entry:json.array()) {
        if (!entry.isString() || entry.toString().trimmed().isEmpty()) fail("服务器返回无效脚本。");
        statements << entry.toString();
    }
    return statements;
}
struct Object {
    QString schema,name,type,sql;
    QStringList constraints,validation,policies;
    QSet<qint64> prerequisites;
};

QMap<qint64,Object> readObjects(Database& db,const CatalogNode& scope,const TaskContext& task) {
    const bool whole=scope.kind=="database";
    const bool table=scope.kind=="table";
    const auto excluded=" AND schema_name NOT IN ('pg_catalog','information_schema','crdb_internal','pg_extension') "
                        "AND schema_name NOT LIKE 'pg_temp_%'";
    const auto filter=QString(" WHERE database_name=current_database()") + excluded +
         (whole ? "" : " AND schema_name=$1");
    const QVector<QVariant> args=whole ? QVector<QVariant>{} : QVector<QVariant>{scope.schema};
    QMap<qint64,Object> result;
    const auto add=[&](const QVector<QVariant>& row,Object object) {
        const auto id=row.value(0).toLongLong();
        if (id<=0 || result.contains(id) || object.sql.trimmed().isEmpty())
            fail("CockroachDB 对象目录身份不完整。");
        result.insert(id,std::move(object));
    };
    const auto relFilter=filter + " AND state='PUBLIC' AND NOT is_virtual AND NOT is_temporary" +
        (table ? " AND descriptor_name=$2 AND descriptor_type='table'" : "");
    auto relations=fetch(db,task,"SELECT descriptor_id,schema_name,descriptor_name,descriptor_type,create_nofks,"
        "array_to_json(fk_statements)::text,array_to_json(validate_statements)::text,"
        "COALESCE(to_jsonb(c)->'rls_statements','[]'::jsonb)::text "
        "FROM crdb_internal.create_statements c" + relFilter,table ? args+QVector<QVariant>{scope.object} : args);
    for (const auto& row:relations.rows) {
        add(row,{row.value(1).toString(),row.value(2).toString(),row.value(3).toString(),
            row.value(4).toString(),sqlArray(row.value(5)),sqlArray(row.value(6)),sqlArray(row.value(7)),{}});
    }
    if (table) {
        if (result.size()!=1) fail("未找到目标用户表。");
        return result;
    }
    const auto types=fetch(db,task,"SELECT descriptor_id,schema_name,descriptor_name,create_statement "
        "FROM crdb_internal.create_type_statements" + filter + " AND descriptor_name<>'crdb_internal_region'",args);
    for (const auto& row:types.rows)
        add(row,{row.value(1).toString(),row.value(2).toString(),"type",row.value(3).toString(),{},{},{},{}});
    for (const auto& routine : {QString("function"),QString("procedure")}) {
        const auto records=fetch(db,task,"SELECT "+routine+"_id,schema_name,"+routine+"_name,create_statement "
            "FROM crdb_internal.create_"+routine+"_statements"+filter,args);
        for (const auto& row:records.rows)
            add(row,{row.value(1).toString(),row.value(2).toString(),routine,row.value(3).toString(),{},{},{},{}});
    }
    // Descriptor dependencies order views and sequence-backed defaults.
    const auto relationsDeps=fetch(db,task,"SELECT DISTINCT descriptor_id,dependson_id "
        "FROM crdb_internal.backward_dependencies WHERE dependson_type<>'fk'",{},12000);
    for (const auto& row:relationsDeps.rows) {
        const auto id=row.value(0).toLongLong(), dependency=row.value(1).toLongLong();
        if (id!=dependency && result.contains(id) && result.contains(dependency))
            result[id].prerequisites.insert(dependency);
    }
    const auto routineDeps=fetch(db,task,"SELECT objid::INT8,refobjid::INT8,"
        "classid='pg_catalog.pg_proc'::regclass,refclassid='pg_catalog.pg_proc'::regclass "
        "FROM pg_catalog.pg_depend WHERE deptype='n' "
        "AND (classid='pg_catalog.pg_proc'::regclass OR refclassid='pg_catalog.pg_proc'::regclass)",{},12000);
    for (const auto& row:routineDeps.rows) {
        const auto id=row.value(0).toLongLong()-(row.value(2).toBool()?100000:0);
        const auto dependency=row.value(1).toLongLong()-(row.value(3).toBool()?100000:0);
        if (id!=dependency && result.contains(id) && result.contains(dependency))
            result[id].prerequisites.insert(dependency);
    }
    return result;
}


QStringList readWritableColumns(Database& db,const Object& object,const TaskContext& task) {
    const auto identity=fetch(db,task,"SELECT column_name FROM information_schema.columns "
        "WHERE table_catalog=current_database() AND table_schema=$1 AND table_name=$2 AND identity_generation='ALWAYS'",
        {object.schema,object.name});
    if (!identity.rows.isEmpty())
        fail("CockroachDB 无法向 ALWAYS IDENTITY 字段写入原始值。该表的数据请选择原生 BACKUP。");
    const auto cols=fetch(db,task,"SELECT column_name FROM [SHOW COLUMNS FROM " +
        qualifiedName(object.schema,object.name)+"] WHERE COALESCE(generation_expression,'')=''");
    QStringList names;
    for (const auto& row:cols.rows) names << row.value(0).toString();
    if (names.isEmpty()) fail("表中没有可完整读取的可写字段。");
    return names;
}

QString rewriteTableStatement(const QString& script,const CatalogNode& source,const QString& destination) {
    auto bytes=script.toUtf8();
    const auto parsed=sql::lex(std::string_view(bytes.constData(),bytes.size()),sql::Dialect::PostgreSQL);
    if (!parsed.diagnostics.empty()) fail("未能解析服务器的建表定义。");
    QVector<sql::Token> tokens;
    for (const auto& token:parsed.tokens) if (token.kind!=sql::TokenKind::Comment) tokens << token;
    const auto raw=[&](int i) { return bytes.mid(tokens.at(i).begin,tokens.at(i).end-tokens.at(i).begin); };
    const auto word=[&](int i,const QByteArray& expected) {
        return i>=0 && i<tokens.size() && tokens[i].kind==sql::TokenKind::Word && raw(i).toUpper()==expected;
    };
    const auto spelling=[&](int i) {
        auto value=QString::fromUtf8(raw(i));
        if (tokens[i].kind==sql::TokenKind::Word) return value.toLower();
        if (!value.startsWith('"') || !value.endsWith('"')) return QString{};
        return value.mid(1,value.size()-2).replace("\"\"","\"");
    };
    const auto match=[&](int at) -> int {
        if (at>=tokens.size()) return -1;
        if (at+4<tokens.size() && raw(at+1)=="." && raw(at+3)=="." &&
            spelling(at)==source.database && spelling(at+2)==source.schema && spelling(at+4)==source.object) return at+4;
        if (at+2<tokens.size() && raw(at+1)=="." && spelling(at)==source.schema &&
            spelling(at+2)==source.object) return at+2;
        if (spelling(at)==source.object && (at+1==tokens.size() || raw(at+1)!=".")) return at;
        return -1;
    };
    int first=-1;
    if ((word(0,"CREATE") || word(0,"ALTER")) && word(1,"TABLE")) first=2;
    else if (word(0,"COMMENT") && word(1,"ON") && (word(2,"TABLE") || word(2,"COLUMN"))) first=3;
    const auto last=first>=0 ? match(first) : -1;
    if (last<first || first<0) fail("表定义包含无法确认目标的子句。");
    QVector<QPair<int,int>> replacements{{first,last}};
    for (int i=last+1;i+1<tokens.size();++i) if (word(i,"REFERENCES")) {
        const int to=match(i+1);
        if (to>=i+1) replacements << qMakePair(i+1,to);
    }
    const auto target=qualifiedName(source.schema,destination).toUtf8();
    for (auto entry=replacements.crbegin();entry!=replacements.crend();++entry)
        bytes.replace(tokens[entry->first].begin,tokens[entry->second].end-tokens[entry->first].begin,target);
    return QString::fromUtf8(bytes);
}
using Emit=std::function<void(const QString&)>;
void writeData(Database& db,const Object& object,const TaskContext& task,const Emit& emitSql) {
    const auto table=qualifiedName(object.schema,object.name);
    const auto names=readWritableColumns(db,object,task);
    QStringList columns;
    for (const auto& name:names) columns << identifier(name);
    const auto keys=fetch(db,task,"SELECT i.column_name,i.direction FROM [SHOW INDEXES FROM " + table +
        "] i JOIN [SHOW CONSTRAINTS FROM "+table+"] c ON c.constraint_name=i.index_name "
        "WHERE c.constraint_type='PRIMARY KEY' AND NOT i.storing ORDER BY i.seq_in_index");
    QStringList order;
    for (const auto& row:keys.rows) {
        const auto direction=row.value(1).toString().toUpper();
        if (direction!="ASC" && direction!="DESC") fail("主键方向无法确认。");
        order << identifier(row.value(0).toString())+" "+direction;
    }
    if (order.isEmpty()) fail("无法读取 CockroachDB 主键，未输出不完整数据。");
    const auto select="SELECT "+columns.join(", ")+" FROM "+table+" ORDER BY "+order.join(", ");
    constexpr int page=384;
    for (qint64 offset=0;;offset+=page) {
        const auto data=fetch(db,task,select+QString(" LIMIT %1 OFFSET %2").arg(page).arg(offset),{},page);
        if (data.columns!=names) fail("转储期间表字段发生变化。");
        emitSql(QString::fromUtf8(exportInsertRows(data,engine,object.schema,object.name,task.cancel)));
        if (data.rows.size()<page) break;
    }
}
}

void writeCockroachSchemaSql(Database& db,const ConnectionProfile& profile,const CatalogNode& scope,
                            QIODevice& output,const TaskContext& task,bool withData) {
    if (profile.driver!=engine || profile.http.enabled || isSystemCatalogNode(engine,scope) ||
        (scope.kind!="database" && scope.kind!="schema" && scope.kind!="table"))
        fail("请选择 CockroachDB 用户数据库、Schema 或表。");
    const auto database=scope.database.isEmpty() ? profile.database : scope.database;
    if (database.isEmpty()) fail("请重新选择目标数据库。");
    const auto version=QVersionNumber::fromString(cockroachVersionNumber(db.serverVersion()));
    const auto append=[&](const QString& sql) {
        if (task.cancel->load()) fail("转储已停止。");
        if (sql.isEmpty()) return;
        const auto bytes=sql.toUtf8();
        if (output.pos()+bytes.size()>byteCap) fail("SQL 转储超过 256 MiB。请按 Schema 或表分批。");
        if (output.write(bytes)!=bytes.size()) fail(output.errorString());
    };
    const auto statement=[&](const QString& value) {
        const auto sql=value.trimmed();
        if (sql.isEmpty() || sql.contains(QChar(0))) fail("服务器返回空或无效的完整定义。");
        append(sql+(sql.endsWith(';')?"\n\n":";\n\n"));
    };
    fetch(db,task,"BEGIN ISOLATION LEVEL SERIALIZABLE READ ONLY");
    const auto rollback=qScopeGuard([&] { try { db.execute("ROLLBACK",{},cancellation()); } catch (...) {} });
    if (fetch(db,task,"SELECT current_database()",{},1).rows.value(0).value(0).toString()!=database)
        fail("无法确认导出数据库。");
    append("-- Navidog CockroachDB logical SQL export. Restore into an empty target.\n"
           "-- Database-level storage policies, grants and sequence positions belong to a native BACKUP.\n"
           "-- Schema and table exports require external references to exist before restoration.\n\n");
    if (scope.kind=="database") {
        const auto ddl=fetch(db,task,"SELECT create_statement FROM [SHOW CREATE DATABASE "+identifier(database)+"]",{},1);
        statement(ddl.rows.value(0).value(0).toString());
    }
    statement("USE "+identifier(database));
    if (scope.kind!="table") {
        const bool whole=scope.kind=="database";
        if (!whole && scope.schema=="public")
            statement("CREATE SCHEMA IF NOT EXISTS public");
        const auto schemas=fetch(db,task,"SELECT create_statement FROM crdb_internal.create_schema_statements "
            "WHERE database_name=current_database()"+QString(whole ? "" : " AND schema_name=$1")+" ORDER BY schema_name",
            whole ? QVector<QVariant>{} : QVector<QVariant>{scope.schema});
        if (!whole && scope.schema!="public" && schemas.rows.size()!=1) fail("未找到导出 Schema。");
        for (const auto& row:schemas.rows) statement(row.value(0).toString());
    }
    auto objects=readObjects(db,scope,task);
    QStringList constraints,validation,policies,triggers;
    while (!objects.isEmpty()) {
        auto next=std::find_if(objects.cbegin(),objects.cend(),[](const auto& object) {
            return object.prerequisites.isEmpty();
        });
        if (next==objects.cend()) fail("无法确定 CockroachDB 对象的创建顺序。");
        const auto id=next.key();
        const auto object=next.value();
        statement(object.sql);
        if (object.type=="table" && withData) writeData(db,object,task,append);
        if (object.type=="table" && version>=QVersionNumber(24,3)) {
            const auto table=qualifiedName(object.schema,object.name);
            const auto list=fetch(db,task,"SELECT trigger_name,enabled FROM [SHOW TRIGGERS FROM "+table+"] ORDER BY trigger_name");
            for (const auto& row:list.rows) {
                const auto name=identifier(row.value(0).toString());
                const auto definition=fetch(db,task,"SELECT create_statement FROM [SHOW CREATE TRIGGER "+name+" ON "+table+"]",{},1);
                const auto sql=definition.rows.value(0).value(0).toString().trimmed();
                if (sql.isEmpty()) fail("无法获取完整触发器定义。");
                triggers << sql;
                if (!row.value(1).isNull() && !row.value(1).toBool())
                    triggers << "ALTER TABLE "+table+" DISABLE TRIGGER "+name;
            }
        }
        constraints << object.constraints;
        validation << object.validation;
        policies << object.policies;
        objects.remove(id);
        for (auto& pending:objects) pending.prerequisites.remove(id);
    }
    for (const auto& sql:constraints+validation+policies+triggers) statement(sql);
}

qint64 copyCockroachTable(Database& db,const CatalogNode& source,const QString& destination,
                         const TaskContext& task,bool withData) {
    if (source.kind!="table" || isSystemCatalogNode(engine,source) || source.object==destination ||
        source.database.isEmpty() || source.schema.isEmpty()) fail("请选择同一 Schema 中的可复制用户表。");
    const auto target=qualifiedName(source.schema,destination);
    fetch(db,task,"SET autocommit_before_ddl = false");
    fetch(db,task,"BEGIN ISOLATION LEVEL SERIALIZABLE");
    bool committed=false;
    const auto rollback=qScopeGuard([&] {
        if (!committed) { try { db.execute("ROLLBACK",{},cancellation()); } catch (...) {} }
    });
    if (fetch(db,task,"SELECT current_database()",{},1).rows.value(0).value(0).toString()!=source.database)
        fail("复制会话与源数据库不一致。");
    const auto catalog=readObjects(db,source,task);
    const auto object=catalog.first();
    if (!object.policies.isEmpty()) fail("此表含有行级权限，请使用原生 SQL 迁移策略。");
    const auto ddl=object.sql.toUtf8();
    const std::string_view script(ddl.constData(),ddl.size());
    QStringList commands;
    for (const auto& span:sql::splitStatements(script,sql::Dialect::PostgreSQL))
        commands << rewriteTableStatement(QString::fromUtf8(ddl.mid(span.begin,span.end-span.begin)),source,destination);
    if (commands.isEmpty() || !commands.front().startsWith("CREATE TABLE",Qt::CaseInsensitive))
        fail("没有读取到可复制的完整建表语句。");
    const auto columns=withData ? readWritableColumns(db,object,task) : QStringList{};
    for (const auto& command:commands) fetch(db,task,command);
    qint64 rows=0;
    if (withData) {
        QStringList fields;
        for (const auto& name:columns) fields << identifier(name);
        const auto names=fields.join(", ");
        const auto result=fetch(db,task,"INSERT INTO "+target+" ("+names+") SELECT "+names+
            " FROM "+qualifiedName(source.schema,source.object));
        rows=result.affectedRows;
    }
    for (const auto& command:object.constraints+object.validation)
        fetch(db,task,rewriteTableStatement(command,source,destination));
    fetch(db,task,"COMMIT");
    committed=true;
    return rows;
}

QString exportCockroachSchemaSql(const ConnectionProfile& profile,const CatalogNode& scope,
                                 const QString& destination,const TaskContext& task,bool withData) {
    try {
        if (destination.isEmpty() || QFileInfo::exists(destination)) fail("请选择尚未存在的输出文件。");
        auto target=scopeDatabase(profile,scope);
        target.advanced.initialSql.clear();
        auto db=connectDatabase(target);
        QTemporaryFile file(QFileInfo(destination).absolutePath()+"/.navidog-cockroach-XXXXXX");
        if (!file.open()) fail(file.errorString());
        file.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner);
        writeCockroachSchemaSql(*db,target,scope,file,task,withData);
        if (!file.flush()) fail(file.errorString());
        file.close();
        if (task.cancel->load()) fail("转储已停止。");
        if (!file.rename(destination)) fail(file.errorString());
        file.setAutoRemove(false);
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}
}
